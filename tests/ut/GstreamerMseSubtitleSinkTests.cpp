/*
 * Copyright (C) 2024 Sky UK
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

#include "Matchers.h"
#include "PullModeSubtitlePlaybackDelegate.h"
#include "RialtoGStreamerMSEBaseSinkPrivate.h"
#include "RialtoGStreamerMSESubtitleSink.h"
#include "RialtoGstTest.h"

#include <chrono>
#include <future>
#include <thread>
#include <vector>

using testing::_;
using testing::DoAll;
using testing::Invoke;
using testing::Return;
using testing::SetArgReferee;
using testing::Truly;

namespace
{
const std::string kTextTrackIdentifier{"TEXT"};
constexpr bool kMute{true};
constexpr uint32_t kWindowId{12};
constexpr bool kIsAsync{true};
} // namespace

class GstreamerMseSubtitleSinkTests : public RialtoGstTest
{
public:
    GstreamerMseSubtitleSinkTests() = default;
    ~GstreamerMseSubtitleSinkTests() override = default;

    GstCaps *createDefaultCaps() const { return gst_caps_new_empty_simple("application/ttml+xml"); }

    firebolt::rialto::IMediaPipeline::MediaSourceSubtitle createDefaultMediaSource() const
    {
        return firebolt::rialto::IMediaPipeline::MediaSourceSubtitle{"text/ttml", ""};
    }
};

TEST_F(GstreamerMseSubtitleSinkTests, ShouldFailToReachPausedStateWhenMediaPipelineCantBeCreated)
{
    constexpr firebolt::rialto::VideoRequirements kDefaultRequirements{3840, 2160};

    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    EXPECT_CALL(*m_mediaPipelineFactoryMock, createMediaPipeline(_, kDefaultRequirements)).WillOnce(Return(nullptr));
    EXPECT_EQ(GST_STATE_CHANGE_FAILURE, gst_element_set_state(pipeline, GST_STATE_PAUSED));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldNotHandleUnknownEvent)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_READY));

    gst_pad_set_active(sink->priv->m_sinkPad, TRUE);
    gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_gap(1, 1));

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldNotAttachSourceWhenPipelineIsBelowPausedState)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_READY));

    gst_pad_set_active(sink->priv->m_sinkPad, TRUE);
    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldAttachSourceWithTtml)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldAttachSourceWithVtt)
{
    const auto kExpectedSource{firebolt::rialto::IMediaPipeline::MediaSourceSubtitle{"text/vtt", ""}};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();

    GstCaps *caps{gst_caps_new_empty_simple("application/x-subtitle-vtt")};
    setCaps(sink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldAttachSourceWithCC)
{
    const auto kExpectedSource{firebolt::rialto::IMediaPipeline::MediaSourceSubtitle{"text/cc", ""}};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();

    GstCaps *caps{gst_caps_new_empty_simple("closedcaption/x-cea-708")};
    setCaps(sink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldNotAttachSourceTwice)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);
    setCaps(sink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldAttachSourceWithQueuedProperties)
{
    constexpr guint64 kOffset{4325};
    constexpr guint64 kLatestOffset{6789};
    constexpr int32_t kSourceId{1};
    const auto kExpectedSource{firebolt::rialto::IMediaPipeline::MediaSourceSubtitle{"text/ttml", kTextTrackIdentifier}};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    g_object_set(sink, "text-track-identifier", kTextTrackIdentifier.c_str(), nullptr);

    setPausedState(pipeline, sink);
    allSourcesWillBeAttached();

    std::promise<void> attachStartedPromise;
    std::future<void> attachStarted{attachStartedPromise.get_future()};
    std::promise<void> resumeAttachPromise;
    std::shared_future<void> resumeAttach{resumeAttachPromise.get_future()};
    std::promise<void> muteCallStartedPromise;
    std::future<void> muteCallStarted{muteCallStartedPromise.get_future()};
    std::promise<void> resumeMuteCallPromise;
    std::shared_future<void> resumeMuteCall{resumeMuteCallPromise.get_future()};
    std::promise<void> newerMuteSetterReturnedPromise;
    std::future<void> newerMuteSetterReturned{newerMuteSetterReturnedPromise.get_future()};
    std::promise<bool> newerOffsetEventResultPromise;
    std::future<bool> newerOffsetEventResult{newerOffsetEventResultPromise.get_future()};
    std::vector<int64_t> appliedOffsets;

    EXPECT_CALL(m_mediaPipelineMock,
                attachSource(Truly(
                    [&](const std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> &source)
                    {
                        const auto *matchedSource =
                            dynamic_cast<const firebolt::rialto::IMediaPipeline::MediaSourceSubtitle *>(source.get());
                        return matchedSource && matchedSource->getMimeType() == kExpectedSource.getMimeType() &&
                               matchedSource->getTextTrackIdentifier() == kExpectedSource.getTextTrackIdentifier();
                    })))
        .WillOnce(Invoke(
            [&](auto &source)
            {
                source->setId(kSourceId);
                attachStartedPromise.set_value();
                resumeAttach.wait();
                return true;
            }));
    testing::Sequence muteSequence;
    EXPECT_CALL(m_mediaPipelineMock, setMute(kSourceId, kMute))
        .InSequence(muteSequence)
        .WillOnce(Invoke(
            [&](int32_t, bool)
            {
                muteCallStartedPromise.set_value();
                resumeMuteCall.wait();
                return true;
            }));
    EXPECT_CALL(m_mediaPipelineMock, setMute(kSourceId, false)).InSequence(muteSequence).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, setTextTrackIdentifier(kTextTrackIdentifier)).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, setSubtitleOffset(kSourceId, _))
        .Times(2)
        .WillRepeatedly(Invoke(
            [&](int32_t, int64_t offset)
            {
                appliedOffsets.push_back(offset);
                return true;
            }));

    GstCaps *caps{createDefaultCaps()};
    std::thread attachThread{[&]() { setCaps(sink, caps); }};

    const bool didStartAttach{attachStarted.wait_for(std::chrono::seconds{5}) == std::future_status::ready};
    bool offsetEventResult{false};

    if (didStartAttach)
    {
        g_object_set(sink, "mute", kMute, nullptr);
        GstStructure *structure{gst_structure_new("set-pts-offset", "pts-offset", G_TYPE_UINT64, kOffset, nullptr)};
        offsetEventResult =
            gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_OOB, structure));
    }

    resumeAttachPromise.set_value();
    const bool didStartMuteCall{muteCallStarted.wait_for(std::chrono::seconds{5}) == std::future_status::ready};

    std::thread newerMuteSetterThread;
    std::thread newerOffsetEventThread;
    if (didStartMuteCall)
    {
        newerMuteSetterThread = std::thread(
            [&]()
            {
                g_object_set(sink, "mute", FALSE, nullptr);
                newerMuteSetterReturnedPromise.set_value();
            });
        newerOffsetEventThread = std::thread(
            [&]()
            {
                GstStructure *structure{
                    gst_structure_new("set-pts-offset", "pts-offset", G_TYPE_UINT64, kLatestOffset, nullptr)};
                newerOffsetEventResultPromise.set_value(
                    gst_pad_send_event(sink->priv->m_sinkPad,
                                       gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_OOB, structure)));
            });
    }
    const bool newerMuteQueuedWhileMuteCallBlocked{
        didStartMuteCall && newerMuteSetterReturned.wait_for(std::chrono::seconds{5}) == std::future_status::ready};
    const bool newerOffsetQueuedWhileMuteCallBlocked{
        didStartMuteCall && newerOffsetEventResult.wait_for(std::chrono::seconds{5}) == std::future_status::ready};

    resumeMuteCallPromise.set_value();
    attachThread.join();
    if (newerMuteSetterThread.joinable())
    {
        newerMuteSetterThread.join();
    }
    if (newerOffsetEventThread.joinable())
    {
        newerOffsetEventThread.join();
    }
    EXPECT_TRUE(didStartAttach);
    EXPECT_TRUE(offsetEventResult);
    EXPECT_TRUE(didStartMuteCall);
    EXPECT_TRUE(newerMuteQueuedWhileMuteCallBlocked);
    EXPECT_TRUE(newerOffsetQueuedWhileMuteCallBlocked);
    if (didStartMuteCall)
    {
        EXPECT_TRUE(newerOffsetEventResult.get());
    }
    EXPECT_THAT(appliedOffsets, testing::ElementsAre(static_cast<int64_t>(kOffset), static_cast<int64_t>(kLatestOffset)));

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldReattachAfterTeardownDuringQueuedPropertyDrain)
{
    constexpr guint64 kQueuedOffset{4325};
    constexpr guint64 kLatestOffset{6789};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    g_object_set(sink, "mute", kMute, nullptr);

    load(pipeline);
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));
    const int32_t kFirstSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();
    EXPECT_CALL(m_mediaPipelineMock, removeSource(kFirstSourceId)).WillRepeatedly(Return(true));
    testing::Sequence propertySequence;
    EXPECT_CALL(m_mediaPipelineMock, setMute(kFirstSourceId, kMute))
        .InSequence(propertySequence)
        .WillOnce(Invoke(
            [&](int32_t, bool)
            {
                GstStructure *latestOffsetStructure{
                    gst_structure_new("set-pts-offset", "pts-offset", G_TYPE_UINT64, kLatestOffset, nullptr)};
                EXPECT_TRUE(gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_OOB,
                                                                                           latestOffsetStructure)));
                return true;
            }));
    EXPECT_CALL(m_mediaPipelineMock, setSubtitleOffset(kFirstSourceId, kQueuedOffset))
        .InSequence(propertySequence)
        .WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, setSubtitleOffset(kFirstSourceId, kLatestOffset))
        .InSequence(propertySequence)
        .WillOnce(Invoke(
            [&](int32_t, int64_t)
            {
                EXPECT_EQ(GST_STATE_CHANGE_SUCCESS,
                          sink->priv->m_delegate->changeState(GST_STATE_CHANGE_PAUSED_TO_READY));
                EXPECT_EQ(GST_STATE_CHANGE_ASYNC, sink->priv->m_delegate->changeState(GST_STATE_CHANGE_READY_TO_PAUSED));
                return true;
            }));

    GstStructure *structure{gst_structure_new("set-pts-offset", "pts-offset", G_TYPE_UINT64, kQueuedOffset, nullptr)};
    EXPECT_TRUE(
        gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_OOB, structure)));

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    EXPECT_CALL(m_mediaPipelineMock, pause()).WillRepeatedly(Return(true));
    const int32_t kSecondSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    EXPECT_CALL(m_mediaPipelineMock, setMute(kSecondSourceId, kMute)).InSequence(propertySequence).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, setSubtitleOffset(kSecondSourceId, kLatestOffset))
        .InSequence(propertySequence)
        .WillOnce(Return(true));
    setCaps(sink, caps);

    setNullState(pipeline, kSecondSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldRemoveSourceWhenTeardownRacesWithAttachment)
{
    constexpr int32_t kFirstSourceId{1};
    constexpr int32_t kSecondSourceId{2};
    const auto kExpectedSource{firebolt::rialto::IMediaPipeline::MediaSourceSubtitle{"text/ttml", ""}};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    load(pipeline);
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));
    g_object_set(sink, "mute", kMute, nullptr);

    testing::Sequence attachmentSequence;
    EXPECT_CALL(m_mediaPipelineMock,
                attachSource(Truly(
                    [&](const std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> &source)
                    {
                        const auto *subtitleSource =
                            dynamic_cast<const firebolt::rialto::IMediaPipeline::MediaSourceSubtitle *>(source.get());
                        return subtitleSource && subtitleSource->getMimeType() == kExpectedSource.getMimeType() &&
                               subtitleSource->getTextTrackIdentifier() == kExpectedSource.getTextTrackIdentifier();
                    })))
        .InSequence(attachmentSequence)
        .WillOnce(Invoke(
            [&](auto &source)
            {
                source->setId(kFirstSourceId);
                EXPECT_EQ(GST_STATE_CHANGE_SUCCESS,
                          sink->priv->m_delegate->changeState(GST_STATE_CHANGE_PAUSED_TO_READY));
                EXPECT_EQ(GST_STATE_CHANGE_ASYNC, sink->priv->m_delegate->changeState(GST_STATE_CHANGE_READY_TO_PAUSED));
                return true;
            }));
    EXPECT_CALL(m_mediaPipelineMock, attachSource(_))
        .InSequence(attachmentSequence)
        .WillOnce(Invoke(
            [&](auto &source)
            {
                source->setId(kSecondSourceId);
                return true;
            }));
    EXPECT_CALL(m_mediaPipelineMock, allSourcesAttached()).InSequence(attachmentSequence).WillOnce(Return(true));

    testing::Sequence removalSequence;
    EXPECT_CALL(m_mediaPipelineMock, removeSource(-1)).InSequence(removalSequence).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, removeSource(kFirstSourceId)).InSequence(removalSequence).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, setMute(kSecondSourceId, kMute)).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, pause()).WillRepeatedly(Return(true));

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);
    setCaps(sink, caps);

    setNullState(pipeline, kSecondSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldSetAndGetMuteProperty)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    EXPECT_CALL(m_mediaPipelineMock, setMute(kSourceId, kMute)).WillOnce(Return(true));
    g_object_set(sink, "mute", kMute, nullptr);

    EXPECT_CALL(m_mediaPipelineMock, getMute(kSourceId, _)).WillOnce(DoAll(SetArgReferee<1>(kMute), Return(true)));
    gboolean mute{FALSE};
    g_object_get(sink, "mute", &mute, nullptr);
    EXPECT_EQ(kMute, mute);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldAllowMuteUpdateDuringAttachmentCompletion)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    EXPECT_CALL(m_mediaPipelineMock, allSourcesAttached())
        .WillOnce(Invoke(
            [&]()
            {
                g_object_set(sink, "mute", kMute, nullptr);
                return true;
            }));
    EXPECT_CALL(m_mediaPipelineMock, setMute(kSourceId, kMute)).WillOnce(Return(true));

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldApplyLatestMuteAfterReentrantUpdate)
{
    constexpr bool kLatestMute{false};
    bool backendMute{false};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    EXPECT_CALL(m_mediaPipelineMock, setMute(kSourceId, kMute))
        .WillOnce(Invoke(
            [&]()
            {
                GValue nestedUpdate = G_VALUE_INIT;
                g_value_init(&nestedUpdate, G_TYPE_BOOLEAN);
                g_value_set_boolean(&nestedUpdate, kLatestMute);
                sink->priv->m_delegate->setProperty(IPlaybackDelegate::Property::Mute, &nestedUpdate);
                g_value_unset(&nestedUpdate);
                backendMute = kMute;
                return true;
            }));
    EXPECT_CALL(m_mediaPipelineMock, setMute(kSourceId, kLatestMute))
        .Times(2)
        .WillRepeatedly(Invoke(
            [&](int32_t, bool mute)
            {
                backendMute = mute;
                return true;
            }));

    g_object_set(sink, "mute", kMute, nullptr);

    EXPECT_CALL(m_mediaPipelineMock, getMute(kSourceId, _))
        .WillOnce(Invoke(
            [&](int32_t, bool &mute)
            {
                mute = backendMute;
                return true;
            }));
    gboolean mute{TRUE};
    g_object_get(sink, "mute", &mute, nullptr);
    EXPECT_EQ(kLatestMute, mute);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldSetAndGetMutePropertyWithoutSourceAttached)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();

    g_object_set(sink, "mute", kMute, nullptr);
    gboolean mute{FALSE};
    g_object_get(sink, "mute", &mute, nullptr);
    EXPECT_EQ(kMute, mute);

    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldSetAndGetTextTrackIdProperty)
{
    const std::string kUpdatedTextTrackIdentifier{"UPDATED_TEXT"};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    std::string backendTextTrackIdentifier{kTextTrackIdentifier};
    EXPECT_CALL(m_mediaPipelineMock, getTextTrackIdentifier(_))
        .Times(2)
        .WillRepeatedly(Invoke(
            [&](auto &textTrackIdentifier)
            {
                textTrackIdentifier = backendTextTrackIdentifier;
                return true;
            }));
    EXPECT_CALL(m_mediaPipelineMock, setTextTrackIdentifier(kTextTrackIdentifier))
        .WillOnce(Invoke(
            [&]()
            {
                GValue nestedValue = G_VALUE_INIT;
                g_value_init(&nestedValue, G_TYPE_STRING);
                sink->priv->m_delegate->getProperty(IPlaybackDelegate::Property::TextTrackIdentifier, &nestedValue);
                EXPECT_EQ(kTextTrackIdentifier, std::string{g_value_get_string(&nestedValue)});
                g_value_unset(&nestedValue);
                const auto delegate = std::dynamic_pointer_cast<PullModeSubtitlePlaybackDelegate>(sink->priv->m_delegate);
                EXPECT_NE(nullptr, delegate);
                if (delegate)
                {
                    delegate->handleFlushCompleted();
                }
                GValue nestedUpdate = G_VALUE_INIT;
                g_value_init(&nestedUpdate, G_TYPE_STRING);
                g_value_set_string(&nestedUpdate, kUpdatedTextTrackIdentifier.c_str());
                sink->priv->m_delegate->setProperty(IPlaybackDelegate::Property::TextTrackIdentifier, &nestedUpdate);
                g_value_unset(&nestedUpdate);
                backendTextTrackIdentifier = kTextTrackIdentifier;
                return true;
            }));
    EXPECT_CALL(m_mediaPipelineMock, setTextTrackIdentifier(kUpdatedTextTrackIdentifier))
        .Times(2)
        .WillRepeatedly(Invoke(
            [&](const auto &textTrackIdentifier)
            {
                backendTextTrackIdentifier = textTrackIdentifier;
                return true;
            }));
    g_object_set(sink, "text-track-identifier", kTextTrackIdentifier.c_str(), nullptr);

    gchar *textTrackId{nullptr};
    g_object_get(sink, "text-track-identifier", &textTrackId, nullptr);
    EXPECT_EQ(kUpdatedTextTrackIdentifier, std::string{textTrackId});
    g_free(textTrackId);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldSetAndGetTextTrackIdPropertyWithoutSourceAttached)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();

    g_object_set(sink, "text-track-identifier", kTextTrackIdentifier.c_str(), nullptr);

    gchar *textTrackId{nullptr};
    g_object_get(sink, "text-track-identifier", &textTrackId, nullptr);
    EXPECT_EQ(kTextTrackIdentifier, std::string{textTrackId});
    g_free(textTrackId);

    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldNotSetTextTrackIdPropertyWhenItsEmpty)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();

    g_object_set(sink, "text-track-identifier", nullptr, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldSetAndGetWindowIdProperty)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();

    g_object_set(sink, "window-id", kWindowId, nullptr);

    guint windowId{0};
    g_object_get(sink, "window-id", &windowId, nullptr);
    EXPECT_EQ(kWindowId, windowId);

    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldSetAndGetAsyncProperty)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();

    g_object_set(sink, "async", kIsAsync, nullptr);

    gboolean async{FALSE};
    g_object_get(sink, "async", &async, nullptr);
    EXPECT_EQ(kIsAsync, async);

    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldNotSetAndGetInvalidProperty)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();

    g_object_class_install_property(G_OBJECT_GET_CLASS(sink), 123,
                                    g_param_spec_boolean("surprise", "surprise", "surprise", FALSE,
                                                         GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    g_object_set(sink, "surprise", kIsAsync, nullptr);
    gboolean async{FALSE};
    g_object_get(sink, "surprise", &async, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(sink), GST_STATE_NULL);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldSendQosEvent)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    sendPlaybackStateNotification(sink, firebolt::rialto::PlaybackState::PAUSED);

    auto mediaPlayerClient{m_mediaPipelineClient.lock()};
    ASSERT_TRUE(mediaPlayerClient);
    const firebolt::rialto::QosInfo kQosInfo{1, 2};
    mediaPlayerClient->notifyQos(kSourceId, kQosInfo);

    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_QOS));

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldHandleSetPtsOffsetEventValueNotPresent)
{
    constexpr guint64 kOffset{4325};

    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    sendPlaybackStateNotification(sink, firebolt::rialto::PlaybackState::PAUSED);

    GstStructure *structure{gst_structure_new("set-pts-offset", "different-value", G_TYPE_UINT64, kOffset, nullptr)};
    gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM, structure));

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldHandleSetPtsOffsetEventSetPosition)
{
    constexpr guint64 kOffset{4325};

    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    sendPlaybackStateNotification(sink, firebolt::rialto::PlaybackState::PAUSED);

    EXPECT_CALL(m_mediaPipelineMock, setSourcePosition(kSourceId, 0, _, _, _)).WillOnce(Return(true));
    GstSegment *segment{gst_segment_new()};
    gst_segment_init(segment, GST_FORMAT_TIME);
    EXPECT_TRUE(rialto_mse_base_sink_event(sink->priv->m_sinkPad, GST_OBJECT_CAST(sink), gst_event_new_segment(segment)));

    gst_segment_free(segment);

    EXPECT_CALL(m_mediaPipelineMock, setSubtitleOffset(kSourceId, kOffset)).WillOnce(Return(true));

    GstStructure *structure{gst_structure_new("set-pts-offset", "pts-offset", G_TYPE_UINT64, kOffset, nullptr)};
    gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM, structure));

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}