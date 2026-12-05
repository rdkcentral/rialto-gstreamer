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
#include "PlaybinStub.h"
#include "PullModePlaybackDelegateMock.h"
#include "RialtoGStreamerMSEBaseSinkPrivate.h"
#include "RialtoGstTest.h"

using testing::_;
using testing::DoAll;
using testing::Invoke;
using testing::Return;
using testing::SaveArg;
using testing::SetArgReferee;
using testing::StrictMock;

namespace
{
constexpr int32_t kUnknownSourceId{-1};
constexpr bool kHasDrm{true};
constexpr int kChannels{1};
constexpr int kRate{48000};
const firebolt::rialto::AudioConfig kAudioConfig{kChannels, kRate, {}};
constexpr int kNumOfStreams{1};
constexpr gdouble kPlaybackRate{1.5};
constexpr gint64 kStart{12};
constexpr gint64 kStop{0};
constexpr bool kResetTime{true};
constexpr char kUpstreamStubKey[]{"rialto-ut-upstream-stub"};

MATCHER_P(BooleanGValueMatcher, expected, "")
{
    return arg && G_VALUE_HOLDS_BOOLEAN(arg) && (g_value_get_boolean(arg) == expected);
}

struct UpstreamQueryStub
{
    bool answerSeeking{false};
    gboolean seekable{FALSE};
    gint64 seekStart{0};
    gint64 seekStop{-1};
    bool answerDuration{false};
    GstFormat durationFormat{GST_FORMAT_TIME};
    gint64 duration{-1};
};

gboolean upstreamStubQueryFunction(GstPad *pad, GstObject * /*parent*/, GstQuery *query)
{
    auto *stub = static_cast<UpstreamQueryStub *>(g_object_get_data(G_OBJECT(pad), kUpstreamStubKey));
    if (!stub)
    {
        return FALSE;
    }
    switch (GST_QUERY_TYPE(query))
    {
    case GST_QUERY_SEEKING:
        if (stub->answerSeeking)
        {
            GstFormat fmt;
            gst_query_parse_seeking(query, &fmt, nullptr, nullptr, nullptr);
            gst_query_set_seeking(query, fmt, stub->seekable, stub->seekStart, stub->seekStop);
            return TRUE;
        }
        return FALSE;
    case GST_QUERY_DURATION:
        if (stub->answerDuration)
        {
            gst_query_set_duration(query, stub->durationFormat, stub->duration);
            return TRUE;
        }
        return FALSE;
    default:
        return FALSE;
    }
}

GstPad *linkUpstreamStubPad(RialtoMSEBaseSink *sink, UpstreamQueryStub *stub)
{
    GstPad *srcPad{gst_pad_new("upstream-stub-src", GST_PAD_SRC)};
    g_object_set_data(G_OBJECT(srcPad), kUpstreamStubKey, stub);
    gst_pad_set_query_function(srcPad, upstreamStubQueryFunction);
    EXPECT_EQ(GST_PAD_LINK_OK, gst_pad_link_full(srcPad, sink->priv->m_sinkPad, GST_PAD_LINK_CHECK_NOTHING));
    return srcPad;
}

void unlinkUpstreamStubPad(RialtoMSEBaseSink *sink, GstPad *srcPad)
{
    gst_pad_unlink(srcPad, sink->priv->m_sinkPad);
    gst_object_unref(srcPad);
}
} // namespace

class GstreamerMseBaseSinkTests : public RialtoGstTest
{
public:
    GstreamerMseBaseSinkTests() = default;
    ~GstreamerMseBaseSinkTests() override = default;
};

TEST_F(GstreamerMseBaseSinkTests, ShouldSwitchAudioSinkToPausedWithAVStreamsProperty)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *playbin = createPlaybin2WithSink(audioSink);

    g_object_set(playbin, "n-audio", 1, nullptr);
    g_object_set(playbin, "n-video", 0, nullptr);
    g_object_set(playbin, "flags", GST_PLAY_FLAG_AUDIO, nullptr);

    setPausedState(playbin, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(playbin, GST_MESSAGE_ASYNC_DONE));

    setNullState(playbin, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(playbin);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSwitchVideoSinkToPausedWithAVStreamsProperty)
{
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *playbin = createPlaybin2WithSink(videoSink);

    g_object_set(playbin, "n-audio", 0, nullptr);
    g_object_set(playbin, "n-video", 1, nullptr);
    g_object_set(playbin, "flags", GST_PLAY_FLAG_VIDEO, nullptr);

    setPausedState(playbin, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    sendPlaybackStateNotification(videoSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(playbin, GST_MESSAGE_ASYNC_DONE));

    setNullState(playbin, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(playbin);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldReachPlayingState)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    setPlayingState(pipeline);
    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PLAYING);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    pipelineWillGoToPausedState(audioSink); // PLAYING -> PAUSED
    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSendEos)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    setPlayingState(pipeline);
    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PLAYING);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::END_OF_STREAM);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_EOS));

    pipelineWillGoToPausedState(audioSink);
    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSendErrorWhenEosIsReportedInWrongState)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::END_OF_STREAM);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ERROR));

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSendQos)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    setPlayingState(pipeline);
    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PLAYING);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    auto mediaPipelineClient = m_mediaPipelineClient.lock();
    ASSERT_TRUE(mediaPipelineClient);
    const firebolt::rialto::QosInfo kQosInfo{1, 2};
    mediaPipelineClient->notifyQos(kSourceId, kQosInfo);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_QOS));

    pipelineWillGoToPausedState(audioSink);
    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSkipSendingEosWhenFlushing)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    setPlayingState(pipeline);
    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PLAYING);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    // Simulate flush
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::END_OF_STREAM);
    EXPECT_FALSE(waitForMessage(pipeline, GST_MESSAGE_EOS));

    pipelineWillGoToPausedState(audioSink);
    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldGetStatsProperty)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, getStats(_, _, _)).WillOnce(Return(true));
    GstStructure *stats{nullptr};
    g_object_get(audioSink, "stats", &stats, nullptr);
    EXPECT_NE(stats, nullptr);

    gst_structure_free(stats);
    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldGetFrameCountersProperty)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, getFrameCounters(_, _, _, _, _))
        .WillOnce(DoAll(SetArgReferee<1>(100u), SetArgReferee<2>(7u), SetArgReferee<3>(3u), SetArgReferee<4>(12345u),
                        Return(true)));

    GstStructure *frameCounters{nullptr};
    g_object_get(audioSink, "frame-counters", &frameCounters, nullptr);
    ASSERT_NE(frameCounters, nullptr);

    guint64 rendered{0};
    guint64 dropped{0};
    guint64 corrupted{0};
    guint64 timestamp{0};
    EXPECT_TRUE(gst_structure_get_uint64(frameCounters, "rendered", &rendered));
    EXPECT_TRUE(gst_structure_get_uint64(frameCounters, "dropped", &dropped));
    EXPECT_TRUE(gst_structure_get_uint64(frameCounters, "corrupted", &corrupted));
    EXPECT_TRUE(gst_structure_get_uint64(frameCounters, "timestamp", &timestamp));
    EXPECT_EQ(rendered, 100u);
    EXPECT_EQ(dropped, 7u);
    EXPECT_EQ(corrupted, 3u);
    EXPECT_EQ(timestamp, 12345u);

    gst_structure_free(frameCounters);
    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToGetFrameCountersPropertyWithoutClient)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    GstStructure *frameCounters{nullptr};
    g_object_get(audioSink, "frame-counters", &frameCounters, nullptr);
    EXPECT_EQ(frameCounters, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToGetFrameCountersPropertyWhenClientReturnsNoData)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    EXPECT_CALL(m_mediaPipelineMock, getFrameCounters(_, _, _, _, _)).WillOnce(Return(false));

    GstStructure *frameCounters{nullptr};
    g_object_get(audioSink, "frame-counters", &frameCounters, nullptr);
    EXPECT_EQ(frameCounters, nullptr);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToGetStatsProperty)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    // No pipeline therefore the stats should still be null
    GstStructure *stats{nullptr};
    g_object_get(audioSink, "stats", &stats, nullptr);
    EXPECT_EQ(stats, nullptr);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldPostErrorWhenControlReportsUnknownApplicationState)
{
    std::weak_ptr<firebolt::rialto::IControlClient> weakControlClient;
    EXPECT_CALL(*m_controlFactoryMock, createControl()).WillOnce(Return(m_controlMock));
    EXPECT_CALL(*m_controlMock, registerClient(_, _))
        .WillOnce(DoAll(SaveArg<0>(&weakControlClient), SetArgReferee<1>(firebolt::rialto::ApplicationState::RUNNING),
                        Return(true)));

    GstElement *audioSinkElement = gst_element_factory_make("rialtomseaudiosink", "rialtomseaudiosink");
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(audioSinkElement, GST_STATE_READY));
    auto *audioSink = RIALTO_MSE_BASE_SINK(audioSinkElement);
    GstElement *pipeline = createPipelineWithSink(audioSink);

    auto controlClient = weakControlClient.lock();
    ASSERT_TRUE(controlClient);

    controlClient->notifyApplicationState(firebolt::rialto::ApplicationState::UNKNOWN);

    GstMessage *receivedMessage{getMessage(pipeline, GST_MESSAGE_ERROR)};
    ASSERT_NE(receivedMessage, nullptr);

    GError *err = nullptr;
    gchar *debug = nullptr;
    gst_message_parse_error(receivedMessage, &err, &debug);
    EXPECT_EQ(err->domain, GST_STREAM_ERROR);
    EXPECT_EQ(err->code, 0);
    EXPECT_NE(err->message, nullptr);
    EXPECT_NE(debug, nullptr);

    g_free(debug);
    g_error_free(err);
    gst_message_unref(receivedMessage);

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldNotPostErrorWhenControlReportsRunningApplicationState)
{
    std::weak_ptr<firebolt::rialto::IControlClient> weakControlClient;
    EXPECT_CALL(*m_controlFactoryMock, createControl()).WillOnce(Return(m_controlMock));
    EXPECT_CALL(*m_controlMock, registerClient(_, _))
        .WillOnce(DoAll(SaveArg<0>(&weakControlClient), SetArgReferee<1>(firebolt::rialto::ApplicationState::RUNNING),
                        Return(true)));

    GstElement *audioSinkElement = gst_element_factory_make("rialtomseaudiosink", "rialtomseaudiosink");
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(audioSinkElement, GST_STATE_READY));
    auto *audioSink = RIALTO_MSE_BASE_SINK(audioSinkElement);
    GstElement *pipeline = createPipelineWithSink(audioSink);

    auto controlClient = weakControlClient.lock();
    ASSERT_TRUE(controlClient);

    controlClient->notifyApplicationState(firebolt::rialto::ApplicationState::RUNNING);
    EXPECT_FALSE(waitForMessage(pipeline, GST_MESSAGE_ERROR));

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldGetLastSample)
{
    gboolean enabled{FALSE};
    GstSample *lastSample{};

    RialtoMSEBaseSink *audioSink = createAudioSink();

    // last-buffer should be disabled by default
    g_object_get(audioSink, "enable-last-sample", &enabled, nullptr);
    g_object_get(audioSink, "last-sample", &lastSample, nullptr);
    EXPECT_EQ(enabled, FALSE);
    EXPECT_EQ(lastSample, nullptr);

    // Let's enable it
    g_object_set(audioSink, "enable-last-sample", TRUE, nullptr);
    g_object_get(audioSink, "enable-last-sample", &enabled, nullptr);
    EXPECT_EQ(enabled, TRUE);
    // There should be no sample yet before calling chain function:
    g_object_get(audioSink, "last-sample", &lastSample, nullptr);
    EXPECT_EQ(lastSample, nullptr);

    GstBuffer *buffer = gst_buffer_new();
    GstBuffer *bufferRef = gst_buffer_ref(buffer);

    EXPECT_EQ(GST_FLOW_OK, rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    // Now, last-sample should hold the last sample
    g_object_get(audioSink, "last-sample", &lastSample, nullptr);
    EXPECT_NE(lastSample, nullptr);
    EXPECT_EQ(gst_sample_get_buffer(lastSample), bufferRef);
    gst_buffer_unref(bufferRef);
    gst_sample_unref(lastSample);
    lastSample = nullptr;

    // After calling second time chain, last-sample should be updated
    GstBuffer *secondBuffer = gst_buffer_new();
    GstBuffer *secondBufferRef = gst_buffer_ref(secondBuffer);

    EXPECT_EQ(GST_FLOW_OK,
              rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), secondBuffer));

    // Now, last-sample should hold the last sample
    g_object_get(audioSink, "last-sample", &lastSample, nullptr);
    EXPECT_NE(lastSample, nullptr);
    EXPECT_EQ(gst_sample_get_buffer(lastSample), secondBufferRef);
    gst_buffer_unref(secondBufferRef);
    gst_sample_unref(lastSample);
    lastSample = nullptr;

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSetAndGetIsSinglePathStreamProperty)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    g_object_set(audioSink, "single-path-stream", true, nullptr);

    gboolean value{FALSE};
    g_object_get(audioSink, "single-path-stream", &value, nullptr);
    EXPECT_TRUE(value);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSetAndGetStreamsNumberProperty)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    g_object_set(audioSink, "streams-number", kNumOfStreams, nullptr);

    int value{0};
    g_object_get(audioSink, "streams-number", &value, nullptr);
    EXPECT_EQ(value, kNumOfStreams);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSetAndGetReportOutputProtectionProperty)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    gboolean value{TRUE};
    g_object_get(audioSink, "report-output-protection", &value, nullptr);
    EXPECT_FALSE(value);

    g_object_set(audioSink, "report-output-protection", TRUE, nullptr);
    g_object_get(audioSink, "report-output-protection", &value, nullptr);
    EXPECT_TRUE(value);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldReturnDefaultReportOutputProtectionPropertyWithoutDelegate)
{
    RialtoMSEBaseSink *audioSink = createAudioSinkWithoutDelegate();

    gboolean value{TRUE};
    g_object_get(audioSink, "report-output-protection", &value, nullptr);
    EXPECT_FALSE(value);

    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldForwardReportOutputProtectionPropertyToCurrentDelegate)
{
    RialtoMSEBaseSink *audioSink = createAudioSinkWithoutDelegate();
    auto delegate{std::make_shared<StrictMock<PullModePlaybackDelegateMock>>()};
    rialto_mse_base_sink_initialise_delegate(audioSink, delegate);

    EXPECT_CALL(*delegate, setProperty(IPlaybackDelegate::Property::ReportOutputProtection, BooleanGValueMatcher(TRUE)));
    g_object_set(audioSink, "report-output-protection", TRUE, nullptr);

    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldApplyReportOutputProtectionPropertySetBeforeReady)
{
    RialtoMSEBaseSink *audioSink = createAudioSinkWithoutDelegate();

    // Set in NULL state: queued and applied to the delegate created on NULL->READY
    g_object_set(audioSink, "report-output-protection", TRUE, nullptr);

    EXPECT_CALL(*m_controlFactoryMock, createControl()).WillOnce(Return(m_controlMock));
    EXPECT_CALL(*m_controlMock, registerClient(_, _))
        .WillOnce(DoAll(SetArgReferee<1>(firebolt::rialto::ApplicationState::RUNNING), Return(true)));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_READY));

    gboolean value{FALSE};
    g_object_get(audioSink, "report-output-protection", &value, nullptr);
    EXPECT_TRUE(value);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldResetReportOutputProtectionPropertyWithNewDelegate)
{
    // Like the other sink properties, the value lives in the delegate, which is recreated on NULL->READY
    RialtoMSEBaseSink *audioSink = createAudioSink();
    g_object_set(audioSink, "report-output-protection", TRUE, nullptr);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);

    EXPECT_CALL(*m_controlFactoryMock, createControl()).WillOnce(Return(m_controlMock));
    EXPECT_CALL(*m_controlMock, registerClient(_, _))
        .WillOnce(DoAll(SetArgReferee<1>(firebolt::rialto::ApplicationState::RUNNING), Return(true)));
    EXPECT_EQ(GST_STATE_CHANGE_SUCCESS, gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_READY));

    gboolean value{TRUE};
    g_object_get(audioSink, "report-output-protection", &value, nullptr);
    EXPECT_FALSE(value);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSetAndGetHasDrmProperty)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    g_object_set(audioSink, "has-drm", true, nullptr);

    gboolean value{FALSE};
    g_object_get(audioSink, "has-drm", &value, nullptr);
    EXPECT_TRUE(value);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldQuerySeeking)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstQuery *query{gst_query_new_seeking(GST_FORMAT_DEFAULT)};
    EXPECT_TRUE(gst_element_query(GST_ELEMENT_CAST(audioSink), query));
    gst_query_unref(query);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldReportNotSeekableWhenNoUpstreamIsLinked)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstQuery *query{gst_query_new_seeking(GST_FORMAT_TIME)};
    EXPECT_TRUE(gst_element_query(GST_ELEMENT_CAST(audioSink), query));

    GstFormat fmt;
    gboolean seekable{TRUE};
    gint64 segStart{-1};
    gint64 segStop{-1};
    gst_query_parse_seeking(query, &fmt, &seekable, &segStart, &segStop);
    EXPECT_EQ(fmt, GST_FORMAT_TIME);
    EXPECT_FALSE(seekable);
    EXPECT_EQ(segStart, 0);
    EXPECT_EQ(segStop, -1);
    gst_query_unref(query);

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldForwardSeekingQueryToSeekableUpstream)
{
    constexpr gint64 kSeekStart{0};
    constexpr gint64 kSeekStop{123456789};
    RialtoMSEBaseSink *audioSink = createAudioSink();

    UpstreamQueryStub stub;
    stub.answerSeeking = true;
    stub.seekable = TRUE;
    stub.seekStart = kSeekStart;
    stub.seekStop = kSeekStop;
    GstPad *upstreamPad{linkUpstreamStubPad(audioSink, &stub)};

    GstQuery *query{gst_query_new_seeking(GST_FORMAT_TIME)};
    EXPECT_TRUE(gst_element_query(GST_ELEMENT_CAST(audioSink), query));

    GstFormat fmt;
    gboolean seekable{FALSE};
    gint64 segStart{-1};
    gint64 segStop{-1};
    gst_query_parse_seeking(query, &fmt, &seekable, &segStart, &segStop);
    EXPECT_EQ(fmt, GST_FORMAT_TIME);
    EXPECT_TRUE(seekable);
    EXPECT_EQ(segStart, kSeekStart);
    EXPECT_EQ(segStop, kSeekStop);
    gst_query_unref(query);

    unlinkUpstreamStubPad(audioSink, upstreamPad);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldReportNotSeekableWhenUpstreamDeclinesSeekingQuery)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    UpstreamQueryStub stub;
    stub.answerSeeking = false;
    GstPad *upstreamPad{linkUpstreamStubPad(audioSink, &stub)};

    GstQuery *query{gst_query_new_seeking(GST_FORMAT_TIME)};
    EXPECT_TRUE(gst_element_query(GST_ELEMENT_CAST(audioSink), query));

    gboolean seekable{TRUE};
    gst_query_parse_seeking(query, nullptr, &seekable, nullptr, nullptr);
    EXPECT_FALSE(seekable);
    gst_query_unref(query);

    unlinkUpstreamStubPad(audioSink, upstreamPad);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldForwardNotSeekableAnswerFromUpstream)
{
    constexpr gint64 kSeekStart{5};
    constexpr gint64 kSeekStop{999};
    RialtoMSEBaseSink *audioSink = createAudioSink();

    UpstreamQueryStub stub;
    stub.answerSeeking = true;
    stub.seekable = FALSE;
    stub.seekStart = kSeekStart;
    stub.seekStop = kSeekStop;
    GstPad *upstreamPad{linkUpstreamStubPad(audioSink, &stub)};

    GstQuery *query{gst_query_new_seeking(GST_FORMAT_TIME)};
    EXPECT_TRUE(gst_element_query(GST_ELEMENT_CAST(audioSink), query));

    gboolean seekable{TRUE};
    gint64 segStart{-1};
    gint64 segStop{-1};
    gst_query_parse_seeking(query, nullptr, &seekable, &segStart, &segStop);
    EXPECT_FALSE(seekable);
    EXPECT_EQ(segStart, kSeekStart);
    EXPECT_EQ(segStop, kSeekStop);
    gst_query_unref(query);

    unlinkUpstreamStubPad(audioSink, upstreamPad);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToQueryPositionWhenPipelineIsBelowPaused)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    gint64 position{0};
    EXPECT_FALSE(gst_element_query_position(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &position));
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToQueryPositionWhenSourceNotAttached)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    load(pipeline);
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));

    gint64 position{0};
    EXPECT_FALSE(gst_element_query_position(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &position));

    setNullState(pipeline, kUnknownSourceId);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToQueryPositionWhenPositionIsInvalid)
{
    constexpr gint64 kInvalidPosition{-1};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    gint64 position{0};
    constexpr double kVolume{0.8};
    sendPlaybackInfoNotification(audioSink, firebolt::rialto::PlaybackInfo{kInvalidPosition, kVolume});
    EXPECT_FALSE(gst_element_query_position(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &position));

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToQueryPositionWhenFlushing)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_CALL(m_mediaPipelineMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(true));

    std::mutex flushMutex;
    std::condition_variable flushCond;
    bool flushFlag{false};
    std::thread t{[&]()
                  {
                      std::unique_lock<std::mutex> lock{flushMutex};
                      flushCond.wait_for(lock, std::chrono::milliseconds{500}, [&]() { return flushFlag; });
                      auto mediaPipelineClient = m_mediaPipelineClient.lock();
                      ASSERT_TRUE(mediaPipelineClient);
                      mediaPipelineClient->notifySourceFlushed(kSourceId);
                      mediaPipelineClient.reset();
                  }};

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_stop(kResetTime)));

    gint64 position{0};
    EXPECT_FALSE(gst_element_query_position(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &position));

    {
        std::unique_lock<std::mutex> lock{flushMutex};
        flushFlag = true;
        flushCond.notify_one();
    }

    t.join();

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldQueryPosition)
{
    constexpr gint64 kPosition{1234};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    gint64 position{0};
    constexpr double kVolume{0.8};
    sendPlaybackInfoNotification(audioSink, firebolt::rialto::PlaybackInfo{kPosition, kVolume});
    EXPECT_TRUE(gst_element_query_position(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &position));
    EXPECT_EQ(position, kPosition);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldQueryAudioSinkPosition)
{
    constexpr gint64 kPosition{1234};
    constexpr gint64 kVideoPosition{1235};
    constexpr gint64 kAudioPosition{1233};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    gint64 position{0};
    constexpr double kVolume{0.8};
    sendPlaybackInfoNotification(audioSink,
                                 firebolt::rialto::PlaybackInfo{kPosition, kVolume, kVideoPosition, kAudioPosition});
    EXPECT_TRUE(gst_element_query_position(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &position));
    EXPECT_EQ(position, kAudioPosition);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldQueryVideoSinkPosition)
{
    constexpr gint64 kPosition{1234};
    constexpr gint64 kVideoPosition{1235};
    constexpr gint64 kAudioPosition{1233};
    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);
    const int32_t kSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createVideoCaps()};
    setCaps(videoSink, caps);

    gint64 position{0};
    constexpr double kVolume{0.8};
    sendPlaybackInfoNotification(videoSink,
                                 firebolt::rialto::PlaybackInfo{kPosition, kVolume, kVideoPosition, kAudioPosition});
    EXPECT_TRUE(gst_element_query_position(GST_ELEMENT_CAST(videoSink), GST_FORMAT_TIME, &position));
    EXPECT_EQ(position, kVideoPosition);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSkipQueryingPositionWithInvalidFormat)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    gint64 position{0};
    EXPECT_TRUE(gst_element_query_position(GST_ELEMENT_CAST(audioSink), GST_FORMAT_DEFAULT, &position));

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekWhenFlagIsWrong)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_NONE, GST_SEEK_TYPE_NONE, kStart, GST_SEEK_TYPE_NONE, kStop));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekWithWrongFormat)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_DEFAULT,
                                  GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_NONE, kStart, GST_SEEK_TYPE_NONE, kStop));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekWithWrongSeekType)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_NONE, kStart, GST_SEEK_TYPE_NONE, kStop));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekWithSeekTypeEnd)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_END, kStart, GST_SEEK_TYPE_NONE, kStop));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekWithWrongPosition)
{
    constexpr gint64 kWrongStart{-1};
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_SET, kWrongStart, GST_SEEK_TYPE_NONE, kStop));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekBelowPausedState)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(audioSink), kPlaybackRate, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH,
                                  GST_SEEK_TYPE_SET, kStart, GST_SEEK_TYPE_NONE, kStop));
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekWhenSendingUpstreamEventFails)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_SET, kStart, GST_SEEK_TYPE_NONE, kStop));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekWhenSendingUpstreamEventFailsWithAttachedSource)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    sendPlaybackStateNotification(textContext.m_sink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(textContext.m_pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_SET, kStart, GST_SEEK_TYPE_NONE, kStop));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekWhenSendingUpstreamEventFailsWithAttachedSourceInPlayingState)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    sendPlaybackStateNotification(textContext.m_sink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(textContext.m_pipeline, GST_MESSAGE_ASYNC_DONE));

    setPlayingState(textContext.m_pipeline);
    sendPlaybackStateNotification(textContext.m_sink, firebolt::rialto::PlaybackState::PLAYING);

    EXPECT_TRUE(waitForMessage(textContext.m_pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_SET, kStart, GST_SEEK_TYPE_NONE, kStop));

    pipelineWillGoToPausedState(textContext.m_sink); // PLAYING -> PAUSED
    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldQuerySegmentAfterSeek)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_SET, kStart, GST_SEEK_TYPE_NONE, kStop));

    GstQuery *query{gst_query_new_segment(GST_FORMAT_DEFAULT)};
    EXPECT_TRUE(gst_element_query(GST_ELEMENT_CAST(textContext.m_sink), query));

    gdouble rate{1.0};
    GstFormat format{GST_FORMAT_DEFAULT};
    gint64 startValue{0};
    gint64 stopValue{0};
    gst_query_parse_segment(query, &rate, &format, &startValue, &stopValue);
    EXPECT_EQ(rate, kPlaybackRate);
    EXPECT_EQ(startValue, kStart);
    EXPECT_EQ(format, GST_FORMAT_TIME);

    gst_query_unref(query);

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

#if GST_CHECK_VERSION(1, 18, 0)
TEST_F(GstreamerMseBaseSinkTests, ShouldFailToSeekWithPlaybackRateChangeWhenPipelineIsBelowPaused)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(audioSink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_INSTANT_RATE_CHANGE, GST_SEEK_TYPE_NONE, kStart, GST_SEEK_TYPE_NONE,
                                  kStop));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSeekWithPlaybackRateChange)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    EXPECT_CALL(m_mediaPipelineMock, setPlaybackRate(kPlaybackRate)).WillOnce(Return(true));
    EXPECT_TRUE(gst_element_seek(GST_ELEMENT_CAST(textContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                 GST_SEEK_FLAG_INSTANT_RATE_CHANGE, GST_SEEK_TYPE_NONE, kStart, GST_SEEK_TYPE_NONE,
                                 kStop));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSkipHandlingInstantRateChangeWhenLastSeqnumIsTheSame)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstEvent *event{gst_event_new_instant_rate_change(1.0, GST_SEGMENT_FLAG_NONE)};
    guint32 seqnum{1};
    gst_event_set_seqnum(event, seqnum);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), event));

    GstEvent *event2{gst_event_new_instant_rate_change(1.0, GST_SEGMENT_FLAG_NONE)};
    gst_event_set_seqnum(event2, seqnum);
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), event2));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSkipHandlingInstantRateChangeWhenCurrentSeqnumIsTheSame)
{
    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();

    GstEvent *instantRateChangeEv{gst_event_new_instant_rate_change(1.0, GST_SEGMENT_FLAG_NONE)};
    GstEvent *instantRateSyncTimeEv{gst_event_new_instant_rate_sync_time(kPlaybackRate, 0, 0)};
    guint32 seqnum{1};
    gst_event_set_seqnum(instantRateChangeEv, seqnum);
    gst_event_set_seqnum(instantRateSyncTimeEv, seqnum);

    EXPECT_CALL(m_mediaPipelineMock, setPlaybackRate(kPlaybackRate)).WillOnce(Return(true));
    gst_element_send_event(GST_ELEMENT_CAST(textContext.m_sink), instantRateSyncTimeEv);

    EXPECT_TRUE(rialto_mse_base_sink_event(textContext.m_sink->priv->m_sinkPad, GST_OBJECT_CAST(textContext.m_sink),
                                           instantRateChangeEv));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}
#endif

TEST_F(GstreamerMseBaseSinkTests, ShouldDiscardBufferInChainFunctionWhenFlushing)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstBuffer *buffer = gst_buffer_new();

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    EXPECT_EQ(GST_FLOW_FLUSHING,
              rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAddBufferInChainFunction)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstBuffer *buffer = gst_buffer_new();

    EXPECT_EQ(GST_FLOW_OK, rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldWaitAndAddBufferInChainFunction)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    GstSegment *segment{gst_segment_new()};
    gst_segment_init(segment, GST_FORMAT_TIME);

    constexpr guint64 kPosition{0};
    constexpr bool kResetTime{false};
    constexpr bool kAppliedRate = 1.0;
    constexpr uint64_t kStopPosition{GST_CLOCK_TIME_NONE};
    EXPECT_CALL(m_mediaPipelineMock, setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition))
        .WillOnce(Return(true));
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_segment(segment)));
    gst_segment_free(segment);

    for (int i = 0; i < 24; ++i)
    {
        GstBuffer *buffer = gst_buffer_new();
        rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT(audioSink), buffer);
    }

    std::thread t{[&]()
                  {
                      GstBuffer *buffer2 = gst_buffer_new();
                      EXPECT_EQ(GST_FLOW_OK, rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad,
                                                                        GST_OBJECT_CAST(audioSink), buffer2));
                  }};
    EXPECT_TRUE(t.joinable());
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    // Start handling samples
    constexpr int kNeedMediaDataReqId{0};
    constexpr int kNumOfSamples{1};
    EXPECT_CALL(m_mediaPipelineMock, addSegment(kNeedMediaDataReqId, _))
        .WillOnce(Return(firebolt::rialto::AddSegmentStatus::OK));
    EXPECT_CALL(m_mediaPipelineMock, haveData(firebolt::rialto::MediaSourceStatus::OK, kNeedMediaDataReqId))
        .WillOnce(Return(true));
    auto mediaPipelineClient = m_mediaPipelineClient.lock();
    ASSERT_TRUE(mediaPipelineClient);
    mediaPipelineClient->notifyNeedMediaData(kSourceId, kNumOfSamples, kNeedMediaDataReqId, nullptr);
    t.join();

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleNewSegment)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    GstSegment *segment{gst_segment_new()};
    gst_segment_init(segment, GST_FORMAT_TIME);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_segment(segment)));

    gst_segment_free(segment);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSetSourcePosition)
{
    constexpr guint64 kPosition{1234};
    constexpr bool kResetTime{false};
    constexpr bool kAppliedRate = 1.0;
    constexpr uint64_t kStopPosition{GST_CLOCK_TIME_NONE};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_CALL(m_mediaPipelineMock, setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition))
        .WillOnce(Return(true));

    GstSegment *segment{gst_segment_new()};
    gst_segment_init(segment, GST_FORMAT_TIME);
    gst_segment_do_seek(segment, 1.0, GST_FORMAT_TIME, GST_SEEK_FLAG_NONE, GST_SEEK_TYPE_SET, kPosition,
                        GST_SEEK_TYPE_SET, kStopPosition, nullptr);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_segment(segment)));

    gst_segment_free(segment);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldQuerySegmentAfterSetSourcePosition)
{
    constexpr guint64 kPosition{1234};
    constexpr bool kResetTime{false};
    constexpr double kAppliedRate{1.0};
    constexpr uint64_t kStopPosition{GST_CLOCK_TIME_NONE};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_CALL(m_mediaPipelineMock, setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition))
        .WillOnce(Return(true));

    GstSegment *segment{gst_segment_new()};
    gst_segment_init(segment, GST_FORMAT_TIME);
    gst_segment_do_seek(segment, kAppliedRate, GST_FORMAT_TIME, GST_SEEK_FLAG_NONE, GST_SEEK_TYPE_SET, kPosition,
                        GST_SEEK_TYPE_SET, kStopPosition, nullptr);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_segment(segment)));

    gst_segment_free(segment);

    GstQuery *query{gst_query_new_segment(GST_FORMAT_DEFAULT)};
    EXPECT_TRUE(gst_element_query(GST_ELEMENT_CAST(audioSink), query));

    gdouble rate{1.0};
    GstFormat format{GST_FORMAT_DEFAULT};
    gint64 startValue{0};
    gint64 stopValue{0};
    gst_query_parse_segment(query, &rate, &format, &startValue, &stopValue);
    EXPECT_EQ(kAppliedRate, rate);
    EXPECT_EQ(startValue, kPosition);
    EXPECT_EQ(format, GST_FORMAT_TIME);

    gst_query_unref(query);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSetSourcePositionWithResetTime)
{
    constexpr guint64 kPosition{1234};
    constexpr bool kResetTime{true};
    constexpr bool kAppliedRate = 1.0;
    constexpr uint64_t kStopPosition{GST_CLOCK_TIME_NONE};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_CALL(m_mediaPipelineMock, setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition))
        .WillOnce(Return(true));

    GstSegment *segment{gst_segment_new()};
    gst_segment_init(segment, GST_FORMAT_TIME);
    gst_segment_do_seek(segment, 1.0, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_SET, kPosition,
                        GST_SEEK_TYPE_SET, kStopPosition, nullptr);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_segment(segment)));

    gst_segment_free(segment);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSetSourcePositionWithNonDefaultAppliedRate)
{
    constexpr guint64 kPosition{1234};
    constexpr bool kResetTime{false};
    constexpr bool kAppliedRate = 5.0;
    constexpr uint64_t kStopPosition{GST_CLOCK_TIME_NONE};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_CALL(m_mediaPipelineMock, setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition))
        .WillOnce(Return(true));

    GstSegment *segment{gst_segment_new()};
    gst_segment_init(segment, GST_FORMAT_TIME);
    gst_segment_do_seek(segment, 1.0, GST_FORMAT_TIME, GST_SEEK_FLAG_NONE, GST_SEEK_TYPE_SET, kPosition,
                        GST_SEEK_TYPE_SET, kStopPosition, nullptr);
    segment->applied_rate = kAppliedRate;

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_segment(segment)));

    gst_segment_free(segment);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSetPlaybackRateWhenSegmentRateDiffersFromLastApplied)
{
    constexpr guint64 kPosition{1234};
    constexpr bool kResetTime{false};
    constexpr double kAppliedRate{1.0};
    constexpr double kSegmentRate{2.0};
    constexpr uint64_t kStopPosition{GST_CLOCK_TIME_NONE};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_CALL(m_mediaPipelineMock, setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition))
        .WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, setPlaybackRate(kSegmentRate)).WillOnce(Return(true));

    GstSegment *segment{gst_segment_new()};
    gst_segment_init(segment, GST_FORMAT_TIME);
    gst_segment_do_seek(segment, kSegmentRate, GST_FORMAT_TIME, GST_SEEK_FLAG_NONE, GST_SEEK_TYPE_SET, kPosition,
                        GST_SEEK_TYPE_SET, kStopPosition, nullptr);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_segment(segment)));

    gst_segment_free(segment);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldNotSetPlaybackRateWhenSegmentRateMatchesLastApplied)
{
    constexpr guint64 kPosition{1234};
    constexpr bool kResetTime{false};
    constexpr double kAppliedRate{1.0};
    constexpr double kSegmentRate{1.0}; // matches default m_lastPlaybackRate
    constexpr uint64_t kStopPosition{GST_CLOCK_TIME_NONE};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    // setSourcePosition is expected, but setPlaybackRate must NOT be called because the
    // segment rate equals the last applied playback rate. StrictMock will fail the test
    // if setPlaybackRate is invoked.
    EXPECT_CALL(m_mediaPipelineMock, setSourcePosition(kSourceId, kPosition, kResetTime, kAppliedRate, kStopPosition))
        .WillOnce(Return(true));

    GstSegment *segment{gst_segment_new()};
    gst_segment_init(segment, GST_FORMAT_TIME);
    gst_segment_do_seek(segment, kSegmentRate, GST_FORMAT_TIME, GST_SEEK_FLAG_NONE, GST_SEEK_TYPE_SET, kPosition,
                        GST_SEEK_TYPE_SET, kStopPosition, nullptr);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_segment(segment)));

    gst_segment_free(segment);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleEos)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), gst_event_new_eos()));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleCapsEvent)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    GstCaps *newCaps{gst_caps_new_simple("audio/x-eac3", "mpegversion", G_TYPE_INT, 2, "channels", G_TYPE_INT,
                                         kChannels, "rate", G_TYPE_INT, kRate, nullptr)};
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_caps(newCaps)));

    setNullState(pipeline, kSourceId);
    gst_caps_unref(newCaps);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleSinkMessage)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);
    GError *gError{g_error_new_literal(GST_STREAM_ERROR, 0, "Test error")};
    GstMessage *message{gst_message_new_error(GST_OBJECT_CAST(audioSink), gError, "test error")};

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_sink_message("test_eos", message)));

    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ERROR));

    setNullState(pipeline, kSourceId);
    g_error_free(gError);
    gst_message_unref(message);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleCustomDownstreamMessage)
{
    GstStructure *structure{
        gst_structure_new("custom-instant-rate-change", "rate", G_TYPE_DOUBLE, kPlaybackRate, nullptr)};

    TestContext textContext = createPipelineWithAudioSinkAndSetToPaused();
    EXPECT_CALL(m_mediaPipelineMock, setPlaybackRate(kPlaybackRate)).WillOnce(Return(true));
    EXPECT_TRUE(rialto_mse_base_sink_event(textContext.m_sink->priv->m_sinkPad, GST_OBJECT_CAST(textContext.m_sink),
                                           gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM, structure)));

    setNullState(textContext.m_pipeline, textContext.m_sourceId);
    gst_object_unref(textContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleCustomDownstreamMessageWithoutChangingPlaybackRateWhenBelowPaused)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstStructure *structure{
        gst_structure_new("custom-instant-rate-change", "rate", G_TYPE_DOUBLE, kPlaybackRate, nullptr)};

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM, structure)));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleFlushStart)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    // Sink should be in FLUSHING state
    GstBuffer *buffer{gst_buffer_new()};
    EXPECT_EQ(GST_FLOW_FLUSHING,
              rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleFlushStartWithEos)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), gst_event_new_eos()));

    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    setPlayingState(pipeline);
    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PLAYING);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    pipelineWillGoToPausedState(audioSink); // PLAYING -> PAUSED

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    // Sink should be in FLUSHING state
    GstBuffer *buffer{gst_buffer_new()};
    EXPECT_EQ(GST_FLOW_FLUSHING,
              rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleFlushStartWithEosWithoutClient)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), gst_event_new_eos()));

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleFlushStopBelowPausedState)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_stop(kResetTime)));

    // Sink should not be in FLUSHING state
    GstBuffer *buffer{gst_buffer_new()};
    EXPECT_NE(GST_FLOW_FLUSHING,
              rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleFlushStopWithoutAttachedSource)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    load(pipeline);
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_stop(kResetTime)));

    // Sink should not be in FLUSHING state
    GstBuffer *buffer{gst_buffer_new()};
    EXPECT_NE(GST_FLOW_FLUSHING,
              rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    setNullState(pipeline, kUnknownSourceId);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleFlushStop)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_CALL(m_mediaPipelineMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(true));

    std::mutex flushMutex;
    std::condition_variable flushCond;
    bool flushFlag{false};
    std::thread t{[&]()
                  {
                      std::unique_lock<std::mutex> lock{flushMutex};
                      flushCond.wait_for(lock, std::chrono::milliseconds{500}, [&]() { return flushFlag; });
                      auto mediaPipelineClient = m_mediaPipelineClient.lock();
                      ASSERT_TRUE(mediaPipelineClient);
                      mediaPipelineClient->notifySourceFlushed(kSourceId);
                      mediaPipelineClient.reset();
                  }};

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_stop(kResetTime)));

    // Sink should not be in FLUSHING state
    GstBuffer *buffer{gst_buffer_new()};
    EXPECT_NE(GST_FLOW_FLUSHING,
              rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    {
        std::unique_lock<std::mutex> lock{flushMutex};
        flushFlag = true;
        flushCond.notify_one();
    }

    t.join();

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleSecondFlushStopAfterFirstFlushStopIsCompleted)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_CALL(m_mediaPipelineMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(true));

    std::mutex flushMutex;
    std::condition_variable flushCond;
    bool flushFlag{false};
    std::thread t{[&]()
                  {
                      std::unique_lock<std::mutex> lock{flushMutex};
                      flushCond.wait_for(lock, std::chrono::milliseconds{500}, [&]() { return flushFlag; });
                  }};

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_stop(kResetTime)));

    {
        std::unique_lock<std::mutex> lock{flushMutex};
        flushFlag = true;
        flushCond.notify_one();
    }

    t.join();

    flushFlag = false;
    std::thread t2{[&]()
                   {
                       std::unique_lock<std::mutex> lock{flushMutex};
                       flushCond.wait_for(lock, std::chrono::milliseconds{500}, [&]() { return flushFlag; });

                       // Second flush will be called after first flush is completed
                       EXPECT_CALL(m_mediaPipelineMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(true));

                       auto mediaPipelineClient = m_mediaPipelineClient.lock();
                       ASSERT_TRUE(mediaPipelineClient);
                       mediaPipelineClient->notifySourceFlushed(kSourceId);
                       mediaPipelineClient.reset();
                   }};

    {
        std::unique_lock<std::mutex> lock{flushMutex};
        flushFlag = true;
        flushCond.notify_one();
    }
    // flush on IMediaPipeline should not be called yet...
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_stop(kResetTime)));

    t2.join();

    // Finish second flush
    auto mediaPipelineClient = m_mediaPipelineClient.lock();
    ASSERT_TRUE(mediaPipelineClient);
    mediaPipelineClient->notifySourceFlushed(kSourceId);
    mediaPipelineClient.reset();

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAttachSourceWithBufferCodecData)
{
    const std::vector<uint8_t> kCodecDataVec{1, 2, 3, 4};
    auto codecDataPtr{std::make_shared<firebolt::rialto::CodecData>()};
    codecDataPtr->data = kCodecDataVec;
    codecDataPtr->type = firebolt::rialto::CodecDataType::BUFFER;
    GstBuffer *codecDataBuf{gst_buffer_new_allocate(nullptr, kCodecDataVec.size(), nullptr)};
    gst_buffer_fill(codecDataBuf, 0, kCodecDataVec.data(), kCodecDataVec.size());

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);

    const firebolt::rialto::IMediaPipeline::MediaSourceAudio kExpectedSource{"audio/mp4",
                                                                             kHasDrm,
                                                                             kAudioConfig,
                                                                             firebolt::rialto::SegmentAlignment::UNDEFINED,
                                                                             firebolt::rialto::StreamFormat::UNDEFINED,
                                                                             codecDataPtr};
    const int32_t kSourceId{audioSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();
    GstCaps *caps{gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 4, "channels", G_TYPE_INT, kChannels,
                                      "rate", G_TYPE_INT, kRate, "codec_data", GST_TYPE_BUFFER, codecDataBuf, nullptr)};
    setCaps(audioSink, caps);

    setNullState(pipeline, kSourceId);

    gst_buffer_unref(codecDataBuf);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAttachSourceWithCodecDataString)
{
    const std::string kCodecDataStr{"abcd"};
    auto codecDataPtr{std::make_shared<firebolt::rialto::CodecData>()};
    codecDataPtr->data = std::vector<uint8_t>{kCodecDataStr.begin(), kCodecDataStr.end()};
    codecDataPtr->type = firebolt::rialto::CodecDataType::STRING;

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);

    const firebolt::rialto::IMediaPipeline::MediaSourceAudio kExpectedSource{"audio/mp4",
                                                                             kHasDrm,
                                                                             kAudioConfig,
                                                                             firebolt::rialto::SegmentAlignment::UNDEFINED,
                                                                             firebolt::rialto::StreamFormat::UNDEFINED,
                                                                             codecDataPtr};
    const int32_t kSourceId{audioSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();
    GstCaps *caps{gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 4, "channels", G_TYPE_INT, kChannels,
                                      "rate", G_TYPE_INT, kRate, "codec_data", G_TYPE_STRING, kCodecDataStr.c_str(),
                                      nullptr)};
    setCaps(audioSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAttachSourceWithRawStreamFormat)
{
    const std::string kStreamFormat{"raw"};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);

    const firebolt::rialto::IMediaPipeline::MediaSourceAudio kExpectedSource{"audio/mp4", kHasDrm, kAudioConfig,
                                                                             firebolt::rialto::SegmentAlignment::UNDEFINED,
                                                                             firebolt::rialto::StreamFormat::RAW};
    const int32_t kSourceId{audioSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();
    GstCaps *caps{gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 4, "channels", G_TYPE_INT, kChannels,
                                      "rate", G_TYPE_INT, kRate, "stream-format", G_TYPE_STRING, kStreamFormat.c_str(),
                                      nullptr)};
    setCaps(audioSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAttachSourceWithAvcStreamFormat)
{
    const std::string kStreamFormat{"avc"};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);

    const firebolt::rialto::IMediaPipeline::MediaSourceAudio kExpectedSource{"audio/mp4", kHasDrm, kAudioConfig,
                                                                             firebolt::rialto::SegmentAlignment::UNDEFINED,
                                                                             firebolt::rialto::StreamFormat::AVC};
    const int32_t kSourceId{audioSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();
    GstCaps *caps{gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 4, "channels", G_TYPE_INT, kChannels,
                                      "rate", G_TYPE_INT, kRate, "stream-format", G_TYPE_STRING, kStreamFormat.c_str(),
                                      nullptr)};
    setCaps(audioSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAttachSourceWithByteStreamStreamFormat)
{
    const std::string kStreamFormat{"byte-stream"};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);

    const firebolt::rialto::IMediaPipeline::MediaSourceAudio kExpectedSource{"audio/mp4", kHasDrm, kAudioConfig,
                                                                             firebolt::rialto::SegmentAlignment::UNDEFINED,
                                                                             firebolt::rialto::StreamFormat::BYTE_STREAM};
    const int32_t kSourceId{audioSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();
    GstCaps *caps{gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 4, "channels", G_TYPE_INT, kChannels,
                                      "rate", G_TYPE_INT, kRate, "stream-format", G_TYPE_STRING, kStreamFormat.c_str(),
                                      nullptr)};
    setCaps(audioSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAttachSourceWithHvcStreamFormat)
{
    const std::string kStreamFormat{"hvc1"};
    constexpr int32_t kWidth{1920};
    constexpr int32_t kHeight{1080};

    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);

    const firebolt::rialto::IMediaPipeline::MediaSourceVideo kExpectedSource{"video/h265",
                                                                             kHasDrm,
                                                                             kWidth,
                                                                             kHeight,
                                                                             firebolt::rialto::SegmentAlignment::UNDEFINED,
                                                                             firebolt::rialto::StreamFormat::HVC1};
    const int32_t kSourceId{videoSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();
    GstCaps *caps{gst_caps_new_simple("video/x-h265", "width", G_TYPE_INT, kWidth, "height", G_TYPE_INT, kHeight,
                                      "stream-format", G_TYPE_STRING, kStreamFormat.c_str(), nullptr)};
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAttachSourceWithHevStreamFormat)
{
    const std::string kStreamFormat{"hev1"};
    constexpr int32_t kWidth{1920};
    constexpr int32_t kHeight{1080};

    RialtoMSEBaseSink *videoSink = createVideoSink();
    GstElement *pipeline = createPipelineWithSink(videoSink);

    setPausedState(pipeline, videoSink);

    const firebolt::rialto::IMediaPipeline::MediaSourceVideo kExpectedSource{"video/h265",
                                                                             kHasDrm,
                                                                             kWidth,
                                                                             kHeight,
                                                                             firebolt::rialto::SegmentAlignment::UNDEFINED,
                                                                             firebolt::rialto::StreamFormat::HEV1};
    const int32_t kSourceId{videoSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();
    GstCaps *caps{gst_caps_new_simple("video/x-h265", "width", G_TYPE_INT, kWidth, "height", G_TYPE_INT, kHeight,
                                      "stream-format", G_TYPE_STRING, kStreamFormat.c_str(), nullptr)};
    setCaps(videoSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAttachSourceWithAuSegmentAlignment)
{
    const std::string kAlignment{"au"};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);

    const firebolt::rialto::IMediaPipeline::MediaSourceAudio kExpectedSource{"audio/mp4", kHasDrm, kAudioConfig,
                                                                             firebolt::rialto::SegmentAlignment::AU};
    const int32_t kSourceId{audioSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();
    GstCaps *caps{gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 4, "channels", G_TYPE_INT, kChannels,
                                      "rate", G_TYPE_INT, kRate, "alignment", G_TYPE_STRING, kAlignment.c_str(), nullptr)};
    setCaps(audioSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldAttachSourceWithNalSegmentAlignment)
{
    const std::string kAlignment{"nal"};

    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);

    const firebolt::rialto::IMediaPipeline::MediaSourceAudio kExpectedSource{"audio/mp4", kHasDrm, kAudioConfig,
                                                                             firebolt::rialto::SegmentAlignment::NAL};
    const int32_t kSourceId{audioSourceWillBeAttached(kExpectedSource)};
    allSourcesWillBeAttached();
    GstCaps *caps{gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 4, "channels", G_TYPE_INT, kChannels,
                                      "rate", G_TYPE_INT, kRate, "alignment", G_TYPE_STRING, kAlignment.c_str(), nullptr)};
    setCaps(audioSink, caps);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToHandleSendEventWhenNotInitialised)
{
    RialtoMSEBaseSink *audioSink = createAudioSinkWithoutDelegate();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(audioSink), kPlaybackRate, GST_FORMAT_TIME, GST_SEEK_FLAG_NONE,
                                  GST_SEEK_TYPE_NONE, kStart, GST_SEEK_TYPE_NONE, kStop));

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldPostDecryptError)
{
    TestContext testContext = createPipelineWithAudioSinkAndSetToPaused();

    EXPECT_FALSE(gst_element_seek(GST_ELEMENT_CAST(testContext.m_sink), kPlaybackRate, GST_FORMAT_TIME,
                                  GST_SEEK_FLAG_NONE, GST_SEEK_TYPE_NONE, kStart, GST_SEEK_TYPE_NONE, kStop));

    auto mediaPipelineClient = m_mediaPipelineClient.lock();
    ASSERT_TRUE(mediaPipelineClient);
    mediaPipelineClient->notifyPlaybackError(testContext.m_sourceId, firebolt::rialto::PlaybackError::DECRYPTION);
    mediaPipelineClient.reset();

    GstMessage *receivedMessage{getMessage(testContext.m_pipeline, GST_MESSAGE_ERROR)};
    ASSERT_NE(receivedMessage, nullptr);

    GError *err = nullptr;
    gchar *debug = nullptr;
    gst_message_parse_error(receivedMessage, &err, &debug);
    EXPECT_EQ(err->domain, GST_STREAM_ERROR);
    EXPECT_EQ(err->code, GST_STREAM_ERROR_DECRYPT);
    EXPECT_NE(err->message, nullptr);
    EXPECT_NE(debug, nullptr);

    g_free(debug);
    g_error_free(err);
    gst_message_unref(receivedMessage);
    setNullState(testContext.m_pipeline, testContext.m_sourceId);
    gst_object_unref(testContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToHandleEventWhenNotInitialised)
{
    RialtoMSEBaseSink *audioSink = createAudioSinkWithoutDelegate();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    EXPECT_FALSE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                            gst_event_new_flush_start()));

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, LostStateWhenTransitioningToPlaying)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    setPlayingState(pipeline);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    EXPECT_CALL(m_mediaPipelineMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(true));
    std::mutex flushMutex;
    std::condition_variable flushCond;
    bool flushFlag{false};
    std::thread t{[&]()
                  {
                      std::unique_lock<std::mutex> lock{flushMutex};
                      flushCond.wait_for(lock, std::chrono::milliseconds{500}, [&]() { return flushFlag; });
                      auto mediaPipelineClient = m_mediaPipelineClient.lock();
                      ASSERT_TRUE(mediaPipelineClient);
                      mediaPipelineClient->notifySourceFlushed(kSourceId);
                      mediaPipelineClient.reset();
                  }};

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_stop(kResetTime)));
    {
        std::unique_lock<std::mutex> lock{flushMutex};
        flushFlag = true;
        flushCond.notify_one();
    }
    t.join();

    audioSink->priv->m_delegate->handleStateChanged(firebolt::rialto::PlaybackState::PAUSED);
    audioSink->priv->m_delegate->handleStateChanged(firebolt::rialto::PlaybackState::PLAYING);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    pipelineWillGoToPausedState(audioSink); // PLAYING -> PAUSED
    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldPostGenericError)
{
    TestContext testContext = createPipelineWithAudioSinkAndSetToPaused();

    auto mediaPipelineClient = m_mediaPipelineClient.lock();
    ASSERT_TRUE(mediaPipelineClient);
    mediaPipelineClient->notifyPlaybackError(testContext.m_sourceId, firebolt::rialto::PlaybackError::UNKNOWN);
    mediaPipelineClient.reset();

    GstMessage *receivedMessage{getMessage(testContext.m_pipeline, GST_MESSAGE_ERROR)};
    ASSERT_NE(receivedMessage, nullptr);

    GError *err = nullptr;
    gchar *debug = nullptr;
    gst_message_parse_error(receivedMessage, &err, &debug);
    EXPECT_EQ(err->domain, GST_STREAM_ERROR);
    EXPECT_EQ(err->code, 0);
    EXPECT_NE(err->message, nullptr);
    EXPECT_NE(debug, nullptr);

    g_free(debug);
    g_error_free(err);
    gst_message_unref(receivedMessage);

    setNullState(testContext.m_pipeline, testContext.m_sourceId);
    gst_object_unref(testContext.m_pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToHandleStreamCollectionEvent)
{
    GstStreamCollection *streamCollection{gst_stream_collection_new("test_stream")};

    RialtoMSEBaseSink *audioSink{createAudioSink()};

    EXPECT_FALSE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                            gst_event_new_stream_collection(streamCollection)));
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
    gst_object_unref(streamCollection);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleStreamCollectionEventAllAttached)
{
    GstStreamCollection *streamCollection{gst_stream_collection_new("test_stream")};
    gst_stream_collection_add_stream(streamCollection,
                                     gst_stream_new("s_audio", nullptr, GST_STREAM_TYPE_AUDIO, GST_STREAM_FLAG_NONE));

    RialtoMSEBaseSink *audioSink{createAudioSink()};
    GstElement *pipeline{createPipelineWithSink(audioSink)};

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_stream_collection(streamCollection)));

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
    gst_object_unref(streamCollection);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleStreamCollectionEventNotAllAttached)
{
    GstStreamCollection *streamCollection{gst_stream_collection_new("test_stream")};
    gst_stream_collection_add_stream(streamCollection,
                                     gst_stream_new("s_audio", nullptr, GST_STREAM_TYPE_AUDIO, GST_STREAM_FLAG_NONE));
    gst_stream_collection_add_stream(streamCollection,
                                     gst_stream_new("s_video", nullptr, GST_STREAM_TYPE_VIDEO, GST_STREAM_FLAG_NONE));
    gst_stream_collection_add_stream(streamCollection,
                                     gst_stream_new("s_text", nullptr, GST_STREAM_TYPE_TEXT, GST_STREAM_FLAG_NONE));

    RialtoMSEBaseSink *audioSink{createAudioSink()};
    GstElement *pipeline{createPipelineWithSink(audioSink)};

    load(pipeline);
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_stream_collection(streamCollection)));
    setNullState(pipeline, kUnknownSourceId);
    gst_object_unref(pipeline);
    gst_object_unref(streamCollection);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleGstContextStreamsInfoAllAttached)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    GstElement *pipeline = gst_pipeline_new("test-pipeline");
    gst_bin_add(GST_BIN(pipeline), GST_ELEMENT_CAST(audioSink));

    GstContext *context = gst_context_new("streams-info", false);
    GstStructure *contextStructure = gst_context_writable_structure(context);
    gst_structure_set(contextStructure, "video-streams", G_TYPE_UINT, 0x0u, "audio-streams", G_TYPE_UINT, 0x1u,
                      "text-streams", G_TYPE_UINT, 0x0u, nullptr);
    gst_element_set_context(GST_ELEMENT(pipeline), context);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_context_unref(context);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldSetEnableLiveLatencyProperty)
{
    constexpr bool kEnableLiveLatency{true};
    constexpr firebolt::rialto::MediaType kMediaType{firebolt::rialto::MediaType::MSE};
    const std::string kMimeType{};
    const std::string kUrl{"mse://1"};

    RialtoMSEBaseSink *audioSink = createAudioSink();

    GstElement *pipeline = gst_pipeline_new("test-pipeline");
    gst_bin_add(GST_BIN(pipeline), GST_ELEMENT_CAST(audioSink));

    GstContext *context = gst_context_new("streams-info", false);
    GstStructure *contextStructure = gst_context_writable_structure(context);
    gst_structure_set(contextStructure, "video-streams", G_TYPE_UINT, 0x0u, "audio-streams", G_TYPE_UINT, 0x1u,
                      "text-streams", G_TYPE_UINT, 0x0u, "enable-live-latency", G_TYPE_BOOLEAN, kEnableLiveLatency,
                      nullptr);
    gst_element_set_context(GST_ELEMENT(pipeline), context);

    EXPECT_CALL(m_mediaPipelineMock, load(kMediaType, kMimeType, kUrl, kEnableLiveLatency)).WillOnce(Return(true));
    EXPECT_CALL(*m_mediaPipelineFactoryMock, createMediaPipeline(_, _)).WillOnce(Return(ByMove(std::move(m_mediaPipeline))));
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));

    setNullState(pipeline, kUnknownSourceId);
    gst_context_unref(context);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleDefaultStreamSetting)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    RialtoMSEBaseSink *videoSink = createVideoSink();

    GstElement *pipeline = gst_pipeline_new("test-pipeline");
    gst_bin_add(GST_BIN(pipeline), GST_ELEMENT_CAST(audioSink));
    gst_bin_add(GST_BIN(pipeline), GST_ELEMENT_CAST(videoSink));

    setPausedState(pipeline, audioSink);
    const int32_t kAudioSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    const int32_t kVideoSourceId{videoSourceWillBeAttached(createVideoMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *audioCaps{createAudioCaps()};
    GstCaps *videoCaps{createVideoCaps()};
    setCaps(audioSink, audioCaps);
    setCaps(videoSink, videoCaps);

    EXPECT_CALL(m_mediaPipelineMock, removeSource(kAudioSourceId)).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, removeSource(kVideoSourceId)).WillOnce(Return(true));
    EXPECT_CALL(m_mediaPipelineMock, stop()).WillOnce(Return(true));
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_caps_unref(audioCaps);
    gst_caps_unref(videoCaps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleGstContextStreamsInfoNotAllAttached)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    GstElement *pipeline = gst_pipeline_new("test-pipeline");
    gst_bin_add(GST_BIN(pipeline), GST_ELEMENT_CAST(audioSink));

    GstContext *context = gst_context_new("streams-info", false);
    GstStructure *contextStructure = gst_context_writable_structure(context);
    gst_structure_set(contextStructure, "video-streams", G_TYPE_UINT, 0x1u, "audio-streams", G_TYPE_UINT, 0x1u,
                      "text-streams", G_TYPE_UINT, 0x1u, nullptr);
    gst_element_set_context(GST_ELEMENT(pipeline), context);

    load(pipeline);
    EXPECT_EQ(GST_STATE_CHANGE_ASYNC, gst_element_set_state(pipeline, GST_STATE_PAUSED));

    setNullState(pipeline, kUnknownSourceId);
    gst_context_unref(context);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldHandleGstContextStreamsInfoStreamsNumberToBig)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    GstElement *pipeline = gst_pipeline_new("test-pipeline");
    gst_bin_add(GST_BIN(pipeline), GST_ELEMENT_CAST(audioSink));

    GstContext *context = gst_context_new("streams-info", false);
    GstStructure *contextStructure = gst_context_writable_structure(context);
    gst_structure_set(contextStructure, "video-streams", G_TYPE_UINT, 0xffffffff, "audio-streams", G_TYPE_UINT, 0x1u,
                      "text-streams", G_TYPE_UINT, 0x1u, nullptr);
    gst_element_set_context(GST_ELEMENT(pipeline), context);

    load(pipeline);
    EXPECT_EQ(GST_STATE_CHANGE_FAILURE, gst_element_set_state(pipeline, GST_STATE_PAUSED));

    EXPECT_CALL(m_mediaPipelineMock, stop()).WillOnce(Return(true));
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_context_unref(context);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToPullBufferWhenNotInitialised)
{
    RialtoMSEBaseSink *audioSink = createAudioSinkWithoutDelegate();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    EXPECT_FALSE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                            gst_event_new_flush_start()));

    GstBuffer *buffer{gst_buffer_new()};
    EXPECT_EQ(GST_FLOW_ERROR, rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldNotPullBufferWhenServerFlushIsOngoing)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    // Set flushing
    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_start()));

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();

    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    sendPlaybackStateNotification(audioSink, firebolt::rialto::PlaybackState::PAUSED);
    EXPECT_TRUE(waitForMessage(pipeline, GST_MESSAGE_ASYNC_DONE));

    EXPECT_CALL(m_mediaPipelineMock, flush(kSourceId, kResetTime, _)).WillOnce(Return(true));

    EXPECT_TRUE(rialto_mse_base_sink_event(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink),
                                           gst_event_new_flush_stop(kResetTime)));

    // Sink should not be in FLUSHING state
    GstBuffer *buffer{gst_buffer_new()};
    EXPECT_NE(GST_FLOW_FLUSHING,
              rialto_mse_base_sink_chain(audioSink->priv->m_sinkPad, GST_OBJECT_CAST(audioSink), buffer));

    std::mutex mtx;
    std::condition_variable cv;
    bool haveDataFlag{false};

    constexpr int kNeedMediaDataReqId{0};
    constexpr int kNumOfSamples{1};
    EXPECT_CALL(m_mediaPipelineMock,
                haveData(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, kNeedMediaDataReqId))
        .WillOnce(Invoke(
            [&](firebolt::rialto::MediaSourceStatus, int32_t)
            {
                std::unique_lock<std::mutex> lock{mtx};
                haveDataFlag = true;
                cv.notify_one();
                return true;
            }));
    auto mediaPipelineClient = m_mediaPipelineClient.lock();
    ASSERT_TRUE(mediaPipelineClient);
    mediaPipelineClient->notifyNeedMediaData(kSourceId, kNumOfSamples, kNeedMediaDataReqId, nullptr);

    std::unique_lock<std::mutex> lock{mtx};
    cv.wait_for(lock, std::chrono::milliseconds{500}, [&]() { return haveDataFlag; });
    EXPECT_TRUE(haveDataFlag);

    setNullState(pipeline, kSourceId);

    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToQueryDurationWhenPipelineIsBelowPaused)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    gint64 duration{0};
    EXPECT_FALSE(gst_element_query_duration(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &duration));
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToQueryDuration)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    gint64 duration{0};
    EXPECT_CALL(m_mediaPipelineMock, getDuration(_)).WillOnce(Return(false));
    EXPECT_FALSE(gst_element_query_duration(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &duration));

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldQueryDuration)
{
    constexpr gint64 kDuration{1234};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    gint64 duration{0};
    EXPECT_CALL(m_mediaPipelineMock, getDuration(_)).WillOnce(DoAll(SetArgReferee<0>(kDuration), Return(true)));
    EXPECT_TRUE(gst_element_query_duration(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &duration));
    EXPECT_EQ(duration, kDuration);

    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToQueryDurationWhenFormatIsNotTime)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    UpstreamQueryStub stub;
    stub.answerDuration = true;
    stub.durationFormat = GST_FORMAT_BYTES;
    stub.duration = 1000;
    GstPad *upstreamPad{linkUpstreamStubPad(audioSink, &stub)};

    gint64 duration{0};
    EXPECT_FALSE(gst_element_query_duration(GST_ELEMENT_CAST(audioSink), GST_FORMAT_BYTES, &duration));

    unlinkUpstreamStubPad(audioSink, upstreamPad);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldQueryDurationFromUpstreamWhenUpstreamProvidesDuration)
{
    constexpr gint64 kUpstreamDuration{3717183000000};
    RialtoMSEBaseSink *audioSink = createAudioSink();

    UpstreamQueryStub stub;
    stub.answerDuration = true;
    stub.durationFormat = GST_FORMAT_TIME;
    stub.duration = kUpstreamDuration;
    GstPad *upstreamPad{linkUpstreamStubPad(audioSink, &stub)};

    gint64 duration{0};
    EXPECT_TRUE(gst_element_query_duration(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &duration));
    EXPECT_EQ(duration, kUpstreamDuration);

    unlinkUpstreamStubPad(audioSink, upstreamPad);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldNotConsultServerDurationWhenUpstreamProvidesDuration)
{
    constexpr gint64 kUpstreamDuration{3717183000000};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    UpstreamQueryStub stub;
    stub.answerDuration = true;
    stub.durationFormat = GST_FORMAT_TIME;
    stub.duration = kUpstreamDuration;
    GstPad *upstreamPad{linkUpstreamStubPad(audioSink, &stub)};

    gint64 duration{0};
    EXPECT_TRUE(gst_element_query_duration(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &duration));
    EXPECT_EQ(duration, kUpstreamDuration);

    unlinkUpstreamStubPad(audioSink, upstreamPad);
    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFallBackToServerDurationWhenUpstreamDurationNotPositive)
{
    constexpr gint64 kServerDuration{5000};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    UpstreamQueryStub stub;
    stub.answerDuration = true;
    stub.durationFormat = GST_FORMAT_TIME;
    stub.duration = 0;
    GstPad *upstreamPad{linkUpstreamStubPad(audioSink, &stub)};

    gint64 duration{0};
    EXPECT_CALL(m_mediaPipelineMock, getDuration(_)).WillOnce(DoAll(SetArgReferee<0>(kServerDuration), Return(true)));
    EXPECT_TRUE(gst_element_query_duration(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &duration));
    EXPECT_EQ(duration, kServerDuration);

    unlinkUpstreamStubPad(audioSink, upstreamPad);
    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFallBackToServerDurationWhenUpstreamDeclinesDurationQuery)
{
    constexpr gint64 kServerDuration{6000};
    RialtoMSEBaseSink *audioSink = createAudioSink();
    GstElement *pipeline = createPipelineWithSink(audioSink);

    setPausedState(pipeline, audioSink);
    const int32_t kSourceId{audioSourceWillBeAttached(createAudioMediaSource())};
    allSourcesWillBeAttached();
    GstCaps *caps{createAudioCaps()};
    setCaps(audioSink, caps);

    UpstreamQueryStub stub;
    stub.answerDuration = false;
    GstPad *upstreamPad{linkUpstreamStubPad(audioSink, &stub)};

    gint64 duration{0};
    EXPECT_CALL(m_mediaPipelineMock, getDuration(_)).WillOnce(DoAll(SetArgReferee<0>(kServerDuration), Return(true)));
    EXPECT_TRUE(gst_element_query_duration(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &duration));
    EXPECT_EQ(duration, kServerDuration);

    unlinkUpstreamStubPad(audioSink, upstreamPad);
    setNullState(pipeline, kSourceId);
    gst_caps_unref(caps);
    gst_object_unref(pipeline);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldFailToQueryDurationWhenUpstreamDurationNotPositiveAndNoClient)
{
    RialtoMSEBaseSink *audioSink = createAudioSink();

    UpstreamQueryStub stub;
    stub.answerDuration = true;
    stub.durationFormat = GST_FORMAT_TIME;
    stub.duration = -1;
    GstPad *upstreamPad{linkUpstreamStubPad(audioSink, &stub)};

    gint64 duration{0};
    EXPECT_FALSE(gst_element_query_duration(GST_ELEMENT_CAST(audioSink), GST_FORMAT_TIME, &duration));

    unlinkUpstreamStubPad(audioSink, upstreamPad);
    gst_element_set_state(GST_ELEMENT_CAST(audioSink), GST_STATE_NULL);
    gst_object_unref(audioSink);
}

TEST_F(GstreamerMseBaseSinkTests, ShouldQueuePropertyWithoutDelegate)
{
    constexpr int32_t kStreamsNumber{2};
    RialtoMSEBaseSink *audioSink = createAudioSinkWithoutDelegate();
    g_object_set(audioSink, "streams-number", kStreamsNumber - 1, nullptr);
    g_object_set(audioSink, "streams-number", kStreamsNumber, nullptr);
    gint streamsNumber{0};
    g_object_get(audioSink, "streams-number", &streamsNumber, nullptr);
    EXPECT_EQ(streamsNumber, kStreamsNumber);
    gst_object_unref(audioSink);
}