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

#include "Matchers.h"
#include "MediaPipelineCapabilitiesMock.h"
#include "RialtoGStreamerMSEBaseSinkPrivate.h"
#include "RialtoGStreamerMSEVideoSink.h"
#include "RialtoGstTest.h"
#include "RialtoVideoFrameCaptureHandle.h"
#include "VideoFrameCaptureMock.h"

#include <future>
#include <thread>

using firebolt::rialto::IMediaPipelineCapabilitiesFactory;
using firebolt::rialto::MediaPipelineCapabilitiesFactoryMock;
using firebolt::rialto::MediaPipelineCapabilitiesMock;
using testing::_;
using testing::DoAll;
using testing::Return;
using testing::SetArgReferee;
using testing::StrictMock;

namespace
{
constexpr bool kHasDrm{true};
constexpr int32_t kWidth{1920};
constexpr int32_t kHeight{1080};
constexpr bool kFrameStepOnPreroll{true};
constexpr int32_t kUnknownSourceId{-1};
const std::string kDefaultWindowSet{"0,0,1920,1080"};
const std::string kCustomWindowSet{"20,40,640,480"};
} // namespace

class GstreamerMseVideoSinkTests : public RialtoGstTest
{
public:
    GstreamerMseVideoSinkTests() = default;
    ~GstreamerMseVideoSinkTests() override = default;

    GstCaps *createDefaultCaps() const
    {
        return gst_caps_new_simple("video/x-h264", "width", G_TYPE_INT, kWidth, "height", G_TYPE_INT, kHeight, nullptr);
    }

