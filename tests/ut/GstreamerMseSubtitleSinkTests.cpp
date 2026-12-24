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

#include "GStreamerMSEMediaPlayerClient.h"
#include "IPullModePlaybackDelegate.h"
#include "Matchers.h"
#include "PullModeSubtitlePlaybackDelegate.h"
#include "RialtoGStreamerMSEBaseSinkPrivate.h"
#include "RialtoGStreamerMSESubtitleSink.h"
#include "RialtoGstTest.h"
#include <chrono>
#include <future>

using testing::_;
using testing::DoAll;
using testing::Return;
using testing::SetArgReferee;

namespace
{
const std::string kTextTrackIdentifier{"TEXT"};
constexpr bool kMute{true};
constexpr uint32_t kWindowId{12};
constexpr bool kIsAsync{true};

class PausedCompletionDelegate : public PullModeSubtitlePlaybackDelegate
{
public:
    explicit PausedCompletionDelegate(GstElement *sink) : PullModeSubtitlePlaybackDelegate(sink) {}
    using PullModePlaybackDelegate::clearBuffers;
    using PullModePlaybackDelegate::completePausedTransition;

    void queueSample(GstSample *sample) { m_samples.push(sample); }
};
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

    void failSubtitleAttachmentAndWaitForPaused(RialtoMSEBaseSink *sink, GstElement *pipeline, GstCaps *caps)
    {
        load(pipeline);
        const GstStateChangeReturn pausedResult{gst_element_set_state(pipeline, GST_STATE_PAUSED)};
        EXPECT_TRUE(pausedResult == GST_STATE_CHANGE_SUCCESS || pausedResult == GST_STATE_CHANGE_ASYNC);
        EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).WillOnce(Return(false));
        EXPECT_CALL(m_mediaPipelineMock, pause()).WillRepeatedly(Return(true));
        allSourcesWillBeAttached();
        setCaps(sink, caps);
        if (pausedResult == GST_STATE_CHANGE_ASYNC)
        {
            EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));
            GstState currentState{GST_STATE_NULL};
            EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_get_state(pipeline, &currentState, nullptr, GST_SECOND));
            EXPECT_EQ(GST_STATE_PAUSED, currentState);
        }
    }

    void stopPipelineWithoutSubtitleSource(GstElement *pipeline)
    {
        EXPECT_CALL(m_mediaPipelineMock, stop()).WillOnce(Return(true));
        EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));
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

    setPausedState(pipeline, sink);
    const int32_t sourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();
    setCaps(sink, caps);
    setNullState(pipeline, sourceId);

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

TEST_F(GstreamerMseSubtitleSinkTests, ShouldNotRetryAttachAfterFailureWithinSamePausedSession)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).WillOnce(Return(false));
    EXPECT_CALL(m_mediaPipelineMock, allSourcesAttached()).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, removeSource(-1)).Times(0);

    auto delegate = std::dynamic_pointer_cast<IPullModePlaybackDelegate>(sink->priv->m_delegate);
    ASSERT_TRUE(delegate);
    EXPECT_EQ(GST_FLOW_OK, delegate->handleBuffer(gst_buffer_new_and_alloc(1)));
    EXPECT_TRUE(delegate->getFrontSample());

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);
    setCaps(sink, caps);
    EXPECT_FALSE(delegate->getFrontSample());

    auto discardedBuffers = std::async(std::launch::async,
                                       [delegate]()
                                       {
                                           for (unsigned bufferIndex = 0; bufferIndex < 32; ++bufferIndex)
                                           {
                                               if (delegate->handleBuffer(gst_buffer_new_and_alloc(1)) != GST_FLOW_OK)
                                               {
                                                   return false;
                                               }
                                           }
                                           return true;
                                       });
    const auto discardStatus = discardedBuffers.wait_for(std::chrono::seconds(1));
    EXPECT_EQ(std::future_status::ready, discardStatus);
    if (discardStatus != std::future_status::ready)
    {
        gst_element_set_state(pipeline, GST_STATE_READY);
    }
    EXPECT_TRUE(discardedBuffers.get());
    EXPECT_FALSE(delegate->getFrontSample());

    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));
    EXPECT_CALL(m_mediaPipelineMock, play(_)).Times(0);
    EXPECT_CALL(m_mediaPipelineMock, pause()).Times(0);
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_PLAYING));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_PAUSED));

    EXPECT_CALL(m_mediaPipelineMock, stop()).WillOnce(Return(true));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldCompleteUnavailableEosReceivedBeforePausedCompletion)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    setPausedState(pipeline, sink);
    EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).WillOnce(Return(false));
    EXPECT_CALL(m_mediaPipelineMock, allSourcesAttached()).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, removeSource(-1)).Times(0);

    GstCaps *caps{createDefaultCaps()};
    GST_STATE_LOCK(sink);
    setCaps(sink, caps);
    const gboolean handled =
        rialto_mse_base_sink_event(sink->priv->m_sinkPad, GST_OBJECT_CAST(sink), gst_event_new_eos());
    GST_STATE_UNLOCK(sink);
    EXPECT_TRUE(handled);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_PLAYING));

    GstMessage *message = getMessage(pipeline, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    ASSERT_NE(message, nullptr);
    EXPECT_EQ(GST_MESSAGE_EOS, GST_MESSAGE_TYPE(message));
    gst_message_unref(message);

    EXPECT_CALL(m_mediaPipelineMock, removeSource(-1)).Times(0);
    EXPECT_CALL(m_mediaPipelineMock, stop()).WillOnce(Return(true));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldCompletePendingPausedTransitionOnlyOnce)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    auto delegate = std::make_shared<PausedCompletionDelegate>(GST_ELEMENT_CAST(sink));
    EXPECT_CALL(*m_controlFactoryMock, createControl()).WillOnce(Return(m_controlMock));
    EXPECT_CALL(*m_controlMock, registerClient(_, _))
        .WillOnce(DoAll(SetArgReferee<1>(firebolt::rialto::ApplicationState::RUNNING), Return(true)));
    delegate->createControlBackend();
    rialto_mse_base_sink_initialise_delegate(sink, delegate);

    load(pipeline);
    delegate->postAsyncStart();

    EXPECT_CALL(m_mediaPipelineMock, pause()).Times(0);
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));

    GST_STATE_LOCK(sink);
    auto completion = std::async(std::launch::async, [delegate]() { return delegate->completePausedTransition(); });
    const auto completionStatus = completion.wait_for(std::chrono::seconds(1));
    GST_STATE_UNLOCK(sink);
    EXPECT_EQ(std::future_status::ready, completionStatus);
    EXPECT_TRUE(completion.get());
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));
    EXPECT_FALSE(delegate->completePausedTransition());

    delegate->queueSample(gst_sample_new(nullptr, nullptr, nullptr, nullptr));
    EXPECT_TRUE(delegate->getFrontSample());
    delegate->clearBuffers();
    EXPECT_FALSE(delegate->getFrontSample());

    EXPECT_CALL(m_mediaPipelineMock, removeSource(-1)).Times(0);
    EXPECT_CALL(m_mediaPipelineMock, stop()).WillOnce(Return(true));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldKeepFinalizedSubtitleUnavailableAfterReadyToPausedTransition)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).WillOnce(Return(false));
    EXPECT_CALL(m_mediaPipelineMock, allSourcesAttached()).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, removeSource(-1)).Times(0);

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_READY));

    EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).Times(0);
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));
    GstState currentState{GST_STATE_NULL};
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_get_state(pipeline, &currentState, nullptr, GST_SECOND));
    EXPECT_EQ(GST_STATE_PAUSED, currentState);

    setCaps(sink, caps);

    EXPECT_CALL(m_mediaPipelineMock, stop()).WillOnce(Return(true));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldRetryUnavailableSubtitleAfterMovingToNewPipeline)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    setPausedState(pipeline, sink);
    EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).WillOnce(Return(false));
    EXPECT_CALL(m_mediaPipelineMock, allSourcesAttached()).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, removeSource(-1)).Times(0);

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_READY));

    gst_object_ref(sink);
    EXPECT_TRUE(gst_bin_remove(GST_BIN(pipeline), GST_ELEMENT_CAST(sink)));
    GstElement *newPipeline = createPipelineWithSink(sink);

    auto backend = std::make_unique<testing::StrictMock<firebolt::rialto::MediaPipelineMock>>();
    auto *backendMock = backend.get();
    EXPECT_CALL(*m_mediaPipelineFactoryMock, createMediaPipeline(_, _))
        .WillOnce(Return(testing::ByMove(std::move(backend))));
    EXPECT_CALL(*backendMock, load(_, _, _, _)).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, stop()).WillOnce(Return(true));
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(newPipeline, GST_STATE_PAUSED));

    constexpr int32_t sourceId{42};
    EXPECT_CALL(*backendMock, attachSource(_))
        .WillOnce(testing::Invoke(
            [](auto &source)
            {
                source->setId(sourceId);
                return true;
            }));
    EXPECT_CALL(*backendMock, allSourcesAttached()).WillOnce(Return(true));
    EXPECT_CALL(*backendMock, pause()).WillOnce(Return(true));
    setCaps(sink, caps);

    EXPECT_CALL(*backendMock, removeSource(sourceId)).WillOnce(Return(true));
    EXPECT_CALL(*backendMock, stop()).WillOnce(Return(true));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(newPipeline, GST_STATE_NULL));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));
    gst_caps_unref(caps);
    gst_object_unref(newPipeline);
    gst_object_unref(pipeline);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldAttachSourceWithQueuedProperties)
{
    const auto kExpectedSource{firebolt::rialto::IMediaPipeline::MediaSourceSubtitle{"text/ttml", kTextTrackIdentifier}};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    g_object_set(sink, "mute", kMute, nullptr);
    g_object_set(sink, "text-track-identifier", kTextTrackIdentifier.c_str(), nullptr);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();

    EXPECT_CALL(m_mediaPipelineMock, setMute(kSourceId, kMute)).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, setTextTrackIdentifier(kTextTrackIdentifier)).WillOnce(Return(true));

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldReplayQueuedPtsOffsetAfterAttachment)
{
    constexpr guint64 kOffset{4325};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);

    GstStructure *structure{gst_structure_new("set-pts-offset", "pts-offset", G_TYPE_UINT64, kOffset, nullptr)};
    gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM, structure));

    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    EXPECT_CALL(m_mediaPipelineMock, setSubtitleOffset(kSourceId, kOffset)).WillOnce(Return(true));

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    setNullState(pipeline, kSourceId);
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

    EXPECT_CALL(m_mediaPipelineMock, getMute(kSourceId, _))
        .Times(testing::AtMost(1))
        .WillOnce(DoAll(SetArgReferee<1>(kMute), Return(true)));
    gboolean mute{FALSE};
    g_object_get(sink, "mute", &mute, nullptr);
    EXPECT_EQ(kMute, mute);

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
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    EXPECT_CALL(m_mediaPipelineMock, setTextTrackIdentifier(kTextTrackIdentifier)).WillOnce(Return(true));
    g_object_set(sink, "text-track-identifier", kTextTrackIdentifier.c_str(), nullptr);

    EXPECT_CALL(m_mediaPipelineMock, getTextTrackIdentifier(_))
        .Times(testing::AtMost(1))
        .WillOnce(DoAll(SetArgReferee<0>(kTextTrackIdentifier), Return(true)));
    gchar *textTrackId{nullptr};
    g_object_get(sink, "text-track-identifier", &textTrackId, nullptr);
    EXPECT_EQ(kTextTrackIdentifier, std::string{textTrackId});
    g_free(textTrackId);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldReadPendingControlsInsideBackendCallback)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    setPausedState(pipeline, sink);
    const int32_t sourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    EXPECT_CALL(m_mediaPipelineMock, setMute(sourceId, true)).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, setTextTrackIdentifier(kTextTrackIdentifier)).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, getMute(sourceId, _)).WillOnce(DoAll(SetArgReferee<1>(true), Return(true)));
    EXPECT_CALL(m_mediaPipelineMock, getTextTrackIdentifier(_))
        .WillOnce(DoAll(SetArgReferee<0>(kTextTrackIdentifier), Return(true)));

    std::promise<void> callbackDone;
    auto callbackResult = callbackDone.get_future();
    const gulong handler =
        g_signal_connect(sink, "buffer-underflow-callback",
                         G_CALLBACK(+[](RialtoMSEBaseSink *callbackSink, guint, gpointer, gpointer userData)
                                    {
                                        g_object_set(callbackSink, "mute", TRUE, "text-track-identifier",
                                                     kTextTrackIdentifier.c_str(), nullptr);
                                        gboolean mute{FALSE};
                                        gchar *trackIdentifier{nullptr};
                                        g_object_get(callbackSink, "mute", &mute, "text-track-identifier",
                                                     &trackIdentifier, nullptr);
                                        EXPECT_TRUE(mute);
                                        EXPECT_STREQ(kTextTrackIdentifier.c_str(), trackIdentifier);
                                        g_free(trackIdentifier);
                                        static_cast<std::promise<void> *>(userData)->set_value();
                                    }),
                         &callbackDone);

    auto mediaClient = std::dynamic_pointer_cast<GStreamerMSEMediaPlayerClient>(m_mediaPipelineClient.lock());
    ASSERT_TRUE(mediaClient);
    mediaClient->notifyBufferUnderflow(sourceId);
    EXPECT_EQ(std::future_status::ready, callbackResult.wait_for(std::chrono::seconds(1)));
    mediaClient->getClientState();
    g_signal_handler_disconnect(sink, handler);

    EXPECT_CALL(m_mediaPipelineMock, getMute(sourceId, _)).WillOnce(DoAll(SetArgReferee<1>(false), Return(true)));
    const std::string backendTrack{"BACKEND_TRACK"};
    EXPECT_CALL(m_mediaPipelineMock, getTextTrackIdentifier(_))
        .WillOnce(DoAll(SetArgReferee<0>(backendTrack), Return(true)));
    gboolean mute{TRUE};
    gchar *trackIdentifier{nullptr};
    g_object_get(sink, "mute", &mute, "text-track-identifier", &trackIdentifier, nullptr);
    EXPECT_FALSE(mute);
    EXPECT_STREQ(backendTrack.c_str(), trackIdentifier);
    g_free(trackIdentifier);

    setNullState(pipeline, sourceId);
    mediaClient.reset();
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

TEST_F(GstreamerMseSubtitleSinkTests, ShouldNotApplyQueuedControlsAfterAttachmentFailure)
{
    constexpr guint64 offset{4325};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    g_object_set(sink, "mute", kMute, nullptr);
    g_object_set(sink, "text-track-identifier", kTextTrackIdentifier.c_str(), nullptr);
    load(pipeline);
    const GstStateChangeReturn pausedResult{gst_element_set_state(pipeline, GST_STATE_PAUSED)};
    EXPECT_TRUE(pausedResult == GST_STATE_CHANGE_SUCCESS || pausedResult == GST_STATE_CHANGE_ASYNC);
    allSourcesWillBeAttached();

    GstStructure *structure{gst_structure_new("set-pts-offset", "pts-offset", G_TYPE_UINT64, offset, nullptr)};
    gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM, structure));

    EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).WillOnce(Return(false));
    EXPECT_CALL(m_mediaPipelineMock, pause()).WillRepeatedly(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, setMute(_, _)).Times(0);
    EXPECT_CALL(m_mediaPipelineMock, setTextTrackIdentifier(_)).Times(0);
    EXPECT_CALL(m_mediaPipelineMock, setSubtitleOffset(_, _)).Times(0);

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);
    setCaps(sink, caps);

    stopPipelineWithoutSubtitleSource(pipeline);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldIgnoreMuteAndHandleFlushAfterAttachmentFailure)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    GstCaps *caps{createDefaultCaps()};

    failSubtitleAttachmentAndWaitForPaused(sink, pipeline, caps);

    EXPECT_CALL(m_mediaPipelineMock, setMute(_, _)).Times(0);
    g_object_set(sink, "mute", kMute, nullptr);

    EXPECT_TRUE(rialto_mse_base_sink_event(sink->priv->m_sinkPad, GST_OBJECT_CAST(sink), gst_event_new_flush_stop(TRUE)));

    stopPipelineWithoutSubtitleSource(pipeline);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldRemainUnavailableAfterFailureOnNextPause)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    GstCaps *caps{createDefaultCaps()};

    failSubtitleAttachmentAndWaitForPaused(sink, pipeline, caps);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_READY));

    EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).Times(0);
    EXPECT_CALL(m_mediaPipelineMock, pause()).Times(0);
    const GstStateChangeReturn pausedResult{gst_element_set_state(pipeline, GST_STATE_PAUSED)};
    EXPECT_TRUE(pausedResult == GST_STATE_CHANGE_SUCCESS || pausedResult == GST_STATE_CHANGE_ASYNC);

    if (pausedResult == GST_STATE_CHANGE_ASYNC)
    {
        EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));
    }
    GstState currentState{GST_STATE_NULL};
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_get_state(pipeline, &currentState, nullptr, GST_SECOND));
    EXPECT_EQ(GST_STATE_PAUSED, currentState);

    setCaps(sink, caps);
    stopPipelineWithoutSubtitleSource(pipeline);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldRemainUnavailableAfterFlushFollowingFailure)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    GstCaps *caps{createDefaultCaps()};

    failSubtitleAttachmentAndWaitForPaused(sink, pipeline, caps);
    EXPECT_TRUE(rialto_mse_base_sink_event(sink->priv->m_sinkPad, GST_OBJECT_CAST(sink), gst_event_new_flush_stop(TRUE)));

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_READY));
    EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).Times(0);
    EXPECT_CALL(m_mediaPipelineMock, pause()).Times(0);
    const GstStateChangeReturn pausedResult{gst_element_set_state(pipeline, GST_STATE_PAUSED)};
    EXPECT_TRUE(pausedResult == GST_STATE_CHANGE_SUCCESS || pausedResult == GST_STATE_CHANGE_ASYNC);

    GstState currentState{GST_STATE_NULL};
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_get_state(pipeline, &currentState, nullptr, GST_SECOND));
    EXPECT_EQ(GST_STATE_PAUSED, currentState);
    setCaps(sink, caps);

    GstBuffer *buffer = gst_buffer_new_and_alloc(1);
    EXPECT_EQ(GST_FLOW_OK, rialto_mse_base_sink_chain(sink->priv->m_sinkPad, GST_OBJECT_CAST(sink), buffer));

    auto delegate = std::dynamic_pointer_cast<IPullModePlaybackDelegate>(sink->priv->m_delegate);
    ASSERT_TRUE(delegate);
    EXPECT_FALSE(delegate->getFrontSample());

    stopPipelineWithoutSubtitleSource(pipeline);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldPlayAndPauseWhenSubtitleIsAttached)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);
    sendPlaybackStateNotification(sink, firebolt::rialto::PlaybackState::PAUSED);

    EXPECT_CALL(m_mediaPipelineMock, play(_)).WillRepeatedly(Return(true));
    EXPECT_NE(GST_STATE_CHANGE_FAILURE, gst_element_set_state(pipeline, GST_STATE_PLAYING));
    sendPlaybackStateNotification(sink, firebolt::rialto::PlaybackState::PLAYING);
    GstState currentState{GST_STATE_NULL};
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_get_state(pipeline, &currentState, nullptr, GST_SECOND));
    EXPECT_EQ(GST_STATE_PLAYING, currentState);

    EXPECT_CALL(m_mediaPipelineMock, pause()).WillRepeatedly(Return(true));
    EXPECT_NE(GST_STATE_CHANGE_FAILURE, gst_element_set_state(pipeline, GST_STATE_PAUSED));
    sendPlaybackStateNotification(sink, firebolt::rialto::PlaybackState::PAUSED);
    currentState = GST_STATE_NULL;
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_get_state(pipeline, &currentState, nullptr, GST_SECOND));
    EXPECT_EQ(GST_STATE_PAUSED, currentState);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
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

