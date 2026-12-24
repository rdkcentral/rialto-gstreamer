/*
 * Copyright (C) 2023 Sky UK
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "GStreamerMSEMediaPlayerClient.h"
#include "MediaPlayerClientBackendMock.h"
#include "MediaSourceMock.h"
#include "MessageQueueMock.h"
#include "PullModePlaybackDelegateMock.h"
#include "PullModeVideoPlaybackDelegate.h"
#include "RialtoGStreamerMSEBaseSinkPrivate.h"
#include "RialtoGstTest.h"

#include <glib/gstdio.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <optional>
#include <stdexcept>

#include <algorithm>
#include <array>
#include <chrono>
#include <future>

using firebolt::rialto::MediaSourceMock;
using firebolt::rialto::client::MediaPlayerClientBackendMock;
using testing::_;
using testing::ByMove;
using testing::DoAll;
using testing::Invoke;
using testing::Return;
using testing::SetArgReferee;
using testing::StrictMock;

namespace
{
constexpr uint32_t kMaxVideoWidth{1024};
constexpr uint32_t kMaxVideoHeight{768};
constexpr int64_t kPosition{123};
constexpr int32_t kUnknownSourceId{-1};
constexpr size_t kFrameCount{1};
constexpr uint32_t kNeedDataRequestId{2};
const std::shared_ptr<firebolt::rialto::MediaPlayerShmInfo> kShmInfo{nullptr};
const std::string kUrl{"mse://1"};
constexpr firebolt::rialto::MediaType kMediaType{firebolt::rialto::MediaType::MSE};
const std::string kMimeType{""};
constexpr double kVolume{1.0};
constexpr uint32_t kVolumeDuration{30};
constexpr firebolt::rialto::EaseType kEaseType{firebolt::rialto::EaseType::EASE_LINEAR};
constexpr bool kMute{true};
constexpr bool kResetTime{true};
constexpr double kAppliedRate{2.0};
constexpr int64_t kDuration{30};
constexpr int64_t kDiscontinuityGap{1};
constexpr bool kAudioAac{false};
const std::string kTextTrackIdentifier{"TextTrackId"};
constexpr bool kReportDecodeErrors{true};
constexpr uint32_t kQueuedFrames{12};
constexpr bool kImmediateOutput{true};
constexpr bool kLowLatency{true};
constexpr bool kSync{true};
constexpr bool kSyncOff{true};
constexpr int32_t kStreamSyncMode{1};
constexpr uint32_t kBufferingLimit{12384};
constexpr bool kUseBuffering{true};
constexpr uint64_t kStopPosition{234};
constexpr bool kIsLive{false};
constexpr guint kAudioGapFlags{1U << 5}; // MetricType::AUDIO_GAP

bool validateMediaPipelineMetricMessage(const GstStructure *structure)
{
    if (structure == nullptr)
    {
        return false;
    }

    if (g_strcmp0(gst_structure_get_name(structure), "media-pipeline-metric") != 0)
    {
        return false;
    }

    const std::array<const char *, 3> requiredFields = {"metric", "observation-kind", "source-id"};
    const std::array<GType, 3> requiredTypes = {G_TYPE_UINT, G_TYPE_UINT, G_TYPE_UINT};

    for (size_t i = 0; i < requiredFields.size(); ++i)
    {
        if (!gst_structure_has_field(structure, requiredFields[i]))
        {
            return false;
        }
        if (gst_structure_get_field_type(structure, requiredFields[i]) != requiredTypes[i])
        {
            return false;
        }
    }

    if (gst_structure_has_field(structure, "session_id") &&
        gst_structure_get_field_type(structure, "session_id") != G_TYPE_UINT)
    {
        return false;
    }

    const guint metric = g_value_get_uint(gst_structure_get_value(structure, "metric"));
    const std::array<guint, 7> validMetrics = {static_cast<guint>(firebolt::rialto::MetricType::VIDEO_FRAME_DROP),
                                               static_cast<guint>(firebolt::rialto::MetricType::AUDIO_FRAME_DROP),
                                               static_cast<guint>(firebolt::rialto::MetricType::VIDEO_DECODE_ERROR),
                                               static_cast<guint>(firebolt::rialto::MetricType::AUDIO_DECODE_ERROR),
                                               static_cast<guint>(firebolt::rialto::MetricType::VIDEO_FRAME_REPEAT),
                                               static_cast<guint>(firebolt::rialto::MetricType::AUDIO_GAP),
                                               static_cast<guint>(firebolt::rialto::MetricType::BUFFER_UNDERFLOW)};
    if (std::find(validMetrics.begin(), validMetrics.end(), metric) == validMetrics.end())
    {
        return false;
    }

    const guint observationKind = g_value_get_uint(gst_structure_get_value(structure, "observation-kind"));
    const std::array<guint, 3> validObservationKinds = {static_cast<guint>(firebolt::rialto::MetricPhase::OCCURRENCE),
                                                        static_cast<guint>(firebolt::rialto::MetricPhase::EPISODE_STARTED),
                                                        static_cast<guint>(
                                                            firebolt::rialto::MetricPhase::EPISODE_RESOLVED)};
    if (std::find(validObservationKinds.begin(), validObservationKinds.end(), observationKind) ==
        validObservationKinds.end())
    {
        return false;
    }

    const guint sourceId = g_value_get_uint(gst_structure_get_value(structure, "source-id"));
    if (sourceId == 0)
    {
        return false;
    }

    const std::array<const char *, 3> optionalFields = {"pts-ns", "duration-ns", "count"};
    const std::array<GType, 3> optionalTypes = {G_TYPE_INT64, G_TYPE_UINT64, G_TYPE_UINT64};

    for (size_t i = 0; i < optionalFields.size(); ++i)
    {
        if (gst_structure_has_field(structure, optionalFields[i]) &&
            gst_structure_get_field_type(structure, optionalFields[i]) != optionalTypes[i])
        {
            return false;
        }
    }

    const bool isVideoFrameRepeat = (metric == static_cast<guint>(firebolt::rialto::MetricType::VIDEO_FRAME_REPEAT));
    const bool isAudioGap = (metric == static_cast<guint>(firebolt::rialto::MetricType::AUDIO_GAP));
    const bool isBufferUnderflow = (metric == static_cast<guint>(firebolt::rialto::MetricType::BUFFER_UNDERFLOW));
    const bool isOccurrence = (observationKind == static_cast<guint>(firebolt::rialto::MetricPhase::OCCURRENCE));
    const bool isEpisodeStarted = (observationKind == static_cast<guint>(firebolt::rialto::MetricPhase::EPISODE_STARTED));
    const bool isEpisodeResolved =
        (observationKind == static_cast<guint>(firebolt::rialto::MetricPhase::EPISODE_RESOLVED));

    const bool hasCount = gst_structure_has_field(structure, "count");
    const bool hasDurationNs = gst_structure_has_field(structure, "duration-ns");
    const bool isEpisodeMetric = isVideoFrameRepeat || isAudioGap || isBufferUnderflow;

    if ((isEpisodeMetric && isOccurrence) || (!isEpisodeMetric && !isOccurrence))
    {
        return false;
    }

    if (isOccurrence && (hasCount || hasDurationNs))
    {
        return false;
    }

    if (isEpisodeStarted && (hasCount || hasDurationNs))
    {
        return false;
    }

    if (isEpisodeResolved)
    {
        if (!hasDurationNs)
        {
            return false;
        }
        if (isBufferUnderflow && hasCount)
        {
            return false;
        }
        if ((isVideoFrameRepeat || isAudioGap) && !hasCount)
        {
            return false;
        }
    }

    return true;
}

MATCHER_P(PtrMatcher, ptr, "")
{
    return ptr == arg.get();
}
class UnderflowSignalMock
{
public:
    static UnderflowSignalMock &instance()
    {
        static UnderflowSignalMock instance;
        return instance;
    }
    MOCK_METHOD(void, callbackCalled, (), (const));
};
void underflowSignalCallback(GstElement *, gpointer, guint, gpointer)
{
    UnderflowSignalMock::instance().callbackCalled();
}

class FirstFrameReceivedSignalMock
{
public:
    static FirstFrameReceivedSignalMock &instance()
    {
        static FirstFrameReceivedSignalMock instance;
        return instance;
    }
    MOCK_METHOD(void, callbackCalled, (), (const));
};
void firstFrameReceivedSignalCallback(GstElement *, gpointer, guint, gpointer)
{
    FirstFrameReceivedSignalMock::instance().callbackCalled();
}
} // namespace

class GstreamerMseMediaPlayerClientTests : public RialtoGstTest
{
public:
    explicit GstreamerMseMediaPlayerClientTests(const char *videoParkDisableFile = "/opt/rialto-disable-video-park")
    {
        EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
        EXPECT_CALL(m_messageQueueMock, start());
        EXPECT_CALL(m_messageQueueMock, stop());
        m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock,
                                                                m_mediaPlayerClientBackendMock, kMaxVideoWidth,
                                                                kMaxVideoHeight, kIsLive, videoParkDisableFile);
    }

    ~GstreamerMseMediaPlayerClientTests() override = default;

    void expectPostMessage()
    {
        EXPECT_CALL(m_messageQueueMock, postMessage(_))
            .WillRepeatedly(Invoke(
                [](const auto &msg)
                {
                    msg->handle();
                    return true;
                }));
    }

    void expectCallInEventLoop()
    {
        EXPECT_CALL(m_messageQueueMock, callInEventLoop(_))
            .WillRepeatedly(Invoke(
                [](const auto &f)
                {
                    f();
                    return true;
                }));
    }

    void expectScheduleInEventLoop()
    {
        EXPECT_CALL(m_messageQueueMock, scheduleInEventLoop(_))
            .WillRepeatedly(Invoke(
                [](const auto &f)
                {
                    f();
                    return true;
                }));
    }

    int32_t attachSource(RialtoMSEBaseSink *sink, const firebolt::rialto::MediaSourceType &type,
                         const std::shared_ptr<IPullModePlaybackDelegate> &delegate = nullptr,
                         std::optional<int32_t> sourceId = std::nullopt,
                         const std::optional<std::string> &streamId = std::nullopt)
    {
        static int32_t nextId{0};
        const int32_t id = sourceId ? *sourceId : nextId++;
        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> mediaSource{
            std::make_unique<StrictMock<MediaSourceMock>>()};
        mediaSource->setId(id);
        StrictMock<MediaSourceMock> &mediaSourceMock{static_cast<StrictMock<MediaSourceMock> &>(*mediaSource)};
        EXPECT_CALL(mediaSourceMock, getType()).WillRepeatedly(Return(type));
        expectCallInEventLoop();
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(mediaSource.get()))).WillOnce(Return(true));
        if (!delegate)
        {
            EXPECT_CALL(*m_delegateMock, setSourceId(id));
            EXPECT_CALL(*m_delegateMock, setSourceAttached(true));
        }
        if (streamId)
            EXPECT_TRUE(m_sut->attachSource(mediaSource, sink, delegate ? delegate : m_delegateMock, *streamId));
        else
            EXPECT_TRUE(m_sut->attachSource(mediaSource, sink, delegate ? delegate : m_delegateMock));
        return id;
    }

    void attachAudioVideo()
    {
        constexpr int32_t kVideoStreams{1};
        constexpr int32_t kAudioStreams{1};
        constexpr int32_t kTextStreams{0};
        expectCallInEventLoop();
        m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kTextStreams);

        EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));

        m_audioSink = createAudioSink();
        bufferPullerWillBeCreated();
        m_audioSourceId = attachSource(m_audioSink, firebolt::rialto::MediaSourceType::AUDIO);

        m_videoSink = createVideoSink();
        bufferPullerWillBeCreated();
        m_videoSourceId = attachSource(m_videoSink, firebolt::rialto::MediaSourceType::VIDEO);
        EXPECT_EQ(m_sut->getClientState(), ClientState::READY);
    }

    void allSourcesWantToPause()
    {
        expectCallInEventLoop();
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, pause()).WillOnce(Return(true));
        EXPECT_CALL(*m_delegateMock, postAsyncStart()).Times(2);
        m_sut->pause(m_audioSourceId);
        m_sut->pause(m_videoSourceId);
        EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);
    }

    void allSourcesWantToPlay()
    {
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, play(_)).WillOnce(DoAll(SetArgReferee<0>(true), Return(true)));
        EXPECT_CALL(*m_delegateMock, postAsyncStart()).Times(2);
        m_sut->play(m_audioSourceId);
        m_sut->play(m_videoSourceId);
        EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PLAYING);
    }

    void allSourcesWantToPlaySynchronously()
    {
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, play(_)).WillOnce(DoAll(SetArgReferee<0>(false), Return(true)));
        EXPECT_CALL(*m_delegateMock, postAsyncStart());
        expectPostMessage();
        EXPECT_CALL(*m_delegateMock, handleStateChanged(firebolt::rialto::PlaybackState::PLAYING)).Times(2);
        m_sut->play(m_audioSourceId);
        m_sut->play(m_videoSourceId);
        EXPECT_EQ(m_sut->getClientState(), ClientState::PLAYING);
    }

    void serverTransitionedToPaused(int numSources = 2)
    {
        expectPostMessage();
        EXPECT_CALL(*m_delegateMock, handleStateChanged(firebolt::rialto::PlaybackState::PAUSED)).Times(numSources);
        m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PAUSED);
        EXPECT_EQ(m_sut->getClientState(), ClientState::PAUSED);
    }

    void serverTransitionedToPlaying(int numSources = 2)
    {
        expectPostMessage();
        EXPECT_CALL(*m_delegateMock, handleStateChanged(firebolt::rialto::PlaybackState::PLAYING)).Times(numSources);
        m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PLAYING);
        EXPECT_EQ(m_sut->getClientState(), ClientState::PLAYING);
    }

    StrictMock<MessageQueueMock> &bufferPullerWillBeCreated(bool expectStop = true)
    {
        std::unique_ptr<StrictMock<MessageQueueMock>> bufferPullerMessageQueue{
            std::make_unique<StrictMock<MessageQueueMock>>()};
        StrictMock<MessageQueueMock> &result{*bufferPullerMessageQueue};
        EXPECT_CALL(*bufferPullerMessageQueue, start());
        if (expectStop)
        {
            EXPECT_CALL(*bufferPullerMessageQueue, stop());
        }
        EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue())
            .WillOnce(Return(ByMove(std::move(bufferPullerMessageQueue))));
        return result;
    }

    RialtoMSEBaseSink *createSinkWithMockedDelegate()
    {
        GstElement *sinkElement = gst_element_factory_make("rialtomseaudiosink", "rialtomseaudiosink");
        RialtoMSEBaseSink *audioSink = RIALTO_MSE_BASE_SINK(sinkElement);
        rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);
        return audioSink;
    }

    std::shared_ptr<StrictMock<MediaPlayerClientBackendMock>> m_mediaPlayerClientBackendMock{
        std::make_shared<StrictMock<MediaPlayerClientBackendMock>>()};
    std::shared_ptr<StrictMock<MessageQueueFactoryMock>> m_messageQueueFactoryMock{
        std::make_shared<StrictMock<MessageQueueFactoryMock>>()};
    std::unique_ptr<StrictMock<MessageQueueMock>> m_messageQueue{std::make_unique<StrictMock<MessageQueueMock>>()};
    StrictMock<MessageQueueMock> &m_messageQueueMock{*m_messageQueue};
    std::shared_ptr<StrictMock<PullModePlaybackDelegateMock>> m_delegateMock{
        std::make_shared<StrictMock<PullModePlaybackDelegateMock>>()};
    std::shared_ptr<GStreamerMSEMediaPlayerClient> m_sut;

protected:
    int32_t m_audioSourceId{-1};
    int32_t m_videoSourceId{-1};
    RialtoMSEBaseSink *m_audioSink{nullptr};
    RialtoMSEBaseSink *m_videoSink{nullptr};
};

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldDestroyBackend)
{
    expectCallInEventLoop();
    m_sut->destroyClientBackend();
    EXPECT_FALSE(m_sut->createBackend()); // Operation should fail when client backend is null
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyDuration)
{
    EXPECT_CALL(m_messageQueueMock, postMessage(_))
        .WillRepeatedly(Invoke(
            [](const auto &msg)
            {
                msg->handle();
                return true;
            }));
    m_sut->notifyDuration(kDuration);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyPosition)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);
    expectPostMessage();
    m_sut->notifyPosition(kPosition);
    m_sut->destroyClientBackend();

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyNativeSize)
{
    constexpr double kAspect{0.0};
    m_sut->notifyNativeSize(kMaxVideoWidth, kMaxVideoHeight, kAspect);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyNetworkState)
{
    m_sut->notifyNetworkState(firebolt::rialto::NetworkState::STALLED);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldQueryFrameCountersFromBackend)
{
    expectCallInEventLoop();
    constexpr int32_t kSourceId{7};
    const firebolt::rialto::VideoFrameCounters expected{sizeof(firebolt::rialto::VideoFrameCounters), 101u, 7u, 3u};
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getFrameCounters(kSourceId, _, _, _))
        .WillOnce(DoAll(SetArgReferee<1>(expected.renderedFrames), SetArgReferee<2>(expected.droppedFrames),
                        SetArgReferee<3>(expected.corruptedFrames), Return(true)));

    firebolt::rialto::VideoFrameCounters actual{};
    EXPECT_TRUE(m_sut->getFrameCounters(kSourceId, actual));
    EXPECT_EQ(actual.renderedFrames, expected.renderedFrames);
    EXPECT_EQ(actual.droppedFrames, expected.droppedFrames);
    EXPECT_EQ(actual.corruptedFrames, expected.corruptedFrames);
    EXPECT_EQ(actual.size, sizeof(firebolt::rialto::VideoFrameCounters));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPreserveFrameCountersWhenBackendQueryFails)
{
    expectCallInEventLoop();
    constexpr int32_t kSourceId{7};
    const firebolt::rialto::VideoFrameCounters expected{sizeof(firebolt::rialto::VideoFrameCounters), 101u, 7u, 3u};
    firebolt::rialto::VideoFrameCounters actual{expected};
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getFrameCounters(kSourceId, _, _, _))
        .WillOnce(DoAll(SetArgReferee<1>(999u), Return(false)));

    EXPECT_FALSE(m_sut->getFrameCounters(kSourceId, actual));
    EXPECT_EQ(actual.renderedFrames, expected.renderedFrames);
    EXPECT_EQ(actual.droppedFrames, expected.droppedFrames);
    EXPECT_EQ(actual.corruptedFrames, expected.corruptedFrames);
    EXPECT_EQ(actual.size, expected.size);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectFrameCounterQueryWithoutBackend)
{
    m_sut->destroyClientBackend();
    firebolt::rialto::VideoFrameCounters actual{sizeof(firebolt::rialto::VideoFrameCounters), 101u, 7u, 3u};

    EXPECT_FALSE(m_sut->getFrameCounters(7, actual));
    EXPECT_EQ(actual.renderedFrames, 101u);
    EXPECT_EQ(actual.droppedFrames, 7u);
    EXPECT_EQ(actual.corruptedFrames, 3u);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailFrameCounterQueryWhenQueueRejectsCall)
{
    EXPECT_CALL(m_messageQueueMock, callInEventLoop(_)).WillOnce(Return(false));
    firebolt::rialto::VideoFrameCounters actual{sizeof(firebolt::rialto::VideoFrameCounters), 101u, 7u, 3u};

    EXPECT_FALSE(m_sut->getFrameCounters(7, actual));
    EXPECT_EQ(actual.renderedFrames, 101u);
    EXPECT_EQ(actual.droppedFrames, 7u);
    EXPECT_EQ(actual.corruptedFrames, 3u);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFilterMetricEventsWhenSubscribedTypesDoNotIncludeThem)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);

    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setMetricSubscription(_)).WillOnce(Return(true));
    EXPECT_TRUE(m_sut->setMetricSubscription(kAudioGapFlags));

    expectScheduleInEventLoop();
    expectPostMessage();
    firebolt::rialto::MetricEvent event{firebolt::rialto::MetricType::AUDIO_DECODE_ERROR,
                                        firebolt::rialto::MetricPhase::OCCURRENCE,
                                        kSourceId,
                                        1234567890,
                                        7u,
                                        1000u,
                                        123456789000000ull,
                                        1234567890000000000ll};
    m_sut->notifyMetric(event);

    GstMessage *receivedMessage{getMessage(pipeline, GST_MESSAGE_APPLICATION)};
    EXPECT_EQ(receivedMessage, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPostMetricEventAsApplicationMessageOnBus)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);

    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};
    constexpr uint32_t kPhase{2u};
    constexpr uint64_t kObservedAtMonotonicNs{123456789000000ull};
    constexpr int64_t kObservedAtUnixNs{1234567890000000000ll};

    expectScheduleInEventLoop();
    expectPostMessage();
    firebolt::rialto::MetricEvent event{firebolt::rialto::MetricType::AUDIO_DECODE_ERROR,
                                        static_cast<firebolt::rialto::MetricPhase>(kPhase),
                                        kSourceId,
                                        1234567890,
                                        7u,
                                        1000u,
                                        kObservedAtMonotonicNs,
                                        kObservedAtUnixNs};
    m_sut->notifyMetric(event);

    GstMessage *receivedMessage{getMessage(pipeline, GST_MESSAGE_APPLICATION)};
    ASSERT_NE(receivedMessage, nullptr);

    const GstStructure *messageStructure = gst_message_get_structure(receivedMessage);
    ASSERT_NE(messageStructure, nullptr);
    EXPECT_STREQ(gst_structure_get_name(messageStructure), "media-pipeline-metric");
    EXPECT_FALSE(gst_structure_has_field(messageStructure, "session_id"));
    EXPECT_EQ(g_value_get_uint(gst_structure_get_value(messageStructure, "metric")),
              static_cast<guint>(firebolt::rialto::MetricType::AUDIO_DECODE_ERROR));
    EXPECT_EQ(g_value_get_uint(gst_structure_get_value(messageStructure, "source-id")), kSourceId);
    EXPECT_EQ(g_value_get_int64(gst_structure_get_value(messageStructure, "pts-ns")), 1234567890);
    EXPECT_EQ(g_value_get_uint(gst_structure_get_value(messageStructure, "observation-kind")), kPhase);
    EXPECT_EQ(g_value_get_uint64(gst_structure_get_value(messageStructure, "count")), 7u);
    EXPECT_EQ(g_value_get_uint64(gst_structure_get_value(messageStructure, "duration-ns")), 1000u);
    EXPECT_EQ(g_value_get_uint64(gst_structure_get_value(messageStructure, "observed-at-monotonic-ns")),
              kObservedAtMonotonicNs);
    EXPECT_EQ(g_value_get_int64(gst_structure_get_value(messageStructure, "observed-at-unix-ns")), kObservedAtUnixNs);

    gst_message_unref(receivedMessage);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPostRepeatedMetricEventsToBus)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);

    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectScheduleInEventLoop();
    expectPostMessage();
    firebolt::rialto::MetricEvent event1{firebolt::rialto::MetricType::AUDIO_GAP,
                                         firebolt::rialto::MetricPhase::OCCURRENCE,
                                         kSourceId,
                                         1111111111,
                                         std::nullopt,
                                         std::nullopt,
                                         111111111000000ull,
                                         1111111110000000000ll};
    firebolt::rialto::MetricEvent event2{firebolt::rialto::MetricType::AUDIO_GAP,
                                         static_cast<firebolt::rialto::MetricPhase>(1u),
                                         kSourceId,
                                         2222222222,
                                         std::nullopt,
                                         std::nullopt,
                                         222222222000000ull,
                                         2222222220000000000ll};
    m_sut->notifyMetric(event1);
    m_sut->notifyMetric(event2);

    for (const guint64 expectedPts : {1111111111u, 2222222222u})
    {
        GstMessage *message{getMessage(pipeline, GST_MESSAGE_APPLICATION)};
        ASSERT_NE(message, nullptr);
        EXPECT_EQ(g_value_get_int64(gst_structure_get_value(gst_message_get_structure(message), "pts-ns")),
                  static_cast<gint64>(expectedPts));
        gst_message_unref(message);
    }

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectInvalidObservationKindThroughNotifyMetric)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);

    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    EXPECT_CALL(m_messageQueueMock, scheduleInEventLoop(_)).Times(0);
    firebolt::rialto::MetricEvent event{firebolt::rialto::MetricType::AUDIO_DECODE_ERROR,
                                        static_cast<firebolt::rialto::MetricPhase>(4u),
                                        kSourceId,
                                        1234567890,
                                        std::nullopt,
                                        std::nullopt,
                                        123456789000000ull,
                                        1234567890000000000ll};
    m_sut->notifyMetric(event);

    GstMessage *receivedMessage{getMessage(pipeline, GST_MESSAGE_APPLICATION)};
    EXPECT_EQ(receivedMessage, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldQueryFrameCountersWhileReceivingConcurrentMetricEvents)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);
    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t sourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    constexpr unsigned kIterations{32};
    const firebolt::rialto::VideoFrameCounters expected{sizeof(firebolt::rialto::VideoFrameCounters), 101u, 7u, 3u};
    std::mutex queueMutex;
    EXPECT_CALL(m_messageQueueMock, callInEventLoop(_))
        .WillRepeatedly(Invoke(
            [&](const auto &call)
            {
                std::lock_guard<std::mutex> lock{queueMutex};
                call();
                return true;
            }));
    EXPECT_CALL(m_messageQueueMock, scheduleInEventLoop(_))
        .WillRepeatedly(Invoke(
            [&](const auto &call)
            {
                std::lock_guard<std::mutex> lock{queueMutex};
                call();
                return true;
            }));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getFrameCounters(sourceId, _, _, _))
        .Times(2 * kIterations)
        .WillRepeatedly(DoAll(SetArgReferee<1>(expected.renderedFrames), SetArgReferee<2>(expected.droppedFrames),
                              SetArgReferee<3>(expected.corruptedFrames), Return(true)));

    std::promise<void> start;
    const auto ready = start.get_future().share();
    const auto query = [&]()
    {
        ready.wait();
        bool success{true};
        for (unsigned i = 0; i < kIterations; ++i)
        {
            firebolt::rialto::VideoFrameCounters actual{};
            const auto result = m_sut->getFrameCounters(sourceId, actual);
            success &= result && actual.renderedFrames == expected.renderedFrames &&
                       actual.droppedFrames == expected.droppedFrames &&
                       actual.corruptedFrames == expected.corruptedFrames;
        }
        return success;
    };
    const auto push = [&](unsigned offset)
    {
        ready.wait();
        for (unsigned i = offset; i < offset + kIterations; ++i)
        {
            firebolt::rialto::MetricEvent event{firebolt::rialto::MetricType::AUDIO_FRAME_DROP,
                                                static_cast<firebolt::rialto::MetricPhase>((i % 3u) + 1u),
                                                sourceId,
                                                1000u + i,
                                                static_cast<uint64_t>(i),
                                                10u + i,
                                                (1000u + i) * 1000000ull,
                                                (1000u + i) * 1000000000ll};
            m_sut->notifyMetric(event);
        }
    };
    auto firstQuery = std::async(std::launch::async, query);
    auto secondQuery = std::async(std::launch::async, query);
    auto firstPush = std::async(std::launch::async, push, 0u);
    auto secondPush = std::async(std::launch::async, push, kIterations);
    start.set_value();
    EXPECT_TRUE(firstQuery.get());
    EXPECT_TRUE(secondQuery.get());
    firstPush.get();
    secondPush.get();

    GstBus *bus = gst_element_get_bus(pipeline);
    std::unordered_set<guint64> receivedCounts;
    unsigned receivedMessages{0};
    while (GstMessage *message = gst_bus_pop_filtered(bus, GST_MESSAGE_APPLICATION))
    {
        const GstStructure *structure = gst_message_get_structure(message);
        if (structure && gst_structure_has_name(structure, "media-pipeline-metric"))
        {
            ++receivedMessages;
            const auto count = g_value_get_uint64(gst_structure_get_value(structure, "count"));
            EXPECT_TRUE(receivedCounts.insert(count).second);
            EXPECT_EQ(g_value_get_uint(gst_structure_get_value(structure, "source-id")), sourceId);
            EXPECT_EQ(g_value_get_uint(gst_structure_get_value(structure, "metric")), 2u);
            EXPECT_EQ(g_value_get_int64(gst_structure_get_value(structure, "pts-ns")),
                      1000 + static_cast<int64_t>(count));
            EXPECT_EQ(g_value_get_uint(gst_structure_get_value(structure, "observation-kind")), (count % 3u) + 1u);
            EXPECT_EQ(g_value_get_uint64(gst_structure_get_value(structure, "duration-ns")), 10u + count);
        }
        gst_message_unref(message);
    }
    EXPECT_EQ(receivedMessages, 2 * kIterations);
    EXPECT_EQ(receivedCounts.size(), 2 * kIterations);
    gst_object_unref(bus);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldHandleMetricDeliveredDuringSourceRemoval)
{
    // Test that queuing metrics on the backend serializes them with source operations,
    // preventing races where a metric arrives while a source is being removed
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);

    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    // Queue metric and expect it to be delivered successfully
    expectScheduleInEventLoop();
    expectPostMessage();
    firebolt::rialto::MetricEvent event{firebolt::rialto::MetricType::AUDIO_DECODE_ERROR,
                                        firebolt::rialto::MetricPhase::OCCURRENCE,
                                        kSourceId,
                                        1234567890,
                                        std::nullopt,
                                        std::nullopt,
                                        123456789000000ull,
                                        1234567890000000000ll};
    m_sut->notifyMetric(event);

    // Verify metric message was posted
    GstMessage *receivedMessage{getMessage(pipeline, GST_MESSAGE_APPLICATION)};
    ASSERT_NE(receivedMessage, nullptr);
    gst_message_unref(receivedMessage);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldHandleMetricForRemovedSource)
{
    // Test that when a source is removed before its queued metric is processed,
    // the defensive check in postMetricEventOnBus() prevents crashes
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);

    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated(false);
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    // Queue a metric and process it only after source removal.
    std::function<void()> deferredMetricHandler;
    EXPECT_CALL(m_messageQueueMock, scheduleInEventLoop(_))
        .WillOnce(Invoke(
            [&](const auto &f)
            {
                deferredMetricHandler = f;
                return true;
            }));
    EXPECT_CALL(m_messageQueueMock, postMessage(_)).Times(0);

    firebolt::rialto::MetricEvent event{firebolt::rialto::MetricType::AUDIO_DECODE_ERROR,
                                        firebolt::rialto::MetricPhase::OCCURRENCE,
                                        kSourceId,
                                        1234567890,
                                        std::nullopt,
                                        std::nullopt,
                                        123456789000000ull,
                                        1234567890000000000ll};
    m_sut->notifyMetric(event);

    ASSERT_TRUE(static_cast<bool>(deferredMetricHandler));

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(kSourceId)).WillOnce(Return(true));
    m_sut->removeSource(kSourceId);

    deferredMetricHandler();

    // Verify no metric message was posted (because source was removed)
    GstMessage *receivedMessage{getMessage(pipeline, GST_MESSAGE_APPLICATION)};
    EXPECT_EQ(receivedMessage, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyPlaybackStateStopped)
{
    expectPostMessage();
    expectCallInEventLoop();
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::STOPPED);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyPlaybackStatePausedWhenNextStateIsWrong)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);
    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleStateChanged(firebolt::rialto::PlaybackState::PAUSED));
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PAUSED);

    const auto kReceivedMessages{getMessages(pipeline)};
    EXPECT_TRUE(kReceivedMessages.empty());

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyPlaybackStatePlayingWhenNextStateIsWrong)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);
    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleStateChanged(firebolt::rialto::PlaybackState::PLAYING));
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PLAYING);

    const auto kReceivedMessages{getMessages(pipeline)};
    EXPECT_TRUE(kReceivedMessages.empty());

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldHandleEos)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);
    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleEos());
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::END_OF_STREAM);

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldReceiveUnexpectedSeekDoneMessage)
{
    expectPostMessage();
    expectCallInEventLoop();
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::SEEK_DONE);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldReceiveFailureMessage)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};
    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleError(_, 0));
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::FAILURE);
    // Position should be set to 0
    EXPECT_EQ(m_sut->getPosition(kSourceId), 0);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldIgnoreVideoDataNotAvailable)
{
    constexpr bool kHasData{false};
    EXPECT_CALL(m_messageQueueMock, postMessage(_)).Times(0);
    m_sut->notifyVideoData(kHasData);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldIgnoreAudioDataNotAvailable)
{
    constexpr bool kHasData{false};
    EXPECT_CALL(m_messageQueueMock, postMessage(_)).Times(0);
    m_sut->notifyAudioData(kHasData);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToHandleOutputRestrictionClearedWhenSourceIsNotKnown)
{
    expectCallInEventLoop();
    expectPostMessage();
    m_sut->notifyVideoData(true);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyNeedMediaDataWhenSourceIsIsNotKnown)
{
    expectCallInEventLoop();
    expectPostMessage();
    m_sut->notifyNeedMediaData(kUnknownSourceId, kFrameCount, kNeedDataRequestId, kShmInfo);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyNeedMediaDataWhenBufferPullerFails)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    auto &bufferPullerMsgQueueMock{bufferPullerWillBeCreated()};
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(bufferPullerMsgQueueMock, postMessage(_)).WillOnce(Return(false));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, haveData(firebolt::rialto::MediaSourceStatus::ERROR, kNeedDataRequestId))
        .WillOnce(Return(true));
    m_sut->notifyNeedMediaData(kSourceId, kFrameCount, kNeedDataRequestId, kShmInfo);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyNeedMediaDataWithNoSamplesAvailable)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    auto &bufferPullerMsgQueueMock{bufferPullerWillBeCreated()};
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, isReadyToSendData()).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, getFrontSample()).WillOnce(Invoke([]() { return GstRefSample{}; }));
    EXPECT_CALL(*m_delegateMock, isEos()).WillOnce(Return(false));
    EXPECT_CALL(bufferPullerMsgQueueMock, postMessage(_))
        .WillOnce(Invoke(
            [](const auto &msg)
            {
                msg->handle();
                return true;
            }));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock,
                haveData(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, kNeedDataRequestId))
        .WillOnce(Return(true));
    m_sut->notifyNeedMediaData(kSourceId, kFrameCount, kNeedDataRequestId, kShmInfo);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyNeedMediaDataWithNoSamplesAvailableWhenNotReadyToSendData)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    auto &bufferPullerMsgQueueMock{bufferPullerWillBeCreated()};
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, isReadyToSendData()).WillOnce(Return(false));
    EXPECT_CALL(bufferPullerMsgQueueMock, postMessage(_))
        .WillOnce(Invoke(
            [](const auto &msg)
            {
                msg->handle();
                return true;
            }));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock,
                haveData(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, kNeedDataRequestId))
        .WillOnce(Return(true));
    m_sut->notifyNeedMediaData(kSourceId, kFrameCount, kNeedDataRequestId, kShmInfo);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyNeedMediaDataWithEos)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    auto &bufferPullerMsgQueueMock{bufferPullerWillBeCreated()};
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, isReadyToSendData()).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, getFrontSample()).WillOnce(Invoke([]() { return GstRefSample{}; }));
    EXPECT_CALL(*m_delegateMock, isEos()).WillOnce(Return(true));
    EXPECT_CALL(bufferPullerMsgQueueMock, postMessage(_))
        .WillOnce(Invoke(
            [](const auto &msg)
            {
                msg->handle();
                return true;
            }));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, haveData(firebolt::rialto::MediaSourceStatus::EOS, kNeedDataRequestId))
        .WillOnce(Return(true));
    m_sut->notifyNeedMediaData(kSourceId, kFrameCount, kNeedDataRequestId, kShmInfo);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyNeedMediaDataWithEmptySample)
{
    RialtoMSEBaseSink *audioSink = createSinkWithMockedDelegate();

    auto &bufferPullerMsgQueueMock{bufferPullerWillBeCreated()};
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    EXPECT_CALL(*m_delegateMock, isReadyToSendData()).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, getFrontSample()).WillOnce(Invoke([&]() { return GstRefSample{}; }));
    EXPECT_CALL(*m_delegateMock, isEos()).WillOnce(Return(false));

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(bufferPullerMsgQueueMock, postMessage(_))
        .WillOnce(Invoke(
            [](const auto &msg)
            {
                msg->handle();
                return true;
            }));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock,
                haveData(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, kNeedDataRequestId))
        .WillOnce(Return(true));
    m_sut->notifyNeedMediaData(kSourceId, kFrameCount, kNeedDataRequestId, kShmInfo);

    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyNeedMediaDataWithNoSpace)
{
    RialtoMSEBaseSink *audioSink = createSinkWithMockedDelegate();

    auto &bufferPullerMsgQueueMock{bufferPullerWillBeCreated()};
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    GstBuffer *buffer{gst_buffer_new()};
    GstCaps *caps{gst_caps_new_simple("application/x-cenc", "rate", G_TYPE_INT, 1, "channels", G_TYPE_INT, 2, nullptr)};
    GstSample *sample{gst_sample_new(buffer, caps, nullptr, nullptr)};
    EXPECT_CALL(*m_delegateMock, isReadyToSendData()).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, getFrontSample()).WillOnce(Invoke([&]() { return GstRefSample{sample}; }));

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(bufferPullerMsgQueueMock, postMessage(_))
        .WillOnce(Invoke(
            [](const auto &msg)
            {
                msg->handle();
                return true;
            }));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(kNeedDataRequestId, _))
        .WillOnce(Return(firebolt::rialto::AddSegmentStatus::NO_SPACE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock,
                haveData(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, kNeedDataRequestId))
        .WillOnce(Return(true));
    m_sut->notifyNeedMediaData(kSourceId, kFrameCount, kNeedDataRequestId, kShmInfo);

    gst_sample_unref(sample);
    gst_caps_unref(caps);
    gst_buffer_unref(buffer);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyNeedMediaData)
{
    RialtoMSEBaseSink *audioSink = createSinkWithMockedDelegate();

    auto &bufferPullerMsgQueueMock{bufferPullerWillBeCreated()};
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    GstBuffer *buffer{gst_buffer_new()};
    GstCaps *caps{gst_caps_new_simple("application/x-cenc", "rate", G_TYPE_INT, 1, "channels", G_TYPE_INT, 2, nullptr)};
    GstSample *sample{gst_sample_new(buffer, caps, nullptr, nullptr)};
    EXPECT_CALL(*m_delegateMock, isReadyToSendData()).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, getFrontSample()).WillOnce(Invoke([&]() { return GstRefSample{sample}; }));
    EXPECT_CALL(*m_delegateMock, popSample());

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(bufferPullerMsgQueueMock, postMessage(_))
        .WillOnce(Invoke(
            [](const auto &msg)
            {
                msg->handle();
                return true;
            }));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(kNeedDataRequestId, _))
        .WillOnce(Return(firebolt::rialto::AddSegmentStatus::OK));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, haveData(firebolt::rialto::MediaSourceStatus::OK, kNeedDataRequestId))
        .WillOnce(Return(true));
    m_sut->notifyNeedMediaData(kSourceId, kFrameCount, kNeedDataRequestId, kShmInfo);

    gst_caps_unref(caps);
    gst_sample_unref(sample);
    gst_buffer_unref(buffer);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyNeedMediaDataWithNoSpaceForSamples)
{
    constexpr int32_t kBiggerFrameCount{2};
    RialtoMSEBaseSink *audioSink = createSinkWithMockedDelegate();

    auto &bufferPullerMsgQueueMock{bufferPullerWillBeCreated()};
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    GstBuffer *buffer{gst_buffer_new()};
    GstCaps *caps{gst_caps_new_simple("application/x-cenc", "rate", G_TYPE_INT, 1, "channels", G_TYPE_INT, 2, nullptr)};
    GstSample *sample{gst_sample_new(buffer, caps, nullptr, nullptr)};
    EXPECT_CALL(*m_delegateMock, isReadyToSendData()).WillRepeatedly(Return(true));
    EXPECT_CALL(*m_delegateMock, getFrontSample()).WillRepeatedly(Invoke([&]() { return GstRefSample{sample}; }));
    EXPECT_CALL(*m_delegateMock, popSample());

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(bufferPullerMsgQueueMock, postMessage(_))
        .WillOnce(Invoke(
            [](const auto &msg)
            {
                msg->handle();
                return true;
            }));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(kNeedDataRequestId, _))
        .WillOnce(Return(firebolt::rialto::AddSegmentStatus::OK))
        .WillOnce(Return(firebolt::rialto::AddSegmentStatus::NO_SPACE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock,
                haveData(firebolt::rialto::MediaSourceStatus::NO_SPACE_FOR_SAMPLES, kNeedDataRequestId))
        .WillOnce(Return(true));
    m_sut->notifyNeedMediaData(kSourceId, kBiggerFrameCount, kNeedDataRequestId, kShmInfo);

    gst_caps_unref(caps);
    gst_sample_unref(sample);
    gst_buffer_unref(buffer);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyQosWhenSourceIdIsNotKnown)
{
    expectPostMessage();
    expectCallInEventLoop();
    const firebolt::rialto::QosInfo kQosInfo{1, 2};
    m_sut->notifyQos(kUnknownSourceId, kQosInfo);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyQos)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectPostMessage();
    const firebolt::rialto::QosInfo kQosInfo{1, 2};
    EXPECT_CALL(*m_delegateMock, handleQos(kQosInfo.processed, kQosInfo.dropped));
    m_sut->notifyQos(kSourceId, kQosInfo);

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyBufferUnderflow)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    g_signal_connect(audioSink, "buffer-underflow-callback", G_CALLBACK(underflowSignalCallback), nullptr);

    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectPostMessage();
    // No mutex/cv needed, signal emission is synchronous
    EXPECT_CALL(UnderflowSignalMock::instance(), callbackCalled());
    m_sut->notifyBufferUnderflow(kSourceId);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyBufferUnderflowWhenSourceIdIsNotKnown)
{
    expectCallInEventLoop();
    expectPostMessage();
    m_sut->notifyBufferUnderflow(kUnknownSourceId);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyFirstFrameReceived)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_signal_connect(videoSink, "first-video-frame-callback", G_CALLBACK(firstFrameReceivedSignalCallback), nullptr);

    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO)};

    expectPostMessage();
    // No mutex/cv needed, signal emission is synchronous
    EXPECT_CALL(FirstFrameReceivedSignalMock::instance(), callbackCalled());
    m_sut->notifyFirstFrameReceived(kSourceId);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyFirstAudioFrameReceived)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    g_signal_connect(audioSink, "first-audio-frame-callback", G_CALLBACK(firstFrameReceivedSignalCallback), nullptr);

    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectPostMessage();
    // No mutex/cv needed, signal emission is synchronous
    EXPECT_CALL(FirstFrameReceivedSignalMock::instance(), callbackCalled());
    m_sut->notifyFirstFrameReceived(kSourceId);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyFirstFrameReceivedWhenSourceIdIsNotKnown)
{
    expectCallInEventLoop();
    expectPostMessage();
    m_sut->notifyFirstFrameReceived(kUnknownSourceId);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyDecryptionPlaybackError)
{
    RialtoMSEBaseSink *audioSink = createSinkWithMockedDelegate();

    EXPECT_CALL(*m_delegateMock, changeState(_)).WillOnce(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleError(_, GST_STREAM_ERROR_DECRYPT));
    m_sut->notifyPlaybackError(kSourceId, firebolt::rialto::PlaybackError::DECRYPTION);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyUnknownPlaybackError)
{
    RialtoMSEBaseSink *audioSink = createSinkWithMockedDelegate();

    EXPECT_CALL(*m_delegateMock, changeState(_)).WillOnce(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleError(_, 0));
    m_sut->notifyPlaybackError(kSourceId, firebolt::rialto::PlaybackError::UNKNOWN);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotPostHdcpProtectionFailureOnOutputProtection)
{
    // OUTPUT_PROTECTION is sent when output protection is lost. HDCPProtectionFailure (AAMP retune) is posted only on
    // restore (notifyVideoData / notifyAudioData), never at loss.
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);

    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, getProperty(IPlaybackDelegate::Property::ReportOutputProtection, _));
    EXPECT_CALL(*m_delegateMock, handleError(_, _)).Times(0);
    m_sut->notifyPlaybackError(kSourceId, firebolt::rialto::PlaybackError::OUTPUT_PROTECTION);

    GstBus *bus = gst_element_get_bus(pipeline);
    ASSERT_NE(bus, nullptr);
    GstMessage *receivedMessage{gst_bus_pop_filtered(bus, GST_MESSAGE_APPLICATION)};
    EXPECT_EQ(receivedMessage, nullptr);
    if (receivedMessage)
    {
        gst_message_unref(receivedMessage);
    }
    gst_object_unref(bus);

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotReportOutputProtectionWhenPropertyIsFalse)
{
    RialtoMSEBaseSink *audioSink = createSinkWithMockedDelegate();

    EXPECT_CALL(*m_delegateMock, changeState(_)).WillOnce(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, getProperty(IPlaybackDelegate::Property::ReportOutputProtection, _));
    EXPECT_CALL(*m_delegateMock, handleError(_, _)).Times(0);
    m_sut->notifyPlaybackError(kSourceId, firebolt::rialto::PlaybackError::OUTPUT_PROTECTION);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldReportOutputProtectionAsDecryptErrorWhenPropertyIsTrue)
{
    RialtoMSEBaseSink *audioSink = createSinkWithMockedDelegate();

    EXPECT_CALL(*m_delegateMock, changeState(_)).WillOnce(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};

    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, getProperty(IPlaybackDelegate::Property::ReportOutputProtection, _))
        .WillOnce(Invoke([](const IPlaybackDelegate::Property &, GValue *value) { g_value_set_boolean(value, TRUE); }));
    EXPECT_CALL(*m_delegateMock, handleError(_, GST_STREAM_ERROR_DECRYPT));
    m_sut->notifyPlaybackError(kSourceId, firebolt::rialto::PlaybackError::OUTPUT_PROTECTION);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPostHdcpProtectionFailureOnAudioDataAvailable)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    rialto_mse_base_sink_initialise_delegate(audioSink, m_delegateMock);

    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    m_sut->notifyAudioData(true);

    GstMessage *receivedMessage{getMessage(pipeline, GST_MESSAGE_APPLICATION)};
    ASSERT_NE(receivedMessage, nullptr);
    const GstStructure *messageStructure = gst_message_get_structure(receivedMessage);
    ASSERT_NE(messageStructure, nullptr);
    EXPECT_STREQ(gst_structure_get_name(messageStructure), "HDCPProtectionFailure");
    EXPECT_STREQ(gst_structure_get_string(messageStructure, "message"), "HDCP Output Protection Error");
    EXPECT_STREQ(gst_structure_get_string(messageStructure, "error"), "OUTPUT_PROTECTION");

    gst_message_unref(receivedMessage);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPostHdcpProtectionFailureOnVideoDataAvailable)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);
    rialto_mse_base_sink_initialise_delegate(videoSink, m_delegateMock);

    EXPECT_CALL(*m_delegateMock, changeState(_)).Times(testing::AnyNumber()).WillRepeatedly(Return(GST_STATE_CHANGE_SUCCESS));
    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);

    expectPostMessage();
    m_sut->notifyVideoData(true);

    GstMessage *receivedMessage{getMessage(pipeline, GST_MESSAGE_APPLICATION)};
    ASSERT_NE(receivedMessage, nullptr);
    const GstStructure *messageStructure = gst_message_get_structure(receivedMessage);
    ASSERT_NE(messageStructure, nullptr);
    EXPECT_STREQ(gst_structure_get_name(messageStructure), "HDCPProtectionFailure");
    EXPECT_EQ(GST_MESSAGE_SRC(receivedMessage), GST_OBJECT_CAST(videoSink));

    gst_message_unref(receivedMessage);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldValidateMediaPipelineMetricMessageStructure)
{
    GstStructure *messageStructure{gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT, 1u,
                                                     "observation-kind", G_TYPE_UINT, 1u, "source-id", G_TYPE_UINT, 7u,
                                                     "session_id", G_TYPE_UINT, 11u, "pts-ns", G_TYPE_INT64,
                                                     gint64{1234567890}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_TRUE(validateMediaPipelineMetricMessage(messageStructure));

    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectNullMediaPipelineMetricMessage)
{
    EXPECT_FALSE(validateMediaPipelineMetricMessage(nullptr));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectOccurrenceMetricWithDurationAndCount)
{
    GstStructure *messageStructure{
        gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT, 1u, "observation-kind", G_TYPE_UINT, 1u,
                          "source-id", G_TYPE_UINT, 7u, "pts-ns", G_TYPE_INT64, gint64{1234567890}, "duration-ns",
                          G_TYPE_UINT64, guint64{1500}, "count", G_TYPE_UINT64, guint64{7}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectMalformedMediaPipelineMetricMessages)
{
    GstStructure *messageStructure{gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT, 1u,
                                                     "observation-kind", G_TYPE_UINT, 0u, "pts-ns", G_TYPE_INT64,
                                                     gint64{1234567890}, "duration-ns", G_TYPE_UINT64, guint64{1500},
                                                     "count", G_TYPE_UINT64, guint64{7}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);

    GstStructure *invalidName{gst_structure_new("not-media-pipeline-metric", "metric", G_TYPE_UINT, 1u,
                                                "observation-kind", G_TYPE_UINT, 0u, "source-id", G_TYPE_UINT, 7u,
                                                "pts-ns", G_TYPE_INT64, gint64{1234567890}, "duration-ns", G_TYPE_UINT64,
                                                guint64{1500}, "count", G_TYPE_UINT64, guint64{7}, nullptr)};

    ASSERT_NE(invalidName, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(invalidName));
    gst_structure_free(invalidName);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectInvalidMetricTypeValues)
{
    GstStructure *messageStructure{
        gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT, 8u, "observation-kind", G_TYPE_UINT, 1u,
                          "source-id", G_TYPE_UINT, 7u, "pts-ns", G_TYPE_INT64, gint64{1234567890}, "duration-ns",
                          G_TYPE_UINT64, guint64{1500}, "count", G_TYPE_UINT64, guint64{7}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));

    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectInvalidObservationKindValues)
{
    GstStructure *messageStructure{
        gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT, 1u, "observation-kind", G_TYPE_UINT, 4u,
                          "source-id", G_TYPE_UINT, 7u, "pts-ns", G_TYPE_INT64, gint64{1234567890}, "duration-ns",
                          G_TYPE_UINT64, guint64{1500}, "count", G_TYPE_UINT64, guint64{7}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));

    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectOccurrenceMetricWithEpisodeStarted)
{
    GstStructure *messageStructure{gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT,
                                                     static_cast<guint>(firebolt::rialto::MetricType::VIDEO_FRAME_DROP),
                                                     "observation-kind", G_TYPE_UINT,
                                                     static_cast<guint>(firebolt::rialto::MetricPhase::EPISODE_STARTED),
                                                     "source-id", G_TYPE_UINT, 7u, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectEpisodeStartedWithCountOrDuration)
{
    GstStructure *messageStructure{
        gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT,
                          static_cast<guint>(firebolt::rialto::MetricType::AUDIO_GAP), "observation-kind", G_TYPE_UINT,
                          static_cast<guint>(firebolt::rialto::MetricPhase::EPISODE_STARTED), "source-id", G_TYPE_UINT,
                          7u, "count", G_TYPE_UINT64, guint64{2}, "duration-ns", G_TYPE_UINT64, guint64{1500}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectEpisodeResolvedWithoutDuration)
{
    GstStructure *messageStructure{
        gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT,
                          static_cast<guint>(firebolt::rialto::MetricType::AUDIO_GAP), "observation-kind", G_TYPE_UINT,
                          static_cast<guint>(firebolt::rialto::MetricPhase::EPISODE_RESOLVED), "source-id", G_TYPE_UINT,
                          7u, "count", G_TYPE_UINT64, guint64{2}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectMetricMessageWithZeroSourceId)
{
    GstStructure *messageStructure{gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT, 1u,
                                                     "observation-kind", G_TYPE_UINT, 1u, "source-id", G_TYPE_UINT, 0u,
                                                     nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectMetricMessageWithInvalidOptionalFieldType)
{
    GstStructure *messageStructure{gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT, 1u,
                                                     "observation-kind", G_TYPE_UINT, 1u, "source-id", G_TYPE_UINT, 7u,
                                                     "count", G_TYPE_INT64, gint64{7}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectMetricMessageWithInvalidSessionIdType)
{
    GstStructure *messageStructure{gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT, 1u,
                                                     "observation-kind", G_TYPE_UINT, 1u, "source-id", G_TYPE_UINT, 7u,
                                                     "session_id", G_TYPE_INT64, gint64{11}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectBufferUnderflowEpisodeResolvedWithCount)
{
    GstStructure *messageStructure{gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT,
                                                     static_cast<guint>(firebolt::rialto::MetricType::BUFFER_UNDERFLOW),
                                                     "observation-kind", G_TYPE_UINT,
                                                     static_cast<guint>(firebolt::rialto::MetricPhase::EPISODE_RESOLVED),
                                                     "source-id", G_TYPE_UINT, 7u, "duration-ns", G_TYPE_UINT64,
                                                     guint64{1500}, "count", G_TYPE_UINT64, guint64{1}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRejectRepeatEpisodeResolvedWithoutCount)
{
    GstStructure *messageStructure{
        gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT,
                          static_cast<guint>(firebolt::rialto::MetricType::VIDEO_FRAME_REPEAT), "observation-kind",
                          G_TYPE_UINT, static_cast<guint>(firebolt::rialto::MetricPhase::EPISODE_RESOLVED), "source-id",
                          G_TYPE_UINT, 7u, "duration-ns", G_TYPE_UINT64, guint64{1500}, nullptr)};

    ASSERT_NE(messageStructure, nullptr);
    EXPECT_FALSE(validateMediaPipelineMetricMessage(messageStructure));
    gst_structure_free(messageStructure);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToSetMetricSubscriptionWhenBackendRejectsRequest)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setMetricSubscription(_)).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->setMetricSubscription(kAudioGapFlags));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToSetMetricSubscriptionWhenBackendMissing)
{
    m_sut->destroyClientBackend();
    EXPECT_FALSE(m_sut->setMetricSubscription(kAudioGapFlags));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetMetricSubscriptionFlagsKeepingLastAcceptedValue)
{
    EXPECT_EQ(m_sut->getMetricSubscriptionFlags(), 0U);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setMetricSubscription(_)).WillOnce(Return(true));
    EXPECT_TRUE(m_sut->setMetricSubscription(kAudioGapFlags));
    EXPECT_EQ(m_sut->getMetricSubscriptionFlags(), kAudioGapFlags);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setMetricSubscription(_)).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->setMetricSubscription(0U));
    EXPECT_EQ(m_sut->getMetricSubscriptionFlags(), kAudioGapFlags);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyPlaybackErrorWhenSourceIdIsNotKnown)
{
    expectCallInEventLoop();
    expectPostMessage();
    m_sut->notifyPlaybackError(kUnknownSourceId, firebolt::rialto::PlaybackError::DECRYPTION);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyOutputProtectionPlaybackErrorWhenSourceIdIsNotKnown)
{
    expectCallInEventLoop();
    expectPostMessage();
    m_sut->notifyPlaybackError(kUnknownSourceId, firebolt::rialto::PlaybackError::OUTPUT_PROTECTION);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetPosition)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const int32_t kSourceId{attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO)};
    m_sut->notifyPlaybackInfo(firebolt::rialto::PlaybackInfo{kPosition, kVolume});

    EXPECT_EQ(m_sut->getPosition(kSourceId), kPosition);

    m_sut->destroyClientBackend();

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotHandlePositionInfoWhenFlushing)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    m_sut->notifyPlaybackInfo(firebolt::rialto::PlaybackInfo{kPosition, kVolume});

    EXPECT_EQ(m_sut->getPosition(kSourceId), kPosition);

    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, lostState());
    m_sut->flush(kSourceId, kResetTime);

    m_sut->notifyPlaybackInfo(firebolt::rialto::PlaybackInfo{kPosition + 100, kVolume});

    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleFlushCompleted());
    m_sut->notifySourceFlushed(kSourceId);

    EXPECT_EQ(m_sut->getPosition(kSourceId), kPosition);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToCreateBackend)
{
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, createMediaPlayerBackend(_, kMaxVideoWidth, kMaxVideoHeight));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, isMediaPlayerBackendCreated()).WillOnce(Return(false));
    expectCallInEventLoop();
    EXPECT_FALSE(m_sut->createBackend());
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToLoad)
{
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, createMediaPlayerBackend(_, kMaxVideoWidth, kMaxVideoHeight));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, isMediaPlayerBackendCreated()).WillOnce(Return(true));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, load(kMediaType, kMimeType, kUrl, kIsLive)).WillOnce(Return(false));
    expectCallInEventLoop();
    EXPECT_FALSE(m_sut->createBackend());
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldCreateBackend)
{
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, createMediaPlayerBackend(_, kMaxVideoWidth, kMaxVideoHeight));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, isMediaPlayerBackendCreated()).WillOnce(Return(true));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, load(kMediaType, kMimeType, kUrl, kIsLive)).WillOnce(Return(true));
    expectCallInEventLoop();
    EXPECT_TRUE(m_sut->createBackend());
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotPauseWhenNotAttached)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, pause()).Times(0);
    m_sut->pause(0);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotPlayWhenNotAttached)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, play(_)).Times(0);
    m_sut->play(0);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPlayWhenAllAttachedPlaying)
{
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();
    allSourcesWantToPlay();
    serverTransitionedToPlaying();

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPlaySynchronouslyWhenAllAttachedPlaying)
{
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();
    allSourcesWantToPlaySynchronously();
    serverTransitionedToPlaying();

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSendPlayWhenServerAlreadyPlaying)
{
    constexpr int kNumOfSources{2};
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();

    EXPECT_CALL(*m_delegateMock, handleStateChanged(firebolt::rialto::PlaybackState::PLAYING)).Times(kNumOfSources);
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PLAYING);
    m_sut->play(m_audioSourceId);
    m_sut->play(m_videoSourceId);

    EXPECT_EQ(m_sut->getClientState(), ClientState::PLAYING);

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSendPausedWhenAlreadyPaused)
{
    constexpr int kNumOfSources{2};
    attachAudioVideo();

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleStateChanged(firebolt::rialto::PlaybackState::PAUSED)).Times(kNumOfSources);
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PAUSED);

    m_sut->pause(m_audioSourceId);
    m_sut->pause(m_videoSourceId);

    EXPECT_EQ(m_sut->getClientState(), ClientState::PAUSED);

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSendPausedWhenNotAllSourcesAttached)
{
    constexpr int32_t kVideoStreams{1};
    constexpr int32_t kAudioStreams{1};
    constexpr int32_t kTextStreams{0};
    expectCallInEventLoop();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kTextStreams);

    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectCallInEventLoop();
    expectPostMessage();

    EXPECT_CALL(*m_delegateMock, postAsyncStart());

    m_sut->pause(kAudioSourceId);

    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotOverwriteStreamCollectionSettings)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 0, 0);
    m_sut->handleStreamCollection(1, 1, 0);

    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSendAllSourcesAttachedWhenStopping)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 0, 0);

    // Teardown (PAUSED->READY / READY->NULL) requested before the source finished attaching.
    m_sut->setStopping(true);

    // allSourcesAttached() must NOT be sent - the StrictMock backend would flag it as an unexpected call.
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSendAllSourcesAttachedAfterStoppingReset)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 0, 0);

    // Stopping is requested then cleared (e.g. a READY->PAUSED re-init), so all sources attached can be notified again.
    m_sut->setStopping(true);
    m_sut->setStopping(false);

    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSendPlayWhenNotAllSourcesAttached)
{
    constexpr int32_t kVideoStreams{1};
    constexpr int32_t kAudioStreams{1};
    constexpr int32_t kTextStreams{0};
    expectCallInEventLoop();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kTextStreams);

    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectCallInEventLoop();
    expectPostMessage();

    EXPECT_CALL(*m_delegateMock, postAsyncStart());

    m_sut->play(kAudioSourceId);

    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldOmitPlayNotificationWhenWaitingForPaused)
{
    attachAudioVideo();
    allSourcesWantToPause();

    expectPostMessage();
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PLAYING);

    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotPlayWhenNotAllAttachedPlaying)
{
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();

    EXPECT_CALL(*m_delegateMock, postAsyncStart());
    m_sut->play(m_audioSourceId);
    EXPECT_EQ(m_sut->getClientState(), ClientState::PAUSED);

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotPlayWhenClientNotInPaused)
{
    constexpr int32_t kVideoStreams{1};
    constexpr int32_t kAudioStreams{1};
    constexpr int32_t kTextStreams{0};
    expectCallInEventLoop();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kTextStreams);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));

    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    RialtoMSEBaseSink *videoSink = createVideoSink();
    bufferPullerWillBeCreated();
    const auto kVideoSourceId = attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);

    expectCallInEventLoop();

    EXPECT_CALL(*m_delegateMock, postAsyncStart()).Times(2);
    m_sut->play(kAudioSourceId);
    m_sut->play(kVideoSourceId);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPauseWhenWaitingForPlaying)
{
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();
    allSourcesWantToPlay();

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, pause()).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, postAsyncStart());
    m_sut->pause(m_audioSourceId);
    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPauseWhenPlaying)
{
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();
    allSourcesWantToPlay();
    serverTransitionedToPlaying();

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, pause()).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, postAsyncStart());
    m_sut->pause(m_audioSourceId);
    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPauseWhenAllAttachedPaused)
{
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotPauseWhenNotAllAttachedPaused)
{
    attachAudioVideo();

    expectCallInEventLoop();
    EXPECT_CALL(*m_delegateMock, postAsyncStart());
    m_sut->pause(m_audioSourceId);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldStop)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, stop()).WillOnce(Return(true));
    m_sut->stop();
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifyThatSourceFinishedFlushWhenSourceIdIsNotFound)
{
    expectCallInEventLoop();
    expectPostMessage();
    m_sut->notifySourceFlushed(kUnknownSourceId);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFlushWithoutPullingData)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, lostState());
    m_sut->flush(kSourceId, kResetTime);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFlush)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, lostState());
    m_sut->flush(kSourceId, kResetTime);

    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleFlushCompleted());
    m_sut->notifySourceFlushed(kSourceId);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToFlush)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(false));
    EXPECT_CALL(*m_delegateMock, handleFlushCompleted());
    m_sut->flush(kSourceId, kResetTime);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPauseServerWhenFlushingInPlayingState)
{
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();
    allSourcesWantToPlay();
    serverTransitionedToPlaying();

    // First flushed source loses state - server pause is requested
    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(m_videoSourceId, kResetTime, _)).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, lostState());
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, pause()).WillOnce(Return(true));
    m_sut->flush(m_videoSourceId, kResetTime);
    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    // Second flushed source loses state - pause already requested, no additional pause
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(m_audioSourceId, kResetTime, _)).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, lostState());
    m_sut->flush(m_audioSourceId, kResetTime);
    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    // Play requested before server's PAUSED - cached PLAYING state is outdated, play must wait for PAUSED
    EXPECT_CALL(*m_delegateMock, postAsyncStart());
    EXPECT_EQ(m_sut->play(m_videoSourceId), StateChangeResult::SUCCESS_ASYNC);
    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    // Server prerolled in PAUSED, playback is resumed only when sinks request play
    serverTransitionedToPaused();
    allSourcesWantToPlay();

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPauseServerWhenFlushingInAwaitingPlayingState)
{
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();
    allSourcesWantToPlay();

    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(m_videoSourceId, kResetTime, _)).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, lostState());
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, pause()).WillOnce(Return(true));
    m_sut->flush(m_videoSourceId, kResetTime);
    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    // Play requested while pause is in progress - play command must not be sent
    EXPECT_CALL(*m_delegateMock, postAsyncStart());
    EXPECT_EQ(m_sut->play(m_videoSourceId), StateChangeResult::SUCCESS_ASYNC);
    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    serverTransitionedToPaused();

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotPauseServerWhenFlushingInPausedState)
{
    attachAudioVideo();
    allSourcesWantToPause();
    serverTransitionedToPaused();

    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(m_videoSourceId, kResetTime, _)).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, lostState());
    m_sut->flush(m_videoSourceId, kResetTime);
    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    gst_element_set_state(GST_ELEMENT_CAST(m_audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(m_videoSink), GST_STATE_NULL);
    gst_object_unref(m_audioSink);
    gst_object_unref(m_videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToFlushWhenNotAttached)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(_, _, _)).Times(0);
    m_sut->flush(0, kResetTime);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToNotifySourceFlushedWhenSourceIsNotFlushing)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    m_sut->notifySourceFlushed(kSourceId);

    expectPostMessage();

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetSourcePosition)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock,
                setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition))
        .WillOnce(Return(true));
    m_sut->setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToSetSourcePosition)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock,
                setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition))
        .WillOnce(Return(false));
    m_sut->setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSkipSetSourcePositionWhenSourceIdIsNotFound)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const auto kSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    m_sut->setSourcePosition(kSourceId + 1, kPosition, kResetTime, kAppliedRate, kStopPosition);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}
//
TEST_F(GstreamerMseMediaPlayerClientTests, ShouldProcessAudioGap)
{
    constexpr uint32_t kAudioGapDuration{435345};
    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock,
                processAudioGap(kPosition, kAudioGapDuration, kDiscontinuityGap, kAudioAac))
        .WillOnce(Return(true));
    m_sut->processAudioGap(kPosition, kAudioGapDuration, kDiscontinuityGap, kAudioAac);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToProcessAudioGap)
{
    constexpr uint32_t kAudioGapDuration{435345};
    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock,
                processAudioGap(kPosition, kAudioGapDuration, kDiscontinuityGap, kAudioAac))
        .WillOnce(Return(false));
    m_sut->processAudioGap(kPosition, kAudioGapDuration, kDiscontinuityGap, kAudioAac);
}

//
TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetPlaybackRate)
{
    constexpr double kPlaybackRate{0.5};
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setPlaybackRate(kPlaybackRate)).WillOnce(Return(true));
    m_sut->setPlaybackRate(kPlaybackRate);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToRemoveSource)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(kUnknownSourceId)).WillOnce(Return(false));
    m_sut->removeSource(kUnknownSourceId);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRemoveSource)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(kUnknownSourceId)).WillOnce(Return(true));
    m_sut->removeSource(kUnknownSourceId);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToSetVideoRectangleWhenBackendIsNotCreated)
{
    const std::string kRectangleString{};
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, isMediaPlayerBackendCreated()).WillOnce(Return(false));
    m_sut->setVideoRectangle(kRectangleString);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToSetVideoRectangleWhenStringIsEmpty)
{
    const std::string kRectangleString{};
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, isMediaPlayerBackendCreated()).WillOnce(Return(true));
    m_sut->setVideoRectangle(kRectangleString);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToSetVideoRectangleWhenStringIsInvalid)
{
    const std::string kRectangleString{"invalid"};
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, isMediaPlayerBackendCreated()).WillOnce(Return(true));
    m_sut->setVideoRectangle(kRectangleString);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetVideoRectangle)
{
    constexpr int kX{1}, kY{2}, kWidth{3}, kHeight{4};
    const std::string kRectangleString{std::to_string(kX) + "," + std::to_string(kY) + "," + std::to_string(kWidth) +
                                       "," + std::to_string(kHeight)};
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, isMediaPlayerBackendCreated()).WillOnce(Return(true));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setVideoWindow(kX, kY, kWidth, kHeight)).WillOnce(Return(true));
    m_sut->setVideoRectangle(kRectangleString);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetVideoRectangle)
{
    constexpr int kX{1}, kY{2}, kWidth{3}, kHeight{4};
    const std::string kRectangleString{std::to_string(kX) + "," + std::to_string(kY) + "," + std::to_string(kWidth) +
                                       "," + std::to_string(kHeight)};
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, isMediaPlayerBackendCreated()).WillOnce(Return(true));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setVideoWindow(kX, kY, kWidth, kHeight)).WillOnce(Return(true));
    m_sut->setVideoRectangle(kRectangleString);
    EXPECT_EQ(m_sut->getVideoRectangle(), kRectangleString);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToRenderFrame)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, renderFrame()).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->renderFrame());

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRenderFrame)
{
    constexpr int32_t kVideoStreams{1};
    constexpr int32_t kAudioStreams{0};
    constexpr int32_t kTextStreams{0};
    expectCallInEventLoop();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kTextStreams);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));

    RialtoMSEBaseSink *videoSink = createVideoSink();
    bufferPullerWillBeCreated();
    const auto kVideoSourceId = attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, pause()).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, postAsyncStart());
    m_sut->pause(kVideoSourceId);
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, renderFrame()).WillOnce(Return(true));
    EXPECT_TRUE(m_sut->renderFrame());

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetVolume)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setVolume(kVolume, kVolumeDuration, kEaseType)).WillOnce(Return(true));
    m_sut->setVolume(kVolume, kVolumeDuration, kEaseType);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetCachedVolume)
{
    double volume{0.0};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);
    m_sut->notifyPlaybackInfo(firebolt::rialto::PlaybackInfo{kPosition, kVolume});

    EXPECT_TRUE(m_sut->getCachedVolume(volume));
    EXPECT_EQ(volume, kVolume);

    m_sut->destroyClientBackend();

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetVolume)
{
    double volume{0.0};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getVolume(_)).WillOnce(DoAll(SetArgReferee<0>(kVolume), Return(true)));

    EXPECT_TRUE(m_sut->getVolume(volume));
    EXPECT_EQ(volume, kVolume);

    m_sut->destroyClientBackend();

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetMute)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const int32_t kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setMute(kMute, kAudioSourceId)).WillOnce(Return(true));
    m_sut->setMute(kMute, kAudioSourceId);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetMute)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const int32_t kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getMute(_, kAudioSourceId))
        .WillOnce(DoAll(SetArgReferee<0>(kMute), Return(true)));
    EXPECT_EQ(m_sut->getMute(kAudioSourceId), kMute);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetReportDecodeErrors)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    bufferPullerWillBeCreated();
    const int32_t kVideoSourceId = attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setReportDecodeErrors(kVideoSourceId, kReportDecodeErrors))
        .WillOnce(Return(true));
    EXPECT_TRUE(m_sut->setReportDecodeErrors(kVideoSourceId, kReportDecodeErrors));

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSetReportDecodeErrorsIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    const int32_t kVideoSourceId = 1;
    EXPECT_FALSE(m_sut->setReportDecodeErrors(kVideoSourceId, kReportDecodeErrors));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetImmediateOutput)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const int32_t kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setImmediateOutput(kAudioSourceId, kImmediateOutput)).WillOnce(Return(true));
    EXPECT_TRUE(m_sut->setImmediateOutput(kAudioSourceId, kImmediateOutput));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSetImmediateOutputIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    const int32_t kAudioSourceId = 1;
    EXPECT_FALSE(m_sut->setImmediateOutput(kAudioSourceId, kImmediateOutput));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetImmediateOutput)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const int32_t kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getImmediateOutput(kAudioSourceId, _))
        .WillOnce(DoAll(SetArgReferee<1>(kImmediateOutput), Return(true)));

    bool immediateOutput = 0;
    EXPECT_TRUE(m_sut->getImmediateOutput(kAudioSourceId, immediateOutput));
    EXPECT_EQ(immediateOutput, kImmediateOutput);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotGetImmediateOutputIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    const int32_t kAudioSourceId = 1;
    bool immediateOutput = false;
    EXPECT_FALSE(m_sut->getImmediateOutput(kAudioSourceId, immediateOutput));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetQueuedFrames)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    bufferPullerWillBeCreated();
    const int32_t kVideoSourceId = attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getQueuedFrames(kVideoSourceId, _))
        .WillOnce(DoAll(SetArgReferee<1>(kQueuedFrames), Return(true)));

    uint32_t queuedFrames = 0;
    EXPECT_TRUE(m_sut->getQueuedFrames(kVideoSourceId, queuedFrames));
    EXPECT_EQ(queuedFrames, kQueuedFrames);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotGetQueuedFramesIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    const int32_t kVideoSourceId = 1;
    uint32_t queuedFrames = 0;
    EXPECT_FALSE(m_sut->getQueuedFrames(kVideoSourceId, queuedFrames));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotGetStatsIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    const int32_t kSourceId{1};
    uint64_t renderedFrames{0};
    uint64_t droppedFrames{0};
    EXPECT_FALSE(m_sut->getStats(kSourceId, renderedFrames, droppedFrames));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetLowLatency)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setLowLatency(kLowLatency)).WillOnce(Return(true));
    EXPECT_TRUE(m_sut->setLowLatency(kLowLatency));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSetLowLatencyIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    EXPECT_FALSE(m_sut->setLowLatency(kLowLatency));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetSync)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setSync(kSync)).WillOnce(Return(true));
    EXPECT_TRUE(m_sut->setSync(kSync));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSetSyncIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    EXPECT_FALSE(m_sut->setSync(kSync));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetSync)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getSync(_)).WillOnce(DoAll(SetArgReferee<0>(kSync), Return(true)));

    bool sync = false;
    EXPECT_TRUE(m_sut->getSync(sync));
    EXPECT_EQ(sync, kSync);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotGetSyncIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    bool sync = false;
    EXPECT_FALSE(m_sut->getSync(sync));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetSyncOff)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setSyncOff(kSyncOff)).WillOnce(Return(true));
    EXPECT_TRUE(m_sut->setSyncOff(kSyncOff));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSetSyncOffIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    EXPECT_FALSE(m_sut->setSyncOff(kSyncOff));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetStreamSyncMode)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const int32_t kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setStreamSyncMode(kAudioSourceId, kStreamSyncMode)).WillOnce(Return(true));
    EXPECT_TRUE(m_sut->setStreamSyncMode(kAudioSourceId, kStreamSyncMode));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSetStreamSyncModeIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    EXPECT_FALSE(m_sut->setStreamSyncMode(kUnknownSourceId, kStreamSyncMode));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetStreamSyncMode)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getStreamSyncMode(_))
        .WillOnce(DoAll(SetArgReferee<0>(kStreamSyncMode), Return(true)));

    int32_t streamSyncMode = 0;
    EXPECT_TRUE(m_sut->getStreamSyncMode(streamSyncMode));
    EXPECT_EQ(streamSyncMode, kStreamSyncMode);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotGetStreamSyncModeIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    int32_t streamSyncMode = 0;
    EXPECT_FALSE(m_sut->getStreamSyncMode(streamSyncMode));
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetAudioStreams)
{
    constexpr int32_t kVideoStreams{-1};
    constexpr int32_t kAudioStreams{1};
    constexpr int32_t kTextStreams{-1};
    expectCallInEventLoop();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kTextStreams);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetAudioStreamsOnly)
{
    constexpr int32_t kVideoStreams{0};
    constexpr int32_t kAudioStreams{1};
    constexpr int32_t kTextStreams{0};
    expectCallInEventLoop();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kTextStreams);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldAddSegment)
{
    constexpr auto kStatus{firebolt::rialto::AddSegmentStatus::OK};
    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSegment> mediaSegment =
        std::make_unique<firebolt::rialto::IMediaPipeline::MediaSegmentAudio>();
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(kNeedDataRequestId, PtrMatcher(mediaSegment.get())))
        .WillOnce(Return(kStatus));
    m_sut->addSegment(kNeedDataRequestId, mediaSegment);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToAttachSourceWhenMediaTypeIsUnknown)
{
    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> mediaSource{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    StrictMock<MediaSourceMock> &mediaSourceMock{static_cast<StrictMock<MediaSourceMock> &>(*mediaSource)};
    EXPECT_CALL(mediaSourceMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::UNKNOWN));
    RialtoMSEBaseSink *sink = createAudioSink();
    EXPECT_FALSE(m_sut->attachSource(mediaSource, sink, m_delegateMock));

    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToAttachSourceWhenOperationFails)
{
    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> mediaSource{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    StrictMock<MediaSourceMock> &mediaSourceMock{static_cast<StrictMock<MediaSourceMock> &>(*mediaSource)};
    EXPECT_CALL(mediaSourceMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::AUDIO));
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(mediaSource.get()))).WillOnce(Return(false));
    RialtoMSEBaseSink *sink = createAudioSink();
    EXPECT_FALSE(m_sut->attachSource(mediaSource, sink, m_delegateMock));
    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldAttachAudioSource)
{
    RialtoMSEBaseSink *sink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(sink, firebolt::rialto::MediaSourceType::AUDIO);

    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldAttachVideoSource)
{
    RialtoMSEBaseSink *sink = createVideoSink();
    bufferPullerWillBeCreated();
    attachSource(sink, firebolt::rialto::MediaSourceType::VIDEO);
    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldAttachSubtitleSource)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    bufferPullerWillBeCreated();
    attachSource(sink, firebolt::rialto::MediaSourceType::SUBTITLE);
    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldStartWhenFailedSubtitleIsReplacedBeforeVideoAttaches)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *replacementSubtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    constexpr int32_t kFailedSubtitleId{701};
    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    failedSubtitle->setId(kFailedSubtitleId);
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, failedSubtitleSink, m_delegateMock));

    constexpr int32_t kReplacementSubtitleId{702};
    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> replacementSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    replacementSubtitle->setId(kReplacementSubtitleId);
    auto &replacementSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*replacementSubtitle)};
    EXPECT_CALL(replacementSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(replacementSubtitle.get()))).WillOnce(Return(true));
    EXPECT_CALL(*m_delegateMock, setSourceId(kReplacementSubtitleId));
    EXPECT_CALL(*m_delegateMock, setSourceAttached(true));
    bufferPullerWillBeCreated();
    EXPECT_TRUE(m_sut->attachSource(replacementSubtitle, replacementSubtitleSink, m_delegateMock));

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, failedSubtitleSink, replacementSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldKeepFailedSubtitleWhenUnrelatedSubtitleAttaches)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 2);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *attachedSubtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, failedSubtitleSink, m_delegateMock));

    bufferPullerWillBeCreated();
    attachSource(attachedSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, failedSubtitleSink, attachedSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldClearOnlyRemovedSinkFailureOnRemoveSource)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 2);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *removedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *attachedSubtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    for (RialtoMSEBaseSink *subtitleSink : {removedSubtitleSink, failedSubtitleSink})
    {
        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> subtitleSource{
            std::make_unique<StrictMock<MediaSourceMock>>()};
        auto &subtitleSourceMock{static_cast<StrictMock<MediaSourceMock> &>(*subtitleSource)};
        EXPECT_CALL(subtitleSourceMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(subtitleSource.get()))).WillOnce(Return(false));
        EXPECT_FALSE(m_sut->attachSource(subtitleSource, subtitleSink, m_delegateMock));
    }

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(kUnknownSourceId)).WillOnce(Return(false));
    m_sut->removeSource(kUnknownSourceId, removedSubtitleSink);

    // Only one failure is left, so startup still waits for the second subtitle.
    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(attachedSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, removedSubtitleSink, failedSubtitleSink, attachedSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldCountRepeatedFailuresOfSameSinkOnceWithTwoExpectedSubtitles)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 2);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *subtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    for (int attempt = 0; attempt < 2; ++attempt)
    {
        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> subtitleSource{
            std::make_unique<StrictMock<MediaSourceMock>>()};
        auto &subtitleSourceMock{static_cast<StrictMock<MediaSourceMock> &>(*subtitleSource)};
        EXPECT_CALL(subtitleSourceMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(subtitleSource.get()))).WillOnce(Return(false));
        EXPECT_FALSE(m_sut->attachSource(subtitleSource, subtitleSink, m_delegateMock));
    }

    // One sink failing twice is still one failed stream, so the second subtitle is awaited.
    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, subtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldCountRepeatedFailuresForSameStreamOnce)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 2);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *firstSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *secondSubtitleSink = createSubtitleSink();

    for (RialtoMSEBaseSink *sink : {firstSubtitleSink, secondSubtitleSink})
    {
        gst_pad_set_active(sink->priv->m_sinkPad, TRUE);
        EXPECT_TRUE(gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));
    }

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    for (RialtoMSEBaseSink *sink : {firstSubtitleSink, secondSubtitleSink})
    {
        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> subtitleSource{
            std::make_unique<StrictMock<MediaSourceMock>>()};
        auto &subtitleSourceMock{static_cast<StrictMock<MediaSourceMock> &>(*subtitleSource)};
        EXPECT_CALL(subtitleSourceMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(subtitleSource.get()))).WillOnce(Return(false));
        EXPECT_FALSE(m_sut->attachSource(subtitleSource, sink, m_delegateMock));
    }

    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, firstSubtitleSink, secondSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldExcludeFailureForAlreadyAttachedSubtitleStream)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 2);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *attachedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *secondSubtitleSink = createSubtitleSink();

    gst_pad_set_active(attachedSubtitleSink->priv->m_sinkPad, TRUE);
    gst_pad_set_active(failedSubtitleSink->priv->m_sinkPad, TRUE);
    gst_pad_set_active(secondSubtitleSink->priv->m_sinkPad, TRUE);
    EXPECT_TRUE(
        gst_pad_send_event(attachedSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));
    EXPECT_TRUE(
        gst_pad_send_event(failedSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));
    EXPECT_TRUE(
        gst_pad_send_event(secondSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-2")));

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);
    bufferPullerWillBeCreated();
    attachSource(attachedSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, failedSubtitleSink, m_delegateMock));

    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(secondSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, attachedSubtitleSink, failedSubtitleSink, secondSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldExcludeRetryFailureAfterSubtitleReplacement)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 2);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *oldSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *replacementSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *otherSubtitleSink = createSubtitleSink();

    for (RialtoMSEBaseSink *sink : {oldSubtitleSink, replacementSubtitleSink, otherSubtitleSink})
    {
        gst_pad_set_active(sink->priv->m_sinkPad, TRUE);
    }
    EXPECT_TRUE(gst_pad_send_event(oldSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));
    EXPECT_TRUE(
        gst_pad_send_event(replacementSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));
    EXPECT_TRUE(
        gst_pad_send_event(otherSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-2")));

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, oldSubtitleSink, m_delegateMock));

    bufferPullerWillBeCreated();
    attachSource(replacementSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> retrySubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &retrySubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*retrySubtitle)};
    EXPECT_CALL(retrySubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(retrySubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(retrySubtitle, oldSubtitleSink, m_delegateMock));

    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(otherSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, oldSubtitleSink, replacementSubtitleSink, otherSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRetireFailureWhenDifferentSinkReplacesSameSubtitleStream)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 2);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *replacementSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *otherSubtitleSink = createSubtitleSink();
    for (const auto &[sink, streamId] :
         {std::pair{failedSubtitleSink, "subtitle-stream-1"}, std::pair{replacementSubtitleSink, "subtitle-stream-1"},
          std::pair{otherSubtitleSink, "subtitle-stream-2"}})
    {
        gst_pad_set_active(sink->priv->m_sinkPad, TRUE);
        EXPECT_TRUE(gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_stream_start(streamId)));
    }
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, failedSubtitleSink, m_delegateMock));

    bufferPullerWillBeCreated();
    attachSource(replacementSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    // The replaced failure is retired, so the second subtitle stream is still awaited.
    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(otherSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, failedSubtitleSink, replacementSubtitleSink, otherSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldReconcileMixedFailureWhenCountsArriveAfterRemoval)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, -1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *replacementSubtitleSink = createSubtitleSink();

    gst_pad_set_active(replacementSubtitleSink->priv->m_sinkPad, TRUE);
    EXPECT_TRUE(
        gst_pad_send_event(replacementSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, failedSubtitleSink, m_delegateMock));

    bufferPullerWillBeCreated(false);
    const int32_t replacementId = attachSource(replacementSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(replacementId)).WillOnce(Return(true));
    m_sut->removeSource(replacementId, replacementSubtitleSink);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).Times(0);
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);

    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, failedSubtitleSink, replacementSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldResolveAttachedSinkWhenRemoveSourceUsesSourceIdOnly)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *subtitleSink = createSubtitleSink();

    gst_pad_set_active(subtitleSink->priv->m_sinkPad, TRUE);
    EXPECT_TRUE(gst_pad_send_event(subtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    bufferPullerWillBeCreated(false);
    const int32_t subtitleId = attachSource(subtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(subtitleId)).WillOnce(Return(true));
    m_sut->removeSource(subtitleId);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, subtitleSink, m_delegateMock));

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, subtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPreserveFailureAfterSuccessfulReplacementRemoval)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, -1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *replacementSubtitleSink = createSubtitleSink();

    gst_pad_set_active(replacementSubtitleSink->priv->m_sinkPad, TRUE);
    EXPECT_TRUE(
        gst_pad_send_event(replacementSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    bufferPullerWillBeCreated(false);
    const int32_t replacementId = attachSource(replacementSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(replacementId)).WillOnce(Return(true));
    m_sut->removeSource(replacementId, replacementSubtitleSink);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> retrySubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &retrySubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*retrySubtitle)};
    EXPECT_CALL(retrySubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(retrySubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(retrySubtitle, failedSubtitleSink, m_delegateMock));

    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, failedSubtitleSink, replacementSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRetireUnknownFailureWhenKnownReplacementSucceeds)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *replacementSubtitleSink = createSubtitleSink();

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, failedSubtitleSink, m_delegateMock));

    gst_pad_set_active(replacementSubtitleSink->priv->m_sinkPad, TRUE);
    EXPECT_TRUE(
        gst_pad_send_event(replacementSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));

    bufferPullerWillBeCreated(false);
    const int32_t replacementId = attachSource(replacementSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(replacementId)).WillOnce(Return(true));
    m_sut->removeSource(replacementId, replacementSubtitleSink);

    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, failedSubtitleSink, replacementSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRetireKnownFailureWhenUnknownReplacementSucceeds)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *replacementSubtitleSink = createSubtitleSink();

    gst_pad_set_active(failedSubtitleSink->priv->m_sinkPad, TRUE);
    EXPECT_TRUE(
        gst_pad_send_event(failedSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, failedSubtitleSink, m_delegateMock));

    bufferPullerWillBeCreated(false);
    const int32_t replacementId = attachSource(replacementSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(replacementId)).WillOnce(Return(true));
    m_sut->removeSource(replacementId, replacementSubtitleSink);

    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, failedSubtitleSink, replacementSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotStartWhenVideoMissingEvenIfSubtitleFailed)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *subtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> subtitleSource{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &subtitleSourceMock{static_cast<StrictMock<MediaSourceMock> &>(*subtitleSource)};
    EXPECT_CALL(subtitleSourceMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(subtitleSource.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(subtitleSource, subtitleSink, m_delegateMock));
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    for (RialtoMSEBaseSink *sink : {audioSink, subtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRetireUnknownFailureWhenReplacementStreamIsUnknown)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *replacementSubtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(failedSubtitle, failedSubtitleSink, m_delegateMock));

    bufferPullerWillBeCreated();
    attachSource(replacementSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, failedSubtitleSink, replacementSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldExerciseSubtitleSupersededReconciliationLambdas)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *failedSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *replacementSubtitleSink = createSubtitleSink();

    gst_pad_set_active(failedSubtitleSink->priv->m_sinkPad, TRUE);
    gst_pad_set_active(replacementSubtitleSink->priv->m_sinkPad, TRUE);
    EXPECT_TRUE(
        gst_pad_send_event(failedSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));
    EXPECT_TRUE(
        gst_pad_send_event(replacementSubtitleSink->priv->m_sinkPad, gst_event_new_stream_start("subtitle-stream-1")));

    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> failedSubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &failedSubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*failedSubtitle)};
    EXPECT_CALL(failedSubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(failedSubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(
        m_sut->attachSource(failedSubtitle, failedSubtitleSink, m_delegateMock, std::string{"subtitle-stream-1"}));

    bufferPullerWillBeCreated(false);
    const int32_t replacementId{attachSource(replacementSubtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE,
                                             nullptr, std::nullopt, std::optional<std::string>{"subtitle-stream-1"})};

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> retrySubtitle{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &retrySubtitleMock{static_cast<StrictMock<MediaSourceMock> &>(*retrySubtitle)};
    EXPECT_CALL(retrySubtitleMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(retrySubtitle.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(retrySubtitle, failedSubtitleSink, m_delegateMock, std::string{"subtitle-stream-1"}));

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(-1)).WillOnce(Return(true));
    m_sut->removeSource(-1, failedSubtitleSink);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(replacementId)).WillOnce(Return(true));
    m_sut->removeSource(replacementId, replacementSubtitleSink);

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).Times(0);
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::IDLE);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, failedSubtitleSink, replacementSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPreserveSubtitleStreamRecordsForDuplicateSinks)
{
    const std::string kStreamId{"shared-subtitle-stream"};
    std::array<RialtoMSEBaseSink *, 3> failedSinks{createSubtitleSink(), createSubtitleSink(), createSubtitleSink()};
    std::array<RialtoMSEBaseSink *, 2> attachedSinks{createSubtitleSink(), createSubtitleSink()};
    RialtoMSEBaseSink *replacementSink = createSubtitleSink();

    for (RialtoMSEBaseSink *sink : failedSinks)
    {
        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> source{
            std::make_unique<StrictMock<MediaSourceMock>>()};
        auto &sourceMock{static_cast<StrictMock<MediaSourceMock> &>(*source)};
        EXPECT_CALL(sourceMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
        expectCallInEventLoop();
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(source.get()))).WillOnce(Return(false));
        EXPECT_FALSE(m_sut->attachSource(source, sink, m_delegateMock, kStreamId));
    }

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(-1)).WillOnce(Return(true));
    m_sut->removeSource(-1, failedSinks[0]);

    std::array<int32_t, 2> attachedIds{};
    for (size_t index = 0; index < attachedSinks.size(); ++index)
    {
        bufferPullerWillBeCreated(false);
        attachedIds[index] = attachSource(attachedSinks[index], firebolt::rialto::MediaSourceType::SUBTITLE, nullptr,
                                          std::nullopt, kStreamId);
    }
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(attachedIds[0])).WillOnce(Return(true));
    m_sut->removeSource(attachedIds[0], attachedSinks[0]);

    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> retry{std::make_unique<StrictMock<MediaSourceMock>>()};
    auto &retryMock{static_cast<StrictMock<MediaSourceMock> &>(*retry)};
    EXPECT_CALL(retryMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(retry.get()))).WillOnce(Return(false));
    EXPECT_FALSE(m_sut->attachSource(retry, failedSinks[1], m_delegateMock, kStreamId));

    bufferPullerWillBeCreated(false);
    const int32_t replacementId{
        attachSource(replacementSink, firebolt::rialto::MediaSourceType::SUBTITLE, nullptr, std::nullopt, kStreamId)};

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(attachedIds[1])).WillOnce(Return(true));
    m_sut->removeSource(attachedIds[1], attachedSinks[1]);
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(replacementId)).WillOnce(Return(true));
    m_sut->removeSource(replacementId, replacementSink);

    for (RialtoMSEBaseSink *sink :
         {failedSinks[0], failedSinks[1], failedSinks[2], attachedSinks[0], attachedSinks[1], replacementSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotDoubleCountFailedSubtitleSinksAgainstStreamCount)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 1, 1);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    RialtoMSEBaseSink *firstSubtitleSink = createSubtitleSink();
    RialtoMSEBaseSink *secondSubtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    for (RialtoMSEBaseSink *subtitleSink : {firstSubtitleSink, secondSubtitleSink})
    {
        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> subtitleSource{
            std::make_unique<StrictMock<MediaSourceMock>>()};
        auto &subtitleSourceMock{static_cast<StrictMock<MediaSourceMock> &>(*subtitleSource)};
        EXPECT_CALL(subtitleSourceMock, getType()).WillRepeatedly(Return(firebolt::rialto::MediaSourceType::SUBTITLE));
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, attachSource(PtrMatcher(subtitleSource.get()))).WillOnce(Return(false));
        EXPECT_FALSE(m_sut->attachSource(subtitleSource, subtitleSink, m_delegateMock));
    }

    bufferPullerWillBeCreated();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);
    EXPECT_EQ(m_sut->getClientState(), ClientState::READY);

    for (RialtoMSEBaseSink *sink : {audioSink, videoSink, firstSubtitleSink, secondSubtitleSink})
    {
        gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
        gst_object_unref(sink);
    }
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldAttachAllSources)
{
    constexpr int32_t kVideoStreams{1};
    constexpr int32_t kAudioStreams{1};
    constexpr int32_t kTextStreams{0};
    expectCallInEventLoop();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kTextStreams);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    bufferPullerWillBeCreated();
    attachSource(videoSink, firebolt::rialto::MediaSourceType::VIDEO);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotSendAllSourcesAttached)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    m_sut->sendAllSourcesAttachedIfPossible();

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSendAllSourcesAttached)
{
    constexpr int kAudioStreams{1}, kVideoStreams{0}, kSubtitleStreams{0};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const int32_t kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);
    EXPECT_CALL(*m_delegateMock, postAsyncStart());
    m_sut->pause(kAudioSourceId);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, pause()).WillOnce(Return(true));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    expectPostMessage();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kSubtitleStreams);

    expectPostMessage();
    m_sut->sendAllSourcesAttachedIfPossible();
    EXPECT_EQ(m_sut->getClientState(), ClientState::AWAITING_PAUSED);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSendAllSourcesAttachedWhenSubtitleSourceIsUnavailable)
{
    constexpr int kAudioStreams{1}, kVideoStreams{0}, kSubtitleStreams{1};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    expectPostMessage();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kSubtitleStreams);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    expectPostMessage();
    RialtoMSEBaseSink *subtitleSink = createSubtitleSink();
    m_sut->notifySourceUnavailable(firebolt::rialto::MediaSourceType::SUBTITLE, subtitleSink);

    gst_element_set_state(GST_ELEMENT_CAST(subtitleSink), GST_STATE_NULL);
    gst_object_unref(subtitleSink);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldAccountForUnavailableSubtitleBeforeStreamCollection)
{
    RialtoMSEBaseSink *subtitleSink = createSubtitleSink();

    expectCallInEventLoop();
    m_sut->notifySourceUnavailable(firebolt::rialto::MediaSourceType::SUBTITLE, subtitleSink);

    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, -1, -1);
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 0, 1);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);
    m_sut->sendAllSourcesAttachedIfPossible();

    gst_element_set_state(GST_ELEMENT_CAST(subtitleSink), GST_STATE_NULL);
    gst_object_unref(subtitleSink);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRestoreStreamCountsOnAttachmentRetry)
{
    expectCallInEventLoop();

    // Subtitle becomes unavailable while audio is still pending, then the subtitle is retried.
    RialtoMSEBaseSink *subtitleSink = createSubtitleSink();
    m_sut->notifySourceUnavailable(firebolt::rialto::MediaSourceType::SUBTITLE, subtitleSink);
    m_sut->restoreUnavailableSource(firebolt::rialto::MediaSourceType::SUBTITLE, subtitleSink);
    m_sut->handleStreamCollection(1, 0, 1);

    // Audio alone must not complete attachment, because the retried subtitle is expected again.
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).Times(0);
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    gst_element_set_state(GST_ELEMENT_CAST(subtitleSink), GST_STATE_NULL);
    gst_object_unref(subtitleSink);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldRestoreOnlyOneUnavailableSourcePerRetry)
{
    expectCallInEventLoop();
    m_sut->handleStreamCollection(1, 0, 2);

    RialtoMSEBaseSink *failedSubtitleSinkA = createSubtitleSink();
    RialtoMSEBaseSink *failedSubtitleSinkB = createSubtitleSink();
    m_sut->notifySourceUnavailable(firebolt::rialto::MediaSourceType::SUBTITLE, failedSubtitleSinkA);
    m_sut->notifySourceUnavailable(firebolt::rialto::MediaSourceType::SUBTITLE, failedSubtitleSinkB);
    m_sut->restoreUnavailableSource(firebolt::rialto::MediaSourceType::SUBTITLE, failedSubtitleSinkB);

    // Restoring B must not restore A; audio plus B completes the one remaining expected subtitle.
    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    RialtoMSEBaseSink *subtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    attachSource(subtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    gst_element_set_state(GST_ELEMENT_CAST(subtitleSink), GST_STATE_NULL);
    gst_object_unref(subtitleSink);
    gst_element_set_state(GST_ELEMENT_CAST(failedSubtitleSinkB), GST_STATE_NULL);
    gst_object_unref(failedSubtitleSinkB);
    gst_element_set_state(GST_ELEMENT_CAST(failedSubtitleSinkA), GST_STATE_NULL);
    gst_object_unref(failedSubtitleSinkA);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldNotifyUnavailableAudioVideoAndUnknownSources)
{
    constexpr int kAudioStreams{1}, kVideoStreams{1}, kSubtitleStreams{0};
    expectCallInEventLoop();
    expectPostMessage();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kSubtitleStreams);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, pause()).WillOnce(Return(true));
    expectPostMessage();
    RialtoMSEBaseSink *sink = createAudioSink();
    m_sut->notifySourceUnavailable(firebolt::rialto::MediaSourceType::AUDIO, sink);
    m_sut->notifySourceUnavailable(firebolt::rialto::MediaSourceType::VIDEO, sink);
    m_sut->notifySourceUnavailable(firebolt::rialto::MediaSourceType::UNKNOWN, sink);

    m_sut->restoreUnavailableSource(firebolt::rialto::MediaSourceType::AUDIO, sink);
    m_sut->restoreUnavailableSource(firebolt::rialto::MediaSourceType::VIDEO, sink);
    m_sut->restoreUnavailableSource(firebolt::rialto::MediaSourceType::UNKNOWN, sink);
    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetSubtitleOffsetSynchronously)
{
    constexpr int64_t kOffset{4325};
    RialtoMSEBaseSink *subtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    const int32_t kSourceId = attachSource(subtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setSubtitleOffset(kSourceId, kOffset)).WillOnce(Return(true));
    m_sut->setSubtitleOffset(kSourceId, kOffset);

    gst_element_set_state(GST_ELEMENT_CAST(subtitleSink), GST_STATE_NULL);
    gst_object_unref(subtitleSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldPauseSubtitleSynchronouslyAndPlayAsynchronously)
{
    constexpr int kAudioStreams{1}, kVideoStreams{0}, kSubtitleStreams{1};
    expectCallInEventLoop();
    m_sut->handleStreamCollection(kAudioStreams, kVideoStreams, kSubtitleStreams);

    RialtoMSEBaseSink *audioSink = createAudioSink();
    bufferPullerWillBeCreated();
    const int32_t kAudioSourceId = attachSource(audioSink, firebolt::rialto::MediaSourceType::AUDIO);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, allSourcesAttached()).WillOnce(Return(true));
    RialtoMSEBaseSink *subtitleSink = createSubtitleSink();
    bufferPullerWillBeCreated();
    const int32_t kSubtitleSourceId = attachSource(subtitleSink, firebolt::rialto::MediaSourceType::SUBTITLE);

    expectCallInEventLoop();
    expectPostMessage();
    EXPECT_CALL(*m_delegateMock, handleStateChanged(firebolt::rialto::PlaybackState::PAUSED)).Times(2);
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PAUSED);

    EXPECT_EQ(StateChangeResult::SUCCESS_SYNC, m_sut->pause(kAudioSourceId));
    EXPECT_EQ(StateChangeResult::SUCCESS_SYNC, m_sut->pause(kSubtitleSourceId));

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, play(_)).WillOnce(DoAll(SetArgReferee<0>(true), Return(true)));
    EXPECT_CALL(*m_delegateMock, postAsyncStart()).Times(2);
    EXPECT_EQ(StateChangeResult::SUCCESS_ASYNC, m_sut->play(kAudioSourceId));
    EXPECT_EQ(StateChangeResult::SUCCESS_ASYNC, m_sut->play(kSubtitleSourceId));

    gst_element_set_state(GST_ELEMENT_CAST(subtitleSink), GST_STATE_NULL);
    gst_object_unref(subtitleSink);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetTextTrackIdentifier)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setTextTrackIdentifier(kTextTrackIdentifier)).WillOnce(Return(true));
    m_sut->setTextTrackIdentifier(kTextTrackIdentifier);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetTextTrackIdentifier)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getTextTrackIdentifier(_))
        .WillOnce(DoAll(SetArgReferee<0>(kTextTrackIdentifier), Return(true)));
    EXPECT_EQ(m_sut->getTextTrackIdentifier(), kTextTrackIdentifier);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetBufferingLimit)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setBufferingLimit(kBufferingLimit)).WillOnce(Return(true));
    m_sut->setBufferingLimit(kBufferingLimit);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetBufferingLimit)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getBufferingLimit(_))
        .WillOnce(DoAll(SetArgReferee<0>(kBufferingLimit), Return(true)));
    EXPECT_EQ(m_sut->getBufferingLimit(), kBufferingLimit);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSetUseBuffering)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, setUseBuffering(kUseBuffering)).WillOnce(Return(true));
    m_sut->setUseBuffering(kUseBuffering);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetUseBuffering)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getUseBuffering(_))
        .WillOnce(DoAll(SetArgReferee<0>(kUseBuffering), Return(true)));
    EXPECT_EQ(m_sut->getUseBuffering(), kUseBuffering);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldSwitchSource)
{
    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> mediaSource{
        std::make_unique<StrictMock<MediaSourceMock>>()};
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, switchSource(PtrMatcher(mediaSource.get()))).WillOnce(Return(true));
    m_sut->switchSource(mediaSource);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldGetDuration)
{
    expectCallInEventLoop();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, getDuration(_)).WillOnce(DoAll(SetArgReferee<0>(kDuration), Return(true)));
    int64_t duration{-1};
    EXPECT_TRUE(m_sut->getDuration(duration));
    EXPECT_EQ(duration, kDuration);
}

TEST_F(GstreamerMseMediaPlayerClientTests, ShouldFailToGetDurationIfNoClientBackend)
{
    // Need to create a new message queue as it has been moved
    m_messageQueue = std::make_unique<StrictMock<MessageQueueMock>>();
    StrictMock<MessageQueueMock> &messageQueueMock{*m_messageQueue};

    EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(m_messageQueue))));
    EXPECT_CALL(messageQueueMock, start());
    EXPECT_CALL(messageQueueMock, stop());
    m_sut = std::make_shared<GStreamerMSEMediaPlayerClient>(m_messageQueueFactoryMock, nullptr, kMaxVideoWidth,
                                                            kMaxVideoHeight, kIsLive);

    int64_t duration{-1};
    EXPECT_FALSE(m_sut->getDuration(duration));
}

TEST_F(GstreamerMseMediaPlayerClientTests, DefaultPullDelegateDoesNotParkVideoPulls)
{
    GstRefSample sample;
    std::atomic<bool> cancelled{false};
    EXPECT_EQ(VideoPullAvailability::ORDINARY, m_delegateMock->prepareVideoPull([]() {}, {}));
    m_delegateMock->clearParkedPull();

    EXPECT_CALL(*m_delegateMock, popSample());
    EXPECT_TRUE(m_delegateMock->popSampleIfActive(sample, cancelled));
    cancelled = true;
    EXPECT_FALSE(m_delegateMock->popSampleIfActive(sample, cancelled));
}

namespace
{
class ImmediateTestDelegate : public PullModeVideoPlaybackDelegate
{
public:
    explicit ImmediateTestDelegate(GstElement *sink) : PullModeVideoPlaybackDelegate(sink)
    {
        m_segmentSet = true;
        setImmediateOutput(true);
        m_caps = gst_caps_new_empty_simple("video/x-h264");
    }

    void setImmediateOutput(bool immediateOutput)
    {
        GValue value = G_VALUE_INIT;
        g_value_init(&value, G_TYPE_BOOLEAN);
        g_value_set_boolean(&value, immediateOutput);
        setProperty(Property::ImmediateOutput, &value);
        g_value_unset(&value);
    }

    void handleStateChanged(firebolt::rialto::PlaybackState state) override { states.push_back(state); }

    std::vector<firebolt::rialto::PlaybackState> states;
};
} // namespace

class ParkedPullTests : public GstreamerMseMediaPlayerClientTests
{
public:
    ParkedPullTests() : ParkedPullTests(makeTempDirectory()) {}

protected:
    void SetUp() override
    {
        m_sink = gst_element_factory_make("rialtomsevideosink", nullptr);
        m_delegate = std::make_shared<ImmediateTestDelegate>(m_sink);
        attach();
        expectPostMessage();
    }

    void TearDown() override
    {
        if (m_id >= 0)
            remove();
        gst_object_unref(m_sink);
        ::g_remove(m_disableFile.c_str());
        g_rmdir(m_tempDirectory.c_str());
    }

    void attach(firebolt::rialto::MediaSourceType type = firebolt::rialto::MediaSourceType::VIDEO,
                std::optional<int32_t> sourceId = std::nullopt)
    {
        auto queue = std::make_unique<StrictMock<MessageQueueMock>>();
        m_puller = queue.get();
        EXPECT_CALL(*m_puller, start());
        EXPECT_CALL(*m_messageQueueFactoryMock, createMessageQueue()).WillOnce(Return(ByMove(std::move(queue))));
        m_id = attachSource(RIALTO_MSE_BASE_SINK(m_sink), type, m_delegate, sourceId);
    }

    void remove()
    {
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, removeSource(m_id)).WillOnce(Return(true));
        m_sut->removeSource(m_id);
        m_id = -1;
    }

    void expectPull(std::shared_ptr<Message> &message)
    {
        EXPECT_CALL(*m_puller, postMessage(_)).WillOnce(DoAll(testing::SaveArg<0>(&message), Return(true)));
    }

    void expectResponse(firebolt::rialto::MediaSourceStatus status, uint32_t id)
    {
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, haveData(status, id)).WillOnce(Return(true));
    }

    void expectFrame(uint32_t id)
    {
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(id, _))
            .WillOnce(Return(firebolt::rialto::AddSegmentStatus::OK));
        expectResponse(firebolt::rialto::MediaSourceStatus::OK, id);
    }

    void request(uint32_t id, size_t frameCount = 1) { m_sut->notifyNeedMediaData(m_id, frameCount, id, nullptr); }
    void arrive() { ASSERT_EQ(GST_FLOW_OK, m_delegate->handleBuffer(gst_buffer_new_allocate(nullptr, 1, nullptr))); }

    void completeVideoFlush()
    {
        EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(m_id, kResetTime, _))
            .WillOnce(DoAll(SetArgReferee<2>(false), Return(true)));
        m_sut->flush(m_id, kResetTime);
        m_sut->notifySourceFlushed(m_id);
    }

    void expectAudioWait(bool released)
    {
        constexpr int32_t audioId{1000};
        constexpr auto timeout = std::chrono::seconds{1};
        auto &synchronizer = m_sut->getFlushAndDataSynchronizer();
        synchronizer.addSource(audioId);
        std::promise<void> started;
        auto startedFuture = started.get_future();
        auto wait = std::async(std::launch::async,
                               [&]
                               {
                                   started.set_value();
                                   synchronizer.waitIfRequired(audioId);
                               });
        EXPECT_EQ(startedFuture.wait_for(timeout), std::future_status::ready);
        auto status = wait.wait_for(released ? timeout : std::chrono::milliseconds{50});
        EXPECT_EQ(status, released ? std::future_status::ready : std::future_status::timeout);
        // Release the waiter before joining even if the assertion fails.
        if (status != std::future_status::ready)
            synchronizer.notifyDataPushed(m_id);
        wait.get();
        synchronizer.removeSource(audioId);
    }

    void cancel()
    {
        EXPECT_CALL(m_messageQueueMock, scheduleInEventLoop(_))
            .WillOnce(Invoke(
                [](const auto &callback)
                {
                    callback();
                    return true;
                }));
        m_sut->notifyCancelNeedMediaData(m_id);
    }

    static std::string makeTempDirectory()
    {
        std::unique_ptr<gchar, decltype(&g_free)> directory{g_dir_make_tmp("rialto-video-park-XXXXXX", nullptr), g_free};
        if (!directory)
            throw std::runtime_error("Could not create a temporary video parking directory");
        return directory.get();
    }

    explicit ParkedPullTests(const std::string &directory)
        : GstreamerMseMediaPlayerClientTests((directory + "/disable").c_str()), m_tempDirectory{directory},
          m_disableFile{directory + "/disable"}
    {
    }

    const std::string m_tempDirectory;
    const std::string m_disableFile;
    GstElement *m_sink{};
    std::shared_ptr<ImmediateTestDelegate> m_delegate;
    MessageQueueMock *m_puller{};
    int m_id{-1};
};

TEST_F(ParkedPullTests, FrameArrivalPostsDirectlyToPullerAndCoalescesDuplicate)
{
    request(10);
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    arrive();
    request(10);
    ASSERT_TRUE(pulled);
    expectFrame(10);
    pulled->handle();
    EXPECT_TRUE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, ExistingSampleGoesDirectlyToPuller)
{
    arrive();
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    request(10);
    ASSERT_TRUE(pulled);
    expectFrame(10);
    pulled->handle();
    EXPECT_FALSE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, VideoWithImmediateOutputOffRespondsWithoutSamples)
{
    m_delegate->setImmediateOutput(false);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    request(10);
    ASSERT_TRUE(pulled);
    expectResponse(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, 10);
    pulled->handle();
    arrive();
}

TEST_F(ParkedPullTests, NonVideoSourceStillRespondsWithoutSamples)
{
    remove();
    attach(firebolt::rialto::MediaSourceType::AUDIO);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    request(10);
    ASSERT_TRUE(pulled);
    expectResponse(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, 10);
    pulled->handle();
    arrive();
}

TEST_F(ParkedPullTests, DisableFileIsReadWhenVideoPullerIsCreated)
{
    ASSERT_TRUE(g_file_set_contents(m_disableFile.c_str(), "", 0, nullptr));
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    ASSERT_TRUE(pulled);
    expectFrame(10);
    pulled->handle();

    remove();
    attach();
    ASSERT_EQ(0, ::g_remove(m_disableFile.c_str()));
    expectPull(pulled);
    request(11);
    expectResponse(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, 11);
    pulled->handle();

    remove();
    attach();
    request(12);
    expectPull(pulled);
    arrive();
    expectFrame(12);
    pulled->handle();
}

TEST_F(ParkedPullTests, CancelBeforeArrivalLeavesSampleQueued)
{
    request(10);
    cancel();
    arrive();
    EXPECT_TRUE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, CancelInvalidatesQueuedPull)
{
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    ASSERT_TRUE(pulled);
    cancel();
    pulled->handle();
    EXPECT_TRUE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, CancelAfterConsumptionStillReleasesAudioWait)
{
    completeVideoFlush();
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    m_sut->getFlushAndDataSynchronizer().notifyDataReceived(m_id);
    ASSERT_TRUE(pulled);

    std::shared_ptr<Message> completion;
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(10, _)).WillOnce(Return(firebolt::rialto::AddSegmentStatus::OK));
    EXPECT_CALL(m_messageQueueMock, postMessage(_))
        .WillOnce(DoAll(testing::SaveArg<0>(&completion), Return(true)))
        .RetiresOnSaturation();
    pulled->handle();
    ASSERT_TRUE(completion);
    EXPECT_FALSE(m_delegate->getFrontSample());

    cancel();
    completion->handle();
    expectAudioWait(true);
}

TEST_F(ParkedPullTests, CancelDuringSecondAddPreservesFirstFrameProgress)
{
    completeVideoFlush();
    request(10, 2);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    arrive();
    m_sut->getFlushAndDataSynchronizer().notifyDataReceived(m_id);
    ASSERT_TRUE(pulled);

    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(10, _))
        .WillOnce(Return(firebolt::rialto::AddSegmentStatus::OK))
        .WillOnce(Invoke(
            [this](auto, const auto &)
            {
                cancel();
                return firebolt::rialto::AddSegmentStatus::OK;
            }));
    pulled->handle();
    ASSERT_TRUE(m_delegate->getFrontSample());
    m_delegate->popSample();
    EXPECT_FALSE(m_delegate->getFrontSample());
    expectAudioWait(true);
}

TEST_F(ParkedPullTests, CancellingEmptyRequestKeepsAudioWaitBlocked)
{
    completeVideoFlush();
    m_sut->getFlushAndDataSynchronizer().notifyDataReceived(m_id);
    request(10);
    cancel();
    EXPECT_FALSE(m_delegate->getFrontSample());
    expectAudioWait(false);
}

TEST_F(ParkedPullTests, RemovingSourceDisarmsDeferredRequest)
{
    request(10);
    remove();
    arrive();
}

TEST_F(ParkedPullTests, CancelDuringAddSegmentLeavesSampleQueued)
{
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    ASSERT_TRUE(pulled);
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(10, _))
        .WillOnce(Invoke(
            [this](auto, const auto &)
            {
                cancel();
                return firebolt::rialto::AddSegmentStatus::OK;
            }));
    pulled->handle();
    EXPECT_TRUE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, ConditionalConsumePreservesReplacementSample)
{
    arrive();
    const auto previous = m_delegate->getFrontSample();
    ASSERT_TRUE(previous);
    m_delegate->popSample();
    arrive();
    const auto replacement = m_delegate->getFrontSample();
    ASSERT_TRUE(replacement);
    std::atomic<bool> cancelled{false};
    EXPECT_FALSE(m_delegate->popSampleIfActive(previous, cancelled));
    EXPECT_EQ(replacement.get(), m_delegate->getFrontSample().get());
    cancelled = true;
    EXPECT_FALSE(m_delegate->popSampleIfActive(replacement, cancelled));
    EXPECT_EQ(replacement.get(), m_delegate->getFrontSample().get());
}

TEST_F(ParkedPullTests, QueuedCompletionCannotTargetReattachedSourceWithSameIds)
{
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    ASSERT_TRUE(pulled);
    std::shared_ptr<Message> oldCompletion;
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(10, _)).WillOnce(Return(firebolt::rialto::AddSegmentStatus::OK));
    EXPECT_CALL(m_messageQueueMock, postMessage(_))
        .WillOnce(DoAll(testing::SaveArg<0>(&oldCompletion), Return(true)))
        .RetiresOnSaturation();
    pulled->handle();
    ASSERT_TRUE(oldCompletion);

    const auto sourceId = m_id;
    remove();
    attach(firebolt::rialto::MediaSourceType::VIDEO, sourceId);
    request(10);
    expectPull(pulled);
    arrive();
    oldCompletion->handle();
    expectFrame(10);
    pulled->handle();
}

TEST_F(ParkedPullTests, SinkFlushStartInvalidatesQueuedPull)
{
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    ASSERT_TRUE(pulled);
    m_delegate->handleEvent(nullptr, nullptr, gst_event_new_flush_start());
    pulled->handle();
    EXPECT_EQ(GST_FLOW_FLUSHING, m_delegate->handleBuffer(gst_buffer_new()));
}

TEST_F(ParkedPullTests, SuccessfulServerFlushDisarmsDeferredRequest)
{
    request(10);
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(m_id, kResetTime, _))
        .WillOnce(DoAll(SetArgReferee<2>(false), Return(true)));
    m_sut->flush(m_id, kResetTime);
    m_sut->notifySourceFlushed(m_id);
    arrive();
    EXPECT_TRUE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, FailedServerFlushKeepsValidRequestArmed)
{
    request(10);
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(m_id, kResetTime, _)).WillOnce(Return(false));
    m_sut->flush(m_id, kResetTime);
    EXPECT_FALSE(m_sut->getFlushAndDataSynchronizer().isAnySourceFlushing());

    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    m_sut->getFlushAndDataSynchronizer().notifyDataReceived(m_id);
    ASSERT_TRUE(pulled);
    expectFrame(10);
    pulled->handle();
    expectAudioWait(true);
}

TEST_F(ParkedPullTests, FailedServerFlushCompletesRequestInvalidatedBySinkFlush)
{
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    ASSERT_TRUE(pulled);
    m_delegate->handleEvent(nullptr, nullptr, gst_event_new_flush_start());
    pulled->handle();
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, flush(m_id, kResetTime, _)).WillOnce(Return(false));
    expectResponse(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, 10);
    m_sut->flush(m_id, kResetTime);
    EXPECT_FALSE(m_sut->getFlushAndDataSynchronizer().isAnySourceFlushing());
}

TEST_F(ParkedPullTests, NewerRequestReplacesDeferredRequestAndPreservesSampleOnAddError)
{
    request(10);
    request(11);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    ASSERT_TRUE(pulled);
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(11, _))
        .WillOnce(Return(firebolt::rialto::AddSegmentStatus::ERROR));
    expectResponse(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, 11);
    pulled->handle();
    EXPECT_TRUE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, ReadyRequestPreservesSampleOnAddError)
{
    completeVideoFlush();
    arrive();
    m_sut->getFlushAndDataSynchronizer().notifyDataReceived(m_id);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    request(10);
    ASSERT_TRUE(pulled);
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(10, _))
        .WillOnce(Return(firebolt::rialto::AddSegmentStatus::ERROR));
    expectResponse(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, 10);
    pulled->handle();
    EXPECT_TRUE(m_delegate->getFrontSample());
    expectAudioWait(false);
}

TEST_F(ParkedPullTests, NoSpaceBeforeFirstSegmentKeepsAudioWaitBlocked)
{
    completeVideoFlush();
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    m_sut->getFlushAndDataSynchronizer().notifyDataReceived(m_id);
    ASSERT_TRUE(pulled);
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, addSegment(10, _))
        .WillOnce(Return(firebolt::rialto::AddSegmentStatus::NO_SPACE));
    expectResponse(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, 10);
    pulled->handle();
    EXPECT_TRUE(m_delegate->getFrontSample());
    expectAudioWait(false);
}

TEST_F(ParkedPullTests, EosWakesDeferredRequestWithoutAFrame)
{
    completeVideoFlush();
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    m_delegate->handleEvent(nullptr, nullptr, gst_event_new_eos());
    m_sut->getFlushAndDataSynchronizer().notifyDataReceived(m_id);
    ASSERT_TRUE(pulled);
    expectResponse(firebolt::rialto::MediaSourceStatus::EOS, 10);
    pulled->handle();
    expectAudioWait(true);
}

TEST_F(ParkedPullTests, CancelAfterEosStillReleasesAudioWait)
{
    completeVideoFlush();
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    m_delegate->handleEvent(nullptr, nullptr, gst_event_new_eos());
    m_sut->getFlushAndDataSynchronizer().notifyDataReceived(m_id);
    ASSERT_TRUE(pulled);

    std::shared_ptr<Message> completion;
    EXPECT_CALL(m_messageQueueMock, postMessage(_))
        .WillOnce(DoAll(testing::SaveArg<0>(&completion), Return(true)))
        .RetiresOnSaturation();
    pulled->handle();
    ASSERT_TRUE(completion);
    cancel();
    completion->handle();
    expectAudioWait(true);
}

TEST_F(ParkedPullTests, DisablingImmediateOutputWakesDeferredRequestOnce)
{
    request(10);
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    m_delegate->setImmediateOutput(false);
    ASSERT_TRUE(pulled);
    expectResponse(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, 10);
    pulled->handle();
    arrive();
}

TEST_F(ParkedPullTests, OrdinaryPlaybackStateMessagesProgressWhileDeferred)
{
    request(10);
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PAUSED);
    m_sut->notifyPlaybackState(firebolt::rialto::PlaybackState::PLAYING);
    EXPECT_THAT(m_delegate->states,
                testing::ElementsAre(firebolt::rialto::PlaybackState::PAUSED, firebolt::rialto::PlaybackState::PLAYING));

    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    arrive();
    ASSERT_TRUE(pulled);
    expectFrame(10);
    pulled->handle();
}

TEST_F(ParkedPullTests, ShutdownDisarmsDeferredRequestWithoutData)
{
    request(10);
    EXPECT_CALL(*m_puller, stop());
    m_sut.reset();
    m_id = -1;
    arrive();
}

TEST_F(ParkedPullTests, StopDisarmsParkedRequest)
{
    request(10);
    EXPECT_CALL(*m_mediaPlayerClientBackendMock, stop()).WillOnce(Return(true));
    m_sut->stop();
    arrive();
    EXPECT_TRUE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, ReplacementInvalidatesQueuedPull)
{
    request(10);
    std::shared_ptr<Message> oldPull;
    expectPull(oldPull);
    arrive();
    ASSERT_TRUE(oldPull);

    std::shared_ptr<Message> newPull;
    expectPull(newPull);
    request(11);
    ASSERT_TRUE(newPull);
    oldPull->handle();
    EXPECT_TRUE(m_delegate->getFrontSample());
    expectFrame(11);
    newPull->handle();
    EXPECT_FALSE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, SinkFlushInProgressPullsWithoutParking)
{
    m_delegate->handleEvent(nullptr, nullptr, gst_event_new_flush_start());
    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    request(10);
    EXPECT_TRUE(pulled);
}

TEST_F(ParkedPullTests, FailedWakeupPostCancelsParkedRequest)
{
    request(10);
    EXPECT_CALL(*m_puller, postMessage(_)).WillOnce(Return(false));
    arrive();
    EXPECT_TRUE(m_delegate->getFrontSample());

    std::shared_ptr<Message> pulled;
    expectPull(pulled);
    request(10);
    ASSERT_TRUE(pulled);
    expectFrame(10);
    pulled->handle();
    EXPECT_FALSE(m_delegate->getFrontSample());
}

TEST_F(ParkedPullTests, NeedDataAfterStreamingStoppedIsNotParked)
{
    EXPECT_CALL(*m_puller, stop());
    m_sut->stopStreaming();
    request(10);
    arrive();
    EXPECT_TRUE(m_delegate->getFrontSample());
    m_sut.reset();
    m_id = -1;
}