    firebolt::rialto::IMediaPipeline::MediaSourceVideo createDefaultMediaSource() const
    {
        return firebolt::rialto::IMediaPipeline::MediaSourceVideo{"video/h264", kHasDrm, kWidth, kHeight};
    }
};

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToReachPausedStateWhenMediaPipelineCantBeCreated)
{
    constexpr firebolt::rialto::VideoRequirements kDefaultRequirements{3840, 2160};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    EXPECT_CALL(*m_mediaPipelineFactoryMock, createMediaPipeline(_, kDefaultRequirements)).WillOnce(Return(nullptr));
    EXPECT_EQ(GST_STATE_CHANGE_FAILURE, gst_element_set_state(pipeline, GST_STATE_PAUSED));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldNotHandleUnknownEvent)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_READY));

    gst_pad_set_active(videoSink->priv->m_sinkPad, TRUE);
    gst_pad_send_event(videoSink->priv->m_sinkPad, gst_event_new_gap(1, 1));

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldNotAttachSourceWhenPipelineIsBelowPausedState)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_READY));

    gst_pad_set_active(videoSink->priv->m_sinkPad, TRUE);
    GstCaps *caps{createDefaultCaps()};
    setCaps(videoSink, caps);

    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(pipeline, GST_STATE_NULL));

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldAttachSourceWithH264)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetQueuedImmediateOutput)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    // Queue an immediate-output request
    EXPECT_CALL(m_mediaPipelineMock, setImmediateOutput(_, true)).WillOnce(Return(true));
    g_object_set(videoSink, "immediate-output", TRUE, nullptr);

    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetImmediateOutputProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, setImmediateOutput(_, _)).WillOnce(Return(true));
    g_object_set(videoSink, "immediate-output", TRUE, nullptr);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetQueuedReportDecodeErrors)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    // Queue a report-decode-errors request
    EXPECT_CALL(m_mediaPipelineMock, setReportDecodeErrors(_, true)).WillOnce(Return(true));
    g_object_set(videoSink, "report-decode-errors", TRUE, nullptr);

    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetQueuedMetricSubscription)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    // VIDEO_FRAME_DROP (bit 0) | AUDIO_GAP (bit 5)
    g_object_set(videoSink, "metric-subscription", static_cast<guint>((1U << 0) | (1U << 5)), nullptr);
    EXPECT_CALL(m_mediaPipelineMock,
                setMetricSubscription(::testing::ElementsAre(firebolt::rialto::MetricType::VIDEO_FRAME_DROP,
                                                             firebolt::rialto::MetricType::AUDIO_GAP)))
        .WillOnce(Return(true));

    GstElement *pipeline = createPipelineWithSink(videoSink);
    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetMetricSubscriptionPropertyAfterAttach)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock,
                setMetricSubscription(::testing::ElementsAre(firebolt::rialto::MetricType::BUFFER_UNDERFLOW)))
        .WillOnce(Return(true));
    g_object_set(videoSink, "metric-subscription", static_cast<guint>(1U << 6), nullptr);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetAndGetMetricSubscriptionPropertyBeforeAttach)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    constexpr guint kFlags{static_cast<guint>((1U << 0) | (1U << 6))};
    g_object_set(videoSink, "metric-subscription", kFlags, nullptr);

    guint flags{0};
    g_object_get(videoSink, "metric-subscription", &flags, nullptr);
    EXPECT_EQ(flags, kFlags);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetReportDecodeErrorsProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, setReportDecodeErrors(_, _)).WillOnce(Return(true));
    g_object_set(videoSink, "report-decode-errors", TRUE, nullptr);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToSetReportDecodeErrorsPropertyDueToPipelinedFailure)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, setReportDecodeErrors(_, _)).WillOnce(Return(false));
    g_object_set(videoSink, "report-decode-errors", TRUE, nullptr);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToSetReportDecodeErrorsProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    // No pipeline therefore the m_mediaPipelineMock method setReportDecodeErrors() will not be called
    g_object_set(videoSink, "report-decode-errors", TRUE, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToSetImmediateOutputPropertyDueToPipelinedFailure)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, setImmediateOutput(_, _)).WillOnce(Return(false));
    g_object_set(videoSink, "immediate-output", TRUE, nullptr);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToSetImmediateOutputProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    // No pipeline therefore the m_mediaPipelineMock method setImmediateOutput() will not be called
    g_object_set(videoSink, "immediate-output", TRUE, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldGetImmediateOutputProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, getImmediateOutput(_, _)).WillOnce(DoAll(SetArgReferee<1>(true), Return(true)));
    gboolean immediateOutput;
    g_object_get(videoSink, "immediate-output", &immediateOutput, nullptr);
    EXPECT_TRUE(immediateOutput);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToGetImmediateOutputPropertyDueToPipelinedFailure)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, getImmediateOutput(_, _)).WillOnce(Return(false));
    gboolean immediateOutput{true};
    g_object_get(videoSink, "immediate-output", &immediateOutput, nullptr);
    EXPECT_FALSE(immediateOutput); // The return value for failure

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToGetImmediateOutputProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    // No pipeline therefore the m_mediaPipelineMock method getImmediateOutput() will not be called
    gboolean immediateOutput;
    g_object_get(videoSink, "immediate-output", &immediateOutput, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldGetVideoPtsProperty)
{
    constexpr gint64 kPosition{2500000000};
    constexpr double kVolume{1.0};
    constexpr gint64 kExpectedVideoPts{225000};

    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    sendPlaybackInfoNotification(videoSink, firebolt::rialto::PlaybackInfo{kPosition, kVolume});
    gint64 videoPts{0};
    g_object_get(videoSink, "video-pts", &videoPts, nullptr);
    EXPECT_EQ(videoPts, kExpectedVideoPts);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToGetVideoPtsProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    gint64 videoPts{0};
    g_object_get(videoSink, "video-pts", &videoPts, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldGetQueuedFramesProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, getQueuedFrames(_, _)).WillOnce(DoAll(SetArgReferee<1>(123), Return(true)));
    uint32_t queuedFrames{0};
    g_object_get(videoSink, "queued-frames", &queuedFrames, nullptr);
    EXPECT_EQ(queuedFrames, 123u);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToGetQueuedFramesPropertyDueToPipelinedFailure)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, getQueuedFrames(_, _)).WillOnce(Return(false));
    uint32_t queuedFrames{999};
    g_object_get(videoSink, "queued-frames", &queuedFrames, nullptr);
    EXPECT_EQ(queuedFrames, 0u);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToGetQueuedFramesProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    // No pipeline therefore the m_mediaPipelineMock method getQueuedFrames() will not be called
    uint32_t queuedFrames{999};
    g_object_get(videoSink, "queued-frames", &queuedFrames, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldGetFrameCountersProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    firebolt::rialto::VideoFrameCounters counters{};
    counters.renderedFrames = 100u;
    counters.droppedFrames = 7u;
    counters.corruptedFrames = 3u;
    EXPECT_CALL(m_mediaPipelineMock, getFrameCounters(_, _)).WillOnce(DoAll(SetArgReferee<1>(counters), Return(true)));

    GstStructure *frameCounters{nullptr};
    g_object_get(videoSink, "frame-counters", &frameCounters, nullptr);
    ASSERT_NE(frameCounters, nullptr);

    guint64 rendered{0};
    guint64 dropped{0};
    guint64 corrupted{0};
    EXPECT_TRUE(gst_structure_get_uint64(frameCounters, "rendered", &rendered));
    EXPECT_TRUE(gst_structure_get_uint64(frameCounters, "dropped", &dropped));
    EXPECT_TRUE(gst_structure_get_uint64(frameCounters, "corrupted", &corrupted));
    EXPECT_EQ(rendered, 100u);
    EXPECT_EQ(dropped, 7u);
    EXPECT_EQ(corrupted, 3u);

    gst_structure_free(frameCounters);
    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToGetFrameCountersPropertyWithoutClient)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    GstStructure *frameCounters{nullptr};
    g_object_get(videoSink, "frame-counters", &frameCounters, nullptr);
    EXPECT_EQ(frameCounters, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToGetFrameCountersPropertyWhenClientReturnsNoData)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, getFrameCounters(_, _)).WillOnce(Return(false));

    GstStructure *frameCounters{nullptr};
    g_object_get(videoSink, "frame-counters", &frameCounters, nullptr);
    EXPECT_EQ(frameCounters, nullptr);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToSetStreamSyncModePropertyOnRialtoFailure)
{
    TestContext textContext = createPipelineWithVideoSinkAndSetToPaused();

    constexpr gboolean kSyncModeStreaming{TRUE};
    EXPECT_CALL(m_mediaPipelineMock, setStreamSyncMode(textContext.m_sourceId, kSyncModeStreaming)).WillOnce(Return(false));
    g_object_set(textContext.m_sink, "syncmode-streaming", kSyncModeStreaming, nullptr);

    // Error is logged

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetStreamSyncMode)
{
    TestContext textContext = createPipelineWithVideoSinkAndSetToPaused();

    constexpr gboolean kSyncModeStreaming{TRUE};
    EXPECT_CALL(m_mediaPipelineMock, setStreamSyncMode(textContext.m_sourceId, kSyncModeStreaming)).WillOnce(Return(true));
    g_object_set(textContext.m_sink, "syncmode-streaming", kSyncModeStreaming, nullptr);

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetCachedStreamSyncMode)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    constexpr gboolean kSyncModeStreaming{TRUE};
    g_object_set(videoSink, "syncmode-streaming", kSyncModeStreaming, nullptr);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    EXPECT_CALL(m_mediaPipelineMock, setStreamSyncMode(kSourceId, kSyncModeStreaming)).WillOnce(Return(true));

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);

    setNullState(pipeline, kSourceId);

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldNotSetCachedStreamSyncModeOnRialtoFailure)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    constexpr gboolean kSyncModeStreaming{TRUE};
    g_object_set(videoSink, "syncmode-streaming", kSyncModeStreaming, nullptr);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    EXPECT_CALL(m_mediaPipelineMock, setStreamSyncMode(kSourceId, kSyncModeStreaming)).WillOnce(Return(false));

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);

    // Error is logged

    setNullState(pipeline, kSourceId);

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetShowVideoWindow)
{
    TestContext textContext = createPipelineWithVideoSinkAndSetToPaused();

    constexpr gboolean kShowVideoWindow{FALSE};
    EXPECT_CALL(m_mediaPipelineMock, setMute(textContext.m_sourceId, !(static_cast<bool>(kShowVideoWindow))))
        .WillOnce(Return(true));
    g_object_set(textContext.m_sink, "show-video-window", kShowVideoWindow, nullptr);

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetCachedShowVideoWindow)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    constexpr gboolean kShowVideoWindow{TRUE};
    g_object_set(videoSink, "show-video-window", kShowVideoWindow, nullptr);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    EXPECT_CALL(m_mediaPipelineMock, setMute(kSourceId, !(static_cast<bool>(kShowVideoWindow)))).WillOnce(Return(true));

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);

    setNullState(pipeline, kSourceId);

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldNotAttachSourceTwice)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(videoSink, caps);
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldAttachSourceWithVp9)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(
        firebolt::rialto::IMediaPipeline::MediaSourceVideo{"video/x-vp9", kHasDrm, kWidth, kHeight})};
    allSourcesWillBeAttached();

    GstCaps *caps{gst_caps_new_simple("video/x-vp9", "width", G_TYPE_INT, kWidth, "height", G_TYPE_INT, kHeight, nullptr)};
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldAttachSourceWithH265)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(
        firebolt::rialto::IMediaPipeline::MediaSourceVideo{"video/h265", kHasDrm, kWidth, kHeight})};
    allSourcesWillBeAttached();

    GstCaps *caps{
        gst_caps_new_simple("video/x-h265", "width", G_TYPE_INT, kWidth, "height", G_TYPE_INT, kHeight, nullptr)};
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldAttachSourceWithDolbyVision)
{
    constexpr unsigned kDvProfile{123};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{dolbyVisionSourceWillBeAttached(
        firebolt::rialto::IMediaPipeline::MediaSourceVideoDolbyVision{"video/h265", kDvProfile, kHasDrm, kWidth,
                                                                      kHeight})};
    allSourcesWillBeAttached();

    GstCaps *caps{gst_caps_new_simple("video/x-h265", "width", G_TYPE_INT, kWidth, "height", G_TYPE_INT, kHeight,
                                      "dovi-stream", G_TYPE_BOOLEAN, TRUE, "dv_profile", G_TYPE_UINT, kDvProfile,
                                      nullptr)};
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldReachPausedState)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(videoSink, caps);

    sendPlaybackStateNotification(videoSink, firebolt::rialto::PlaybackState::PAUSED);

    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToGetRectanglePropertyWhenPipelineIsBelowPausedState)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    gchar *rectangle{nullptr};
    g_object_get(videoSink, "rectangle", rectangle, nullptr);
    EXPECT_FALSE(rectangle);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldGetRectangleProperty)
{
    TestContext textContext = createPipelineWithVideoSinkAndSetToPaused();

    gchar *rectangle{nullptr};
    g_object_get(textContext.m_sink, "rectangle", &rectangle, nullptr);
    ASSERT_TRUE(rectangle);
    EXPECT_EQ(std::string(rectangle), kDefaultWindowSet);

    g_free(rectangle);
    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetAndGetMaxVideoWidthProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_object_set(videoSink, "max-video-width", kWidth, nullptr);

    unsigned maxVideoWidth{0};
    g_object_get(videoSink, "max-video-width", &maxVideoWidth, nullptr);
    EXPECT_EQ(kWidth, maxVideoWidth);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetAndGetMaxVideoHeightProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_object_set(videoSink, "max-video-height", kHeight, nullptr);

    unsigned maxVideoHeight{0};
    g_object_get(videoSink, "max-video-height", &maxVideoHeight, nullptr);
    EXPECT_EQ(maxVideoHeight, kHeight);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetAndGetMaxVideoWidthPropertyDeprecated)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_object_set(videoSink, "maxVideoWidth", kWidth, nullptr);

    unsigned maxVideoWidth{0};
    g_object_get(videoSink, "maxVideoWidth", &maxVideoWidth, nullptr);
    EXPECT_EQ(kWidth, maxVideoWidth);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetAndGetMaxVideoHeightPropertyDeprecated)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_object_set(videoSink, "maxVideoHeight", kHeight, nullptr);

    unsigned maxVideoHeight{0};
    g_object_get(videoSink, "maxVideoHeight", &maxVideoHeight, nullptr);
    EXPECT_EQ(maxVideoHeight, kHeight);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetAndGetFrameStepOnPrerollProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_object_set(videoSink, "frame-step-on-preroll", kFrameStepOnPreroll, nullptr);

    bool frameStepOnPreroll{false};
    g_object_get(videoSink, "frame-step-on-preroll", &frameStepOnPreroll, nullptr);
    EXPECT_EQ(frameStepOnPreroll, kFrameStepOnPreroll);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToSetRectanglePropertyWhenPipelineIsBelowPausedState)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_object_set(videoSink, "rectangle", kCustomWindowSet.c_str(), nullptr);

    // Sink should return cached value
    gchar *rectangle{nullptr};
    g_object_get(videoSink, "rectangle", &rectangle, nullptr);
    ASSERT_TRUE(rectangle);
    EXPECT_EQ(std::string(rectangle), kCustomWindowSet);
    g_free(rectangle);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToSetRectanglePropertyWhenStringIsNotValid)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_object_set(videoSink, "rectangle", nullptr, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetRectangleProperty)
{
    TestContext textContext = createPipelineWithVideoSinkAndSetToPaused();

    EXPECT_CALL(m_mediaPipelineMock, setVideoWindow(20, 40, 640, 480)).WillOnce(Return(true));
    g_object_set(textContext.m_sink, "rectangle", kCustomWindowSet.c_str(), nullptr);

    gchar *rectangle{nullptr};
    g_object_get(textContext.m_sink, "rectangle", &rectangle, nullptr);
    ASSERT_TRUE(rectangle);
    EXPECT_EQ(std::string(rectangle), kCustomWindowSet);

    g_free(rectangle);
    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetQueuedRectangleProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    g_object_set(videoSink, "rectangle", kCustomWindowSet.c_str(), nullptr);

    EXPECT_CALL(m_mediaPipelineMock, setVideoWindow(20, 40, 640, 480)).WillOnce(Return(true));
    load(pipeline);
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));

    gchar *rectangle{nullptr};
    g_object_get(videoSink, "rectangle", &rectangle, nullptr);
    ASSERT_TRUE(rectangle);
    EXPECT_EQ(std::string(rectangle), kCustomWindowSet);

    g_free(rectangle);
    setNullState(pipeline, kUnknownSourceId);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToSetFrameStepOnPrerollPropertyWhenPipelineIsBelowPausedState)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_object_set(videoSink, "frame-step-on-preroll", kFrameStepOnPreroll, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSetFrameStepOnPrerollProperty)
{
    TestContext textContext = createPipelineWithVideoSinkAndSetToPaused();

    EXPECT_CALL(m_mediaPipelineMock, renderFrame()).WillOnce(Return(true));
    g_object_set(textContext.m_sink, "frame-step-on-preroll", kFrameStepOnPreroll, nullptr);

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldNotRenderFrameTwice)
{
    TestContext textContext = createPipelineWithVideoSinkAndSetToPaused();

    EXPECT_CALL(m_mediaPipelineMock, renderFrame()).WillOnce(Return(true));
    g_object_set(textContext.m_sink, "frame-step-on-preroll", kFrameStepOnPreroll, nullptr);
    g_object_set(textContext.m_sink, "frame-step-on-preroll", kFrameStepOnPreroll, nullptr);

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldGetIsMasterPropertyFromMediaPipelineCapabilities)
{
    constexpr bool kIsMaster{false};
    TestContext textContext = createPipelineWithVideoSinkAndSetToPaused();

    std::unique_ptr<StrictMock<MediaPipelineCapabilitiesMock>> capabilitiesMock{
        std::make_unique<StrictMock<MediaPipelineCapabilitiesMock>>()};
    EXPECT_CALL(*capabilitiesMock, isVideoMaster(_)).WillOnce(DoAll(SetArgReferee<0>(kIsMaster), Return(true)));
    std::shared_ptr<StrictMock<MediaPipelineCapabilitiesFactoryMock>> capabilitiesFactoryMock{
        std::dynamic_pointer_cast<StrictMock<MediaPipelineCapabilitiesFactoryMock>>(
            IMediaPipelineCapabilitiesFactory::createFactory())};
    ASSERT_TRUE(capabilitiesFactoryMock);
    EXPECT_CALL(*capabilitiesFactoryMock, createMediaPipelineCapabilities())
        .WillOnce(Return(ByMove(std::move(capabilitiesMock))));
    gboolean isMaster{TRUE};
    g_object_get(textContext.m_sink, "is-master", &isMaster, nullptr);
    EXPECT_EQ(static_cast<bool>(isMaster), kIsMaster);

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldFailToGetOrSetUnknownProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();

    g_object_class_install_property(G_OBJECT_GET_CLASS(videoSink), 123,
                                    g_param_spec_boolean("surprise", "surprise", "surprise", FALSE,
                                                         GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gboolean value{FALSE};
    g_object_get(videoSink, "surprise", &value, nullptr);
    EXPECT_FALSE(value);

    constexpr gboolean kValue{FALSE};
    g_object_set(videoSink, "surprise", kValue, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldSendQosEvent)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createDefaultMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createDefaultCaps()};
    setCaps(videoSink, caps);

    sendPlaybackStateNotification(videoSink, firebolt::rialto::PlaybackState::PAUSED);

    auto mediaPlayerClient{m_mediaPipelineClient.lock()};
    ASSERT_TRUE(mediaPlayerClient);
    const firebolt::rialto::QosInfo kQosInfo{1, 2};
    mediaPlayerClient->notifyQos(kSourceId, kQosInfo);

    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_QOS));

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

namespace
{
std::shared_ptr<firebolt::rialto::IVideoFrameCapture> getCapture(GstElement *sink)
{
    RialtoVideoFrameCaptureHandle *handle{nullptr};
    g_object_get(sink, "video-frame-capture", &handle, nullptr);
    auto capture = rialto_video_frame_capture_handle_get(handle);
    if (handle)
        g_boxed_free(RIALTO_TYPE_VIDEO_FRAME_CAPTURE_HANDLE, handle);
    return capture;
}

void setCapture(GstElement *sink, const std::shared_ptr<firebolt::rialto::IVideoFrameCapture> &capture)
{
    RialtoVideoFrameCaptureHandle *handle = capture ? rialto_video_frame_capture_handle_new(capture) : nullptr;
    g_object_set(sink, "video-frame-capture", handle, nullptr);
    if (handle)
        g_boxed_free(RIALTO_TYPE_VIDEO_FRAME_CAPTURE_HANDLE, handle);
}
} // namespace

TEST_F(GstreamerMseVideoSinkTests, ShouldSetAndGetVideoFrameCaptureAndDropItOnDispose)
{
    std::shared_ptr<firebolt::rialto::IVideoFrameCapture> capture{
        std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);
    setPausedState(pipeline, videoSink); // the client is connected; nothing is committed yet
    GstElement *sink = GST_ELEMENT_CAST(videoSink);

    EXPECT_EQ(getCapture(sink), nullptr);
    setCapture(sink, capture);
    EXPECT_EQ(getCapture(sink), capture);
    EXPECT_GE(capture.use_count(), 2); // the sink holds a reference

    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    EXPECT_CALL(m_mediaPipelineMock, attachVideoFrameCapture(_)).WillOnce(Return(true)); // at commit
    allSourcesWillBeAttached();
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);

    setNullState(pipeline, kSourceId);
    gst_object_unref(pipeline);
    EXPECT_EQ(capture.use_count(), 1); // dropped with the sink and its client
}

TEST_F(GstreamerMseVideoSinkTests, ShouldRejectVideoFrameCaptureAfterCommit)
{
    std::shared_ptr<firebolt::rialto::IVideoFrameCapture> first{
        std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    std::shared_ptr<firebolt::rialto::IVideoFrameCapture> second{
        std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);
    setPausedState(pipeline, videoSink);
    setCapture(GST_ELEMENT_CAST(videoSink), first);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    EXPECT_CALL(m_mediaPipelineMock, attachVideoFrameCapture(_)).WillOnce(Return(true)); // at commit
    allSourcesWillBeAttached();
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps); // commits
    gst_caps_unref(caps);

    setCapture(GST_ELEMENT_CAST(videoSink), second); // refused with a warning
    EXPECT_EQ(getCapture(GST_ELEMENT_CAST(videoSink)), first);
    EXPECT_EQ(second.use_count(), 1);
    setCapture(GST_ELEMENT_CAST(videoSink), nullptr); // clearing is refused too
    EXPECT_EQ(getCapture(GST_ELEMENT_CAST(videoSink)), first);

    setNullState(pipeline, kSourceId);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldQueueVideoFrameCaptureBelowPausedAndDropItOnDispose)
{
    std::shared_ptr<firebolt::rialto::IVideoFrameCapture> capture{
        std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();

    setCapture(GST_ELEMENT_CAST(videoSink), capture);
    EXPECT_EQ(getCapture(GST_ELEMENT_CAST(videoSink)), capture);

    gst_element_set_state(GST_ELEMENT_CAST(videoSink), GST_STATE_NULL);
    gst_object_unref(videoSink);
    EXPECT_EQ(capture.use_count(), 1);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldStoreButNotSetRectangleWhileCaptureIsSet)
{
    std::shared_ptr<firebolt::rialto::IVideoFrameCapture> capture{
        std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);
    setPausedState(pipeline, videoSink);

    // exactly one window update: the one made without a capture
    EXPECT_CALL(m_mediaPipelineMock, setVideoWindow(20, 40, 640, 480)).WillOnce(Return(true));

    // with a capture: stored and readable, no setVideoWindow
    setCapture(GST_ELEMENT_CAST(videoSink), capture);
    g_object_set(videoSink, "rectangle", kCustomWindowSet.c_str(), nullptr);
    gchar *rectangle{nullptr};
    g_object_get(videoSink, "rectangle", &rectangle, nullptr);
    ASSERT_TRUE(rectangle);
    EXPECT_EQ(std::string(rectangle), kCustomWindowSet);
    g_free(rectangle);

    // Clearing capture restores the stored rectangle without another rectangle setter.
    setCapture(GST_ELEMENT_CAST(videoSink), nullptr);
    rectangle = nullptr;
    g_object_get(videoSink, "rectangle", &rectangle, nullptr);
    ASSERT_TRUE(rectangle);
    EXPECT_EQ(std::string(rectangle), kCustomWindowSet);
    g_free(rectangle);

    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);
    setNullState(pipeline, kSourceId);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldNotSetQueuedRectangleWhenCaptureIsSet)
{
    std::shared_ptr<firebolt::rialto::IVideoFrameCapture> capture{
        std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    // both set before the client connects
    g_object_set(videoSink, "rectangle", kCustomWindowSet.c_str(), nullptr);
    setCapture(GST_ELEMENT_CAST(videoSink), capture);
    GstElement *pipeline = createPipelineWithSink(videoSink);
    EXPECT_CALL(m_mediaPipelineMock, setVideoWindow(_, _, _, _)).Times(0);
    setPausedState(pipeline, videoSink);

    gchar *rectangle{nullptr};
    g_object_get(videoSink, "rectangle", &rectangle, nullptr);
    ASSERT_TRUE(rectangle);
    EXPECT_EQ(std::string(rectangle), kCustomWindowSet);
    g_free(rectangle);

    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    EXPECT_CALL(m_mediaPipelineMock, attachVideoFrameCapture(_)).WillOnce(Return(true)); // at commit
    allSourcesWillBeAttached();
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);
    setNullState(pipeline, kSourceId);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldRestoreQueuedRectangleWhenCaptureIsClearedBeforeClientConnects)
{
    const auto capture{std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *sink = GST_ELEMENT_CAST(videoSink);
    setCapture(sink, capture);
    g_object_set(sink, "rectangle", kCustomWindowSet.c_str(), nullptr);
    setCapture(sink, nullptr);

    GstElement *pipeline = createPipelineWithSink(videoSink);
    EXPECT_CALL(m_mediaPipelineMock, setVideoWindow(20, 40, 640, 480)).WillOnce(Return(true));
    setPausedState(pipeline, videoSink);
    gchar *rectangle{nullptr};
    g_object_get(sink, "rectangle", &rectangle, nullptr);
    EXPECT_STREQ(rectangle, kCustomWindowSet.c_str());
    g_free(rectangle);

    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);
    setNullState(pipeline, kSourceId);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldPreserveCaptureAcrossRestartAndAllowClearingItInNull)
{
    const auto capture{std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *sink = GST_ELEMENT_CAST(videoSink);
    setCapture(sink, capture);
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(sink, GST_STATE_NULL));
    EXPECT_EQ(getCapture(sink), capture);

    EXPECT_CALL(*m_controlFactoryMock, createControl()).WillOnce(Return(m_controlMock));
    EXPECT_CALL(*m_controlMock, registerClient(_, _))
        .WillOnce(DoAll(SetArgReferee<1>(firebolt::rialto::ApplicationState::RUNNING), Return(true)));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(sink, GST_STATE_READY));
    EXPECT_EQ(getCapture(sink), capture);
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(sink, GST_STATE_NULL));
    setCapture(sink, nullptr);
    EXPECT_EQ(getCapture(sink), nullptr);
    EXPECT_EQ(capture.use_count(), 1);
    gst_object_unref(sink);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldAttachPreservedCaptureAfterRestart)
{
    const auto capture{std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *sink = GST_ELEMENT_CAST(videoSink);
    setCapture(sink, capture);
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(sink, GST_STATE_NULL));

    EXPECT_CALL(*m_controlFactoryMock, createControl()).WillOnce(Return(m_controlMock));
    EXPECT_CALL(*m_controlMock, registerClient(_, _))
        .WillOnce(DoAll(SetArgReferee<1>(firebolt::rialto::ApplicationState::RUNNING), Return(true)));
    GstElement *pipeline = createPipelineWithSink(videoSink);
    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    EXPECT_CALL(m_mediaPipelineMock, attachVideoFrameCapture(testing::Eq(capture))).WillOnce(Return(true));
    allSourcesWillBeAttached();
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);
    EXPECT_EQ(getCapture(sink), capture);
    setNullState(pipeline, kSourceId);
    gst_object_unref(pipeline);
    EXPECT_EQ(capture.use_count(), 1);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldAllowReentrantCaptureUpdatesWhileRestoringRectangle)
{
    const auto first{std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    const auto second{std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *sink = GST_ELEMENT_CAST(videoSink);
    GstElement *pipeline = createPipelineWithSink(videoSink);
    setPausedState(pipeline, videoSink);
    setCapture(sink, first);
    g_object_set(sink, "rectangle", kCustomWindowSet.c_str(), nullptr);

    EXPECT_CALL(m_mediaPipelineMock, setVideoWindow(20, 40, 640, 480))
        .WillOnce(testing::Invoke(
            [&]()
            {
                EXPECT_EQ(getCapture(sink), nullptr);
                setCapture(sink, second);
                EXPECT_EQ(getCapture(sink), second);
                return true;
            }));
    setCapture(sink, nullptr);
    EXPECT_EQ(getCapture(sink), second);

    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    EXPECT_CALL(m_mediaPipelineMock, attachVideoFrameCapture(testing::Eq(second))).WillOnce(Return(true));
    allSourcesWillBeAttached();
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);
    setNullState(pipeline, kSourceId);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldKeepConcurrentCaptureUpdatesConsistentWithCommit)
{
    const auto first{std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    const auto second{std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *sink = GST_ELEMENT_CAST(videoSink);
    GstElement *pipeline = createPipelineWithSink(videoSink);
    setPausedState(pipeline, videoSink);
    std::promise<void> start;
    const auto ready{start.get_future().share()};
    auto update = [&](const std::shared_ptr<firebolt::rialto::IVideoFrameCapture> &capture)
    {
        ready.wait();
        for (int i = 0; i < 50; ++i)
            setCapture(sink, capture);
    };
    std::thread firstSetter{update, first};
    std::thread secondSetter{update, second};
    start.set_value();
    firstSetter.join();
    secondSetter.join();

    const auto reportedCapture{getCapture(sink)};
    ASSERT_NE(reportedCapture, nullptr);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    EXPECT_CALL(m_mediaPipelineMock, attachVideoFrameCapture(reportedCapture)).WillOnce(Return(true));
    allSourcesWillBeAttached();
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);
    setNullState(pipeline, kSourceId);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseVideoSinkTests, ShouldAllowCaptureReadsFromQueuedPropertyCallbacks)
{
    const auto capture{std::make_shared<testing::NiceMock<firebolt::rialto::VideoFrameCaptureMock>>()};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *sink = GST_ELEMENT_CAST(videoSink);
    setCapture(sink, capture);
    g_object_set(sink, "immediate-output", TRUE, nullptr);
    GstElement *pipeline = createPipelineWithSink(videoSink);
    setPausedState(pipeline, videoSink);

    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    EXPECT_CALL(m_mediaPipelineMock, attachVideoFrameCapture(testing::Eq(capture))).WillOnce(Return(true));
    allSourcesWillBeAttached();
    EXPECT_CALL(m_mediaPipelineMock, setImmediateOutput(kSourceId, true))
        .WillOnce(testing::Invoke(
            [&]()
            {
                EXPECT_EQ(getCapture(sink), capture);
                return true;
            }));
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);
    gst_caps_unref(caps);
    setNullState(pipeline, kSourceId);
    gst_object_unref(pipeline);
}