TEST_F(GstreamerMseSubtitleSinkTests, ShouldHandleBufferWhenSubtitleIsAttached)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    const int32_t kSourceId{subtitleSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    GstBuffer *buffer = gst_buffer_new_and_alloc(1);
    EXPECT_EQ(GST_FLOW_OK, rialto_mse_base_sink_chain(sink->priv->m_sinkPad, GST_OBJECT_CAST(sink), buffer));

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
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

TEST_F(GstreamerMseSubtitleSinkTests, ShouldDiscardBuffersAfterSubtitleAttachmentFailure)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    GstCaps *caps{createDefaultCaps()};

    failSubtitleAttachmentAndWaitForPaused(sink, pipeline, caps);

    for (size_t bufferIndex = 0; bufferIndex < 30; ++bufferIndex)
    {
        GstBuffer *buffer = gst_buffer_new_and_alloc(1);
        EXPECT_EQ(GST_FLOW_OK, rialto_mse_base_sink_chain(sink->priv->m_sinkPad, GST_OBJECT_CAST(sink), buffer));
    }

    EXPECT_TRUE(gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_eos()));
    stopPipelineWithoutSubtitleSource(pipeline);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldCompleteEosLocallyWhenSubtitleIsUnavailable)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    GstCaps *caps{createDefaultCaps()};

    failSubtitleAttachmentAndWaitForPaused(sink, pipeline, caps);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_PLAYING));
    GstState currentState{GST_STATE_VOID_PENDING};
    GstState pendingState{GST_STATE_VOID_PENDING};
    EXPECT_NE(GST_STATE_CHANGE_FAILURE, gst_element_get_state(pipeline, &currentState, &pendingState, GST_SECOND));
    EXPECT_EQ(GST_STATE_PLAYING, currentState);

    GstMessage *completionMessage{getMessage(pipeline, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR))};
    if (!completionMessage)
    {
        EXPECT_TRUE(gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_eos()));
        completionMessage = getMessage(pipeline, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    }
    ASSERT_NE(completionMessage, nullptr);
    EXPECT_EQ(GST_MESSAGE_TYPE(completionMessage), GST_MESSAGE_EOS);
    gst_message_unref(completionMessage);

    stopPipelineWithoutSubtitleSource(pipeline);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldPostUnavailableEosWhilePlayingWithoutFlush)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    GstCaps *caps{createDefaultCaps()};
    failSubtitleAttachmentAndWaitForPaused(sink, pipeline, caps);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_PLAYING));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_get_state(pipeline, nullptr, nullptr, GST_SECOND));
    sink->priv->m_delegate->handleEos();

    GstMessage *message{getMessage(pipeline, GST_MESSAGE_EOS)};
    ASSERT_NE(message, nullptr);
    gst_message_unref(message);
    EXPECT_FALSE(getMessages(pipeline).contains(GST_MESSAGE_ERROR));

    stopPipelineWithoutSubtitleSource(pipeline);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldHandleEosBeforeCapsAsUnavailableSubtitle)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    setPausedState(pipeline, sink);
    allSourcesWillBeAttached();

    EXPECT_TRUE(rialto_mse_base_sink_event(sink->priv->m_sinkPad, GST_OBJECT_CAST(sink), gst_event_new_eos()));

    EXPECT_CALL(m_mediaPipelineMock, attachSource(_)).Times(0);
    GstCaps *caps{createDefaultCaps()};
    setCaps(sink, caps);

    stopPipelineWithoutSubtitleSource(pipeline);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldRepostUnavailableEosAfterPauseAndResume)
{
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);

    GstCaps *caps{createDefaultCaps()};
    failSubtitleAttachmentAndWaitForPaused(sink, pipeline, caps);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_PLAYING));
    EXPECT_TRUE(gst_pad_send_event(sink->priv->m_sinkPad, gst_event_new_eos()));

    GstMessage *initialEos{getMessage(pipeline, GST_MESSAGE_EOS)};
    ASSERT_NE(initialEos, nullptr);
    gst_message_unref(initialEos);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_PAUSED));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_PLAYING));

    GstMessage *eosMessage{getMessage(pipeline, GST_MESSAGE_EOS)};
    ASSERT_NE(eosMessage, nullptr);
    gst_message_unref(eosMessage);

    stopPipelineWithoutSubtitleSource(pipeline);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseSubtitleSinkTests, ShouldCacheTextTrackIdentifierAfterAttachmentFailure)
{
    constexpr char kNewTextTrackIdentifier[]{"NEW_TEXT"};
    RialtoMSEBaseSink *sink = createSubtitleSink();
    GstElement *pipeline = createPipelineWithSink(sink);
    GstCaps *caps{createDefaultCaps()};

    failSubtitleAttachmentAndWaitForPaused(sink, pipeline, caps);
    g_object_set(sink, "text-track-identifier", kNewTextTrackIdentifier, nullptr);

    gchar *cachedTextTrackIdentifier{nullptr};
    g_object_get(sink, "text-track-identifier", &cachedTextTrackIdentifier, nullptr);
    EXPECT_STREQ(kNewTextTrackIdentifier, cachedTextTrackIdentifier);
    g_free(cachedTextTrackIdentifier);

    stopPipelineWithoutSubtitleSource(pipeline);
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