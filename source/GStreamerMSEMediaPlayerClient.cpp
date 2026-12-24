/*
 * Copyright (C) 2022 Sky UK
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
#include "Constants.h"
#include "GStreamerMSEUtils.h"
#include "GstreamerCatLog.h"
#include "RialtoGStreamerMSEAudioSink.h"
#include "RialtoGStreamerMSEBaseSink.h"
#include "RialtoGStreamerMSEBaseSinkPrivate.h"
#include "RialtoGStreamerMSEVideoSink.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <inttypes.h>
#include <thread>

#define GST_CAT_DEFAULT rialtoGStreamerCat
namespace
{
// The start time of segment might differ from the first sample which is injected.
// That difference should not be bigger than 1 video / audio frame.
// 1 second is probably erring on the side of caution, but should not have side effect.
const int64_t segmentStartMaximumDiff = 1000000000;
const int32_t UNKNOWN_STREAMS_NUMBER = -1;
} // namespace

namespace
{
const char *toString(const firebolt::rialto::PlaybackError &error)
{
    switch (error)
    {
    case firebolt::rialto::PlaybackError::DECRYPTION:
        return "DECRYPTION";
    case firebolt::rialto::PlaybackError::OUTPUT_PROTECTION:
        return "OUTPUT_PROTECTION";
    case firebolt::rialto::PlaybackError::UNKNOWN:
        return "UNKNOWN";
    }
    return "UNKNOWN";
}
const char *toString(const firebolt::rialto::MediaSourceType &src)
{
    switch (src)
    {
    case firebolt::rialto::MediaSourceType::AUDIO:
        return "AUDIO";
    case firebolt::rialto::MediaSourceType::VIDEO:
        return "VIDEO";
    case firebolt::rialto::MediaSourceType::SUBTITLE:
        return "SUBTITLE";
    case firebolt::rialto::MediaSourceType::UNKNOWN:
        return "UNKNOWN";
    }
    return "UNKNOWN";
}

bool postHdcpProtectionFailure(RialtoMSEBaseSink *rialtoSink)
{
    // Hold a reference while posting: a synchronous bus handler may detach the source and release the sink
    std::unique_ptr<RialtoMSEBaseSink, decltype(&gst_object_unref)> sinkRef{static_cast<RialtoMSEBaseSink *>(
                                                                                gst_object_ref(rialtoSink)),
                                                                            &gst_object_unref};
    (void)sinkRef;
    // Same message (name and fields) as posted before, so existing applications (AAMP) are unaffected
    GstStructure *hdcpMsg = gst_structure_new("HDCPProtectionFailure", "message", G_TYPE_STRING,
                                              "HDCP Output Protection Error", "error", G_TYPE_STRING,
                                              toString(firebolt::rialto::PlaybackError::OUTPUT_PROTECTION), nullptr);
    GstMessage *message = gst_message_new_application(GST_OBJECT_CAST(rialtoSink), hdcpMsg);
    const bool kResult = gst_element_post_message(GST_ELEMENT_CAST(rialtoSink), message);
    if (!kResult)
    {
        GST_WARNING_OBJECT(rialtoSink, "Failed to post HDCPProtectionFailure application message");
    }
    return kResult;
}

bool isOutputProtectionReported(const std::shared_ptr<IPullModePlaybackDelegate> &delegate)
{
    GValue value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_BOOLEAN);
    g_value_set_boolean(&value, FALSE);
    delegate->getProperty(IPlaybackDelegate::Property::ReportOutputProtection, &value);
    const bool kResult = g_value_get_boolean(&value) != FALSE;
    g_value_unset(&value);
    return kResult;
}

bool isValidMetricPhase(const firebolt::rialto::MetricPhase phase)
{
    switch (phase)
    {
    case firebolt::rialto::MetricPhase::OCCURRENCE:
    case firebolt::rialto::MetricPhase::EPISODE_STARTED:
    case firebolt::rialto::MetricPhase::EPISODE_RESOLVED:
        return true;
    }
    return false;
}
} // namespace
GStreamerMSEMediaPlayerClient::GStreamerMSEMediaPlayerClient(
    const std::shared_ptr<IMessageQueueFactory> &messageQueueFactory,
    const std::shared_ptr<firebolt::rialto::client::MediaPlayerClientBackendInterface> &MediaPlayerClientBackend,
    const uint32_t maxVideoWidth, const uint32_t maxVideoHeight, bool isLive, const char *videoParkDisableFile)
    : m_backendQueue{messageQueueFactory->createMessageQueue()}, m_messageQueueFactory{messageQueueFactory},
      m_clientBackend(MediaPlayerClientBackend), m_position(0), m_duration(0),
      m_subscribedMetricTypes{static_cast<uint32_t>(firebolt::rialto::MetricType::VIDEO_FRAME_DROP),
                              static_cast<uint32_t>(firebolt::rialto::MetricType::AUDIO_FRAME_DROP),
                              static_cast<uint32_t>(firebolt::rialto::MetricType::VIDEO_FRAME_REPEAT),
                              static_cast<uint32_t>(firebolt::rialto::MetricType::AUDIO_GAP),
                              static_cast<uint32_t>(firebolt::rialto::MetricType::VIDEO_DECODE_ERROR),
                              static_cast<uint32_t>(firebolt::rialto::MetricType::AUDIO_DECODE_ERROR),
                              static_cast<uint32_t>(firebolt::rialto::MetricType::BUFFER_UNDERFLOW)},
      m_audioStreams{UNKNOWN_STREAMS_NUMBER}, m_videoStreams{UNKNOWN_STREAMS_NUMBER},
      m_subtitleStreams{UNKNOWN_STREAMS_NUMBER}, m_videoRectangle{0, 0, 1920, 1080}, m_streamingStopped(false),
      m_maxWidth(maxVideoWidth == 0 ? DEFAULT_MAX_VIDEO_WIDTH : maxVideoWidth),
      m_maxHeight(maxVideoHeight == 0 ? DEFAULT_MAX_VIDEO_HEIGHT : maxVideoHeight), m_isLive{isLive},
      m_videoParkDisableFile{videoParkDisableFile}
{
    m_backendQueue->start();
}

GStreamerMSEMediaPlayerClient::~GStreamerMSEMediaPlayerClient()
{
    stopStreaming();
}

void GStreamerMSEMediaPlayerClient::stopStreaming()
{
    if (!m_streamingStopped)
    {
        m_stoppingParkedRequests = true;
        m_backendQueue->stop();

        for (auto &source : m_attachedSources)
        {
            source.second.m_requestPark.cancel(*source.second.m_delegate);
            source.second.m_bufferPuller->stop();
        }

        m_streamingStopped = true;
    }
}

// Deletes client backend -> this deletes mediapipeline object
void GStreamerMSEMediaPlayerClient::destroyClientBackend()
{
    m_clientBackend.reset();
}

void GStreamerMSEMediaPlayerClient::notifyDuration(int64_t duration)
{
    m_backendQueue->postMessage(std::make_shared<SetDurationMessage>(duration, m_duration));
}

void GStreamerMSEMediaPlayerClient::notifyPosition(int64_t position)
{
    m_backendQueue->postMessage(std::make_shared<SetPositionMessage>(position, m_attachedSources));
}

void GStreamerMSEMediaPlayerClient::notifyNativeSize(uint32_t width, uint32_t height, double aspect) {}

void GStreamerMSEMediaPlayerClient::notifyNetworkState(firebolt::rialto::NetworkState state) {}

void GStreamerMSEMediaPlayerClient::notifyPlaybackState(firebolt::rialto::PlaybackState state)
{
    m_backendQueue->postMessage(std::make_shared<PlaybackStateMessage>(state, this));
}

void GStreamerMSEMediaPlayerClient::notifyVideoData(bool hasData)
{
    // Temporarily used by Rialto server to report that output protection is restored
    if (hasData)
    {
        m_backendQueue->postMessage(
            std::make_shared<OutputRestrictionClearedMessage>(firebolt::rialto::MediaSourceType::VIDEO, this));
    }
}

void GStreamerMSEMediaPlayerClient::notifyAudioData(bool hasData)
{
    // Temporarily used by Rialto server to report that output protection is restored
    if (hasData)
    {
        m_backendQueue->postMessage(
            std::make_shared<OutputRestrictionClearedMessage>(firebolt::rialto::MediaSourceType::AUDIO, this));
    }
}

void GStreamerMSEMediaPlayerClient::notifyNeedMediaData(
    int32_t sourceId, size_t frameCount, uint32_t needDataRequestId,
    const std::shared_ptr<firebolt::rialto::MediaPlayerShmInfo> & /*shmInfo*/)
{
    m_backendQueue->postMessage(std::make_shared<NeedDataMessage>(sourceId, frameCount, needDataRequestId, this));

    return;
}

void GStreamerMSEMediaPlayerClient::notifyCancelNeedMediaData(int sourceId)
{
    m_backendQueue->scheduleInEventLoop(
        [this, sourceId]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt != m_attachedSources.end())
                sourceIt->second.m_requestPark.cancel(*sourceIt->second.m_delegate);
        });
}

void GStreamerMSEMediaPlayerClient::notifyQos(int32_t sourceId, const firebolt::rialto::QosInfo &qosInfo)
{
    m_backendQueue->postMessage(std::make_shared<QosMessage>(sourceId, qosInfo, this));
}

void GStreamerMSEMediaPlayerClient::notifyBufferUnderflow(int32_t sourceId)
{
    m_backendQueue->postMessage(std::make_shared<BufferUnderflowMessage>(sourceId, this));
}

void GStreamerMSEMediaPlayerClient::notifyFirstFrameReceived(int32_t sourceId)
{
    m_backendQueue->postMessage(std::make_shared<FirstFrameReceivedMessage>(sourceId, this));
}

void GStreamerMSEMediaPlayerClient::notifyPlaybackError(int32_t sourceId, firebolt::rialto::PlaybackError error)
{
    m_backendQueue->postMessage(std::make_shared<PlaybackErrorMessage>(sourceId, error, this));
}

void GStreamerMSEMediaPlayerClient::notifySourceFlushed(int32_t sourceId)
{
    m_backendQueue->postMessage(std::make_shared<SourceFlushedMessage>(sourceId, this));
}

void GStreamerMSEMediaPlayerClient::notifyMetric(const firebolt::rialto::MetricEvent &metric)
{
    if (!isValidMetricPhase(metric.phase))
    {
        GST_WARNING("Dropping metric event with invalid observation-kind=%u for sourceId=%d",
                    static_cast<uint32_t>(metric.phase), metric.sourceId);
        return;
    }

    m_backendQueue->scheduleInEventLoop([this, metric]() { onMetricEvent(metric.sourceId, metric); });
}

void GStreamerMSEMediaPlayerClient::notifyPlaybackInfo(const firebolt::rialto::PlaybackInfo &playbackInfo)
{
    if (m_flushAndDataSynchronizer.isAnySourceFlushing())
    {
        GST_WARNING("Not updating playback info, because flush is ongoing");
        return;
    }
    std::unique_lock lock{m_playbackInfoMutex};
    m_playbackInfo = playbackInfo;
}

int64_t GStreamerMSEMediaPlayerClient::getPosition(int32_t sourceId)
{
    std::unique_lock lock{m_playbackInfoMutex};
    return m_playbackInfo.currentPosition;
}

bool GStreamerMSEMediaPlayerClient::getDuration(int64_t &duration)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->getDuration(duration); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::setImmediateOutput(int32_t sourceId, bool immediateOutput)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->setImmediateOutput(sourceId, immediateOutput); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::setReportDecodeErrors(int32_t sourceId, bool reportDecodeErrors)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]()
                                    { status = m_clientBackend->setReportDecodeErrors(sourceId, reportDecodeErrors); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::getImmediateOutput(int32_t sourceId, bool &immediateOutput)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->getImmediateOutput(sourceId, immediateOutput); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::getQueuedFrames(int32_t sourceId, uint32_t &queuedFrames)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->getQueuedFrames(sourceId, queuedFrames); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::getStats(int32_t sourceId, uint64_t &renderedFrames, uint64_t &droppedFrames)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]()
                                    { status = m_clientBackend->getStats(sourceId, renderedFrames, droppedFrames); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::getFrameCounters(int32_t sourceId, firebolt::rialto::VideoFrameCounters &out) const
{
    FrameCounters counters{};
    if (!getFrameCounters(sourceId, counters))
    {
        return false;
    }

    out.size = sizeof(firebolt::rialto::VideoFrameCounters);
    out.renderedFrames = counters.renderedFrames;
    out.droppedFrames = counters.droppedFrames;
    out.corruptedFrames = counters.corruptedFrames;
    return true;
}

bool GStreamerMSEMediaPlayerClient::getFrameCounters(int32_t sourceId, FrameCounters &out) const
{
    if (!m_clientBackend)
    {
        GST_WARNING("Frame counter query rejected for sourceId=%d: client backend is not available", sourceId);
        return false;
    }

    uint64_t renderedFrames{0};
    uint64_t droppedFrames{0};
    uint64_t corruptedFrames{0};
    bool status{false};
    m_backendQueue->callInEventLoop(
        [&]() { status = m_clientBackend->getFrameCounters(sourceId, renderedFrames, droppedFrames, corruptedFrames); });
    if (!status)
    {
        GST_WARNING("Frame counter query failed for sourceId=%d", sourceId);
        return false;
    }

    out.renderedFrames = renderedFrames;
    out.droppedFrames = droppedFrames;
    out.corruptedFrames = corruptedFrames;

    std::lock_guard<std::mutex> lock{m_frameCountersMutex};
    m_lastCounters[sourceId] =
        firebolt::rialto::VideoFrameCounters{static_cast<uint32_t>(sizeof(firebolt::rialto::VideoFrameCounters)),
                                             renderedFrames, droppedFrames, corruptedFrames};

    return true;
}

bool GStreamerMSEMediaPlayerClient::setMetricSubscription(guint flags)
{
    if (!m_clientBackend)
    {
        GST_WARNING("Cannot set metric subscription: client backend is not available");
        return false;
    }

    const std::vector<firebolt::rialto::MetricType> types{get_metric_types_from_flags(flags)};

    // Serialized so that the server and the stored flags always reflect the same request
    std::lock_guard<std::mutex> setLock{m_metricSubscriptionSetMutex};

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->setMetricSubscription(types); });

    if (!status)
    {
        GST_WARNING("Failed to set metric subscription on server");
        return false;
    }

    {
        std::lock_guard<std::mutex> lock{m_metricSubscriptionMutex};
        m_subscribedMetricTypes.clear();
        for (const auto &type : types)
        {
            m_subscribedMetricTypes.insert(static_cast<uint32_t>(type));
        }
    }
    m_metricSubscriptionFlags = flags;

    GST_DEBUG("Metric subscription updated with %zu types", types.size());
    return true;
}

guint GStreamerMSEMediaPlayerClient::getMetricSubscriptionFlags()
{
    std::lock_guard<std::mutex> setLock{m_metricSubscriptionSetMutex};
    return m_metricSubscriptionFlags;
}

void GStreamerMSEMediaPlayerClient::postMetricEventOnBus(int32_t sourceId, const firebolt::rialto::MetricEvent &event)
{
    const auto sourceIt = m_attachedSources.find(sourceId);
    if (sourceIt == m_attachedSources.end())
    {
        GST_WARNING("Metric event for unknown sourceId=%d cannot be forwarded to the app bus", sourceId);
        return;
    }

    {
        std::lock_guard<std::mutex> lock{m_metricSubscriptionMutex};
        if (m_subscribedMetricTypes.empty() ||
            m_subscribedMetricTypes.find(static_cast<uint32_t>(event.type)) == m_subscribedMetricTypes.end())
        {
            return;
        }
    }

    const guint metricType = static_cast<guint>(event.type);

    GstStructure *metricStructure = gst_structure_new("media-pipeline-metric", "metric", G_TYPE_UINT, metricType,
                                                      "observation-kind", G_TYPE_UINT, static_cast<guint>(event.phase),
                                                      "source-id", G_TYPE_UINT, static_cast<guint>(sourceId), nullptr);

    if (!metricStructure)
    {
        GST_WARNING("Failed to create media-pipeline-metric message for sourceId=%d", sourceId);
        return;
    }

    if (event.presentationTimeStampNs.has_value())
    {
        gst_structure_set(metricStructure, "pts-ns", G_TYPE_INT64,
                          static_cast<gint64>(event.presentationTimeStampNs.value()), nullptr);
    }

    if (event.count.has_value())
    {
        gst_structure_set(metricStructure, "count", G_TYPE_UINT64, event.count.value(), nullptr);
    }

    if (event.durationNs.has_value())
    {
        gst_structure_set(metricStructure, "duration-ns", G_TYPE_UINT64, event.durationNs.value(), nullptr);
    }

    gst_structure_set(metricStructure, "observed-at-monotonic-ns", G_TYPE_UINT64, event.observedAtMonotonicNs,
                      "observed-at-unix-ns", G_TYPE_INT64, event.observedAtUnixNs, nullptr);

    GstMessage *metricMessage =
        gst_message_new_application(GST_OBJECT_CAST(sourceIt->second.m_rialtoSink), metricStructure);
    if (!metricMessage)
    {
        GST_WARNING("Failed to create media-pipeline-metric message for sourceId=%d", sourceId);
        return;
    }

    if (!gst_element_post_message(GST_ELEMENT_CAST(sourceIt->second.m_rialtoSink), metricMessage))
    {
        GST_WARNING("Failed to post media-pipeline-metric message for sourceId=%d", sourceId);
        return;
    }
}

void GStreamerMSEMediaPlayerClient::onMetricEvent(int32_t sourceId, const firebolt::rialto::MetricEvent &event)
{
    postMetricEventOnBus(sourceId, event);
}

bool GStreamerMSEMediaPlayerClient::createBackend()
{
    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            if (!m_clientBackend)
            {
                GST_ERROR("Client backend is NULL");
                result = false;
                return;
            }
            m_clientBackend->createMediaPlayerBackend(shared_from_this(), m_maxWidth, m_maxHeight);

            if (m_clientBackend->isMediaPlayerBackendCreated())
            {
                std::string utf8url = "mse://1";
                firebolt::rialto::MediaType mediaType = firebolt::rialto::MediaType::MSE;
                if (!m_clientBackend->load(mediaType, "", utf8url, m_isLive))
                {
                    GST_ERROR("Could not load RialtoClient");
                    return;
                }
                result = true;
            }
            else
            {
                GST_ERROR("Media player backend could not be created");
            }
        });

    return result;
}

StateChangeResult GStreamerMSEMediaPlayerClient::play(int32_t sourceId)
{
    StateChangeResult result = StateChangeResult::NOT_ATTACHED;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                GST_ERROR("Cannot play - there's no attached source with id %d", sourceId);
                result = StateChangeResult::NOT_ATTACHED;
                return;
            }

            if (m_clientState != ClientState::AWAITING_PAUSED &&
                (m_serverPlaybackState == firebolt::rialto::PlaybackState::PLAYING ||
                 (m_serverPlaybackState == firebolt::rialto::PlaybackState::END_OF_STREAM && wasPlayingBeforeEos)))
            {
                GST_INFO("Server is already playing");
                sourceIt->second.m_state = ClientState::PLAYING;

                if (checkIfAllAttachedSourcesInStates({ClientState::PLAYING}))
                {
                    m_clientState = ClientState::PLAYING;
                }

                result = StateChangeResult::SUCCESS_SYNC;
                return;
            }

            sourceIt->second.m_state = ClientState::AWAITING_PLAYING;

            if (m_clientState == ClientState::PAUSED)
            {
                // If one source is AWAITING_PLAYING, the other source can still be PLAYING.
                // This happends when we are switching out audio.
                if (checkIfAllAttachedSourcesInStates({ClientState::AWAITING_PLAYING, ClientState::PLAYING}))
                {
                    GST_INFO("Sending play command");
                    bool async{true};
                    m_clientBackend->play(async);
                    m_clientState = ClientState::AWAITING_PLAYING;
                    if (!async)
                    {
                        // Synchronous playing state change. Finish procedure for other sources and return SUCCESS_SYNC
                        result = StateChangeResult::SUCCESS_SYNC;
                        m_backendQueue->postMessage(
                            std::make_shared<PlaybackStateMessage>(firebolt::rialto::PlaybackState::PLAYING, this));
                        return;
                    }
                }
                else
                {
                    GST_DEBUG("Not all sources are ready to play");
                }
            }
            else if (m_clientState == ClientState::AWAITING_PAUSED)
            {
                GST_INFO("Play requested while awaiting server's PAUSED state - sink will request play once paused");
            }
            else
            {
                GST_WARNING("Not in PAUSED state in client state %u state; server playback state: %u",
                            static_cast<uint32_t>(m_clientState), static_cast<uint32_t>(m_serverPlaybackState));
            }

            result = StateChangeResult::SUCCESS_ASYNC;
            sourceIt->second.m_delegate->postAsyncStart();
        });

    return result;
}

StateChangeResult GStreamerMSEMediaPlayerClient::pause(int32_t sourceId)
{
    StateChangeResult result = StateChangeResult::NOT_ATTACHED;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                GST_WARNING("Cannot pause - there's no attached source with id %d", sourceId);

                result = StateChangeResult::NOT_ATTACHED;
                return;
            }

            if (m_serverPlaybackState == firebolt::rialto::PlaybackState::PAUSED &&
                m_clientState != ClientState::AWAITING_PLAYING && m_clientState != ClientState::AWAITING_PAUSED)
            {
                // if the server is already paused and we are not in async, we don't need to send pause command
                GST_INFO("Server is already paused");
                sourceIt->second.m_state = ClientState::PAUSED;

                if (checkIfAllAttachedSourcesInStates({ClientState::PAUSED}))
                {
                    m_clientState = ClientState::PAUSED;
                }

                result = StateChangeResult::SUCCESS_SYNC;
            }
            else
            {
                sourceIt->second.m_state = ClientState::AWAITING_PAUSED;

                bool shouldPause = false;
                if (m_clientState == ClientState::READY)
                {
                    if (checkIfAllAttachedSourcesInStates({ClientState::AWAITING_PAUSED}))
                    {
                        shouldPause = true;
                    }
                    else
                    {
                        GST_DEBUG("Not all attached sources are ready to pause");
                    }
                }
                else if (m_clientState == ClientState::AWAITING_PLAYING || m_clientState == ClientState::PLAYING)
                {
                    shouldPause = true;
                }
                else
                {
                    GST_DEBUG("Cannot pause in %u state", static_cast<uint32_t>(m_clientState));
                }

                if (shouldPause)
                {
                    GST_INFO("Sending pause command in %u state", static_cast<uint32_t>(m_clientState));
                    m_clientBackend->pause();
                    m_clientState = ClientState::AWAITING_PAUSED;
                }

                result = StateChangeResult::SUCCESS_ASYNC;
                sourceIt->second.m_delegate->postAsyncStart();
            }
        });

    return result;
}

void GStreamerMSEMediaPlayerClient::stop()
{
    m_backendQueue->callInEventLoop(
        [&]()
        {
            for (auto &source : m_attachedSources)
                source.second.m_requestPark.cancel(*source.second.m_delegate);
            m_clientBackend->stop();
        });
}

void GStreamerMSEMediaPlayerClient::setPlaybackRate(double rate)
{
    m_backendQueue->callInEventLoop([&]() { m_clientBackend->setPlaybackRate(rate); });
}

void GStreamerMSEMediaPlayerClient::flush(int32_t sourceId, bool resetTime)
{
    const auto flushToken = m_flushAndDataSynchronizer.beginFlush(sourceId);
    m_backendQueue->callInEventLoop(
        [&]()
        {
            wasPlayingBeforeEos = false;
            bool async{true};
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                GST_ERROR("Cannot flush - there's no attached source with id %d", sourceId);
                m_flushAndDataSynchronizer.abortFlush(flushToken);
                return;
            }
            auto &source = sourceIt->second;
            if (!m_clientBackend->flush(sourceId, resetTime, async))
            {
                GST_ERROR("Flush operation failed for source with id %d", sourceId);
                source.m_delegate->handleFlushCompleted();
                m_flushAndDataSynchronizer.abortFlush(flushToken);
                if (auto request = source.m_requestPark.clearIfCancelled(*source.m_delegate))
                {
                    // The sink dropped its buffers, but the server still owns the request.
                    m_clientBackend->haveData(firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES, request->id);
                }
                return;
            }
            source.m_requestPark.cancel(*source.m_delegate);
            source.m_isFlushing = true;

            if (async)
            {
                GST_INFO("Flush request sent for async source %d. Sink will lose state now", sourceId);
                sourceIt->second.m_delegate->lostState();

                sourceIt->second.m_state = ClientState::AWAITING_PAUSED;
                if (m_clientState == ClientState::PLAYING || m_clientState == ClientState::AWAITING_PLAYING)
                {
                    GST_INFO("Sink lost state in %u client state - sending pause command",
                             static_cast<uint32_t>(m_clientState));
                    m_clientBackend->pause();
                    m_clientState = ClientState::AWAITING_PAUSED;
                }
                else if (m_clientState == ClientState::PAUSED)
                {
                    m_clientState = ClientState::AWAITING_PAUSED;
                }
            }
        });
}

void GStreamerMSEMediaPlayerClient::setSourcePosition(int32_t sourceId, int64_t position, bool resetTime,
                                                      double appliedRate, uint64_t stopPosition)
{
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                GST_ERROR("Cannot Set Source Position - there's no attached source with id %d", sourceId);
                return;
            }
            if (!m_clientBackend->setSourcePosition(sourceId, position, resetTime, appliedRate, stopPosition))
            {
                GST_ERROR("Set Source Position operation failed for source with id %d", sourceId);
                return;
            }
            sourceIt->second.m_position = position;
        });
}

void GStreamerMSEMediaPlayerClient::setSubtitleOffset(int32_t sourceId, int64_t position)
{
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                GST_ERROR("Cannot Set Subtitle Offset - there's no attached source with id %d", sourceId);
                return;
            }
            if (!m_clientBackend->setSubtitleOffset(sourceId, position))
            {
                GST_ERROR("Set Subtitle Offset operation failed for source with id %d", sourceId);
                return;
            }
        });
}

void GStreamerMSEMediaPlayerClient::processAudioGap(int64_t position, uint32_t duration, int64_t discontinuityGap,
                                                    bool audioAac)
{
    m_backendQueue->callInEventLoop(
        [&]()
        {
            if (!m_clientBackend->processAudioGap(position, duration, discontinuityGap, audioAac))
            {
                GST_ERROR("Process Audio Gap operation failed");
                return;
            }
        });
}

namespace
{
std::string getSinkStreamId(const RialtoMSEBaseSink *sink)
{
    std::string streamId;
    gchar *id = gst_pad_get_stream_id(sink->priv->m_sinkPad);
    if (id)
    {
        streamId = id;
        g_free(id);
    }
    return streamId;
}
} // namespace

bool GStreamerMSEMediaPlayerClient::attachSource(std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> &source,
                                                 RialtoMSEBaseSink *rialtoSink,
                                                 const std::shared_ptr<IPullModePlaybackDelegate> &delegate,
                                                 const std::optional<std::string> &subtitleStreamId)
{
    if (source->getType() != firebolt::rialto::MediaSourceType::AUDIO &&
        source->getType() != firebolt::rialto::MediaSourceType::VIDEO &&
        source->getType() != firebolt::rialto::MediaSourceType::SUBTITLE)
    {
        GST_WARNING_OBJECT(rialtoSink, "Invalid source type %u", static_cast<uint32_t>(source->getType()));
        return false;
    }

    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            result = m_clientBackend->attachSource(source);

            if (source->getType() == firebolt::rialto::MediaSourceType::SUBTITLE)
            {
                std::optional<std::string> streamId{subtitleStreamId};
                if (!streamId)
                {
                    const std::string padStreamId{getSinkStreamId(rialtoSink)};
                    if (!padStreamId.empty())
                        streamId = padStreamId;
                }

                if (!result)
                {
                    removeSupersededSubtitleSink(rialtoSink);
                    removeFailedSubtitleSink(rialtoSink);
                    if (streamId)
                    {
                        m_failedSubtitleSinkStreamIds[rialtoSink] = *streamId;
                        m_failedSubtitleStreamIds.insert(*streamId);
                    }
                    else
                    {
                        m_failedSubtitleSinksWithoutStreamId.insert(rialtoSink);
                    }
                }
                else
                {
                    if (m_subtitleStreams == UNKNOWN_STREAMS_NUMBER || m_subtitleStreams == 1)
                        snapshotSupersededSubtitleFailures();
                    removeFailedSubtitleSink(rialtoSink);
                    if (streamId)
                    {
                        m_attachedSubtitleSinksWithoutStreamId.erase(rialtoSink);
                        m_attachedSubtitleSinkStreamIds[rialtoSink] = *streamId;
                        m_attachedSubtitleStreamIds.insert(*streamId);
                        if (m_subtitleStreams == 1)
                        {
                            clearFailedSubtitleSinks();
                        }
                        else
                        {
                            // Keep failures for other streams and retries while this stream is attached.
                        }
                    }
                    else
                    {
                        m_attachedSubtitleSinkStreamIds.erase(rialtoSink);
                        m_attachedSubtitleSinksWithoutStreamId.insert(rialtoSink);
                        if (m_subtitleStreams == 1)
                            clearFailedSubtitleSinks();
                    }
                }
            }

            if (result)
            {
                std::shared_ptr<BufferParser> bufferParser;
                if (source->getType() == firebolt::rialto::MediaSourceType::AUDIO)
                {
                    bufferParser = std::make_shared<AudioBufferParser>();
                }
                else if (source->getType() == firebolt::rialto::MediaSourceType::VIDEO)
                {
                    bufferParser = std::make_shared<VideoBufferParser>();
                }
                else if (source->getType() == firebolt::rialto::MediaSourceType::SUBTITLE)
                {
                    bufferParser = std::make_shared<SubtitleBufferParser>();
                }

                const bool videoParkEnabled = source->getType() == firebolt::rialto::MediaSourceType::VIDEO &&
                                              !g_file_test(m_videoParkDisableFile.c_str(), G_FILE_TEST_EXISTS);
                auto bufferPuller = std::make_shared<BufferPuller>(m_messageQueueFactory, GST_ELEMENT_CAST(rialtoSink),
                                                                   bufferParser, delegate, videoParkEnabled);

                if (m_attachedSources.find(source->getId()) == m_attachedSources.end())
                {
                    m_attachedSources.emplace(source->getId(),
                                              AttachedSource(rialtoSink, bufferPuller, delegate, source->getType()));
                    delegate->setSourceId(source->getId());
                    delegate->setSourceAttached(true);
                    m_flushAndDataSynchronizer.addSource(source->getId());
                    bufferPuller->start();
                }
            }

            sendAllSourcesAttachedIfPossibleInternal();
        });

    return result;
}

void GStreamerMSEMediaPlayerClient::sendAllSourcesAttachedIfPossible()
{
    m_backendQueue->callInEventLoop([&]() { sendAllSourcesAttachedIfPossibleInternal(); });
}

void GStreamerMSEMediaPlayerClient::notifySourceUnavailable(firebolt::rialto::MediaSourceType type,
                                                            RialtoMSEBaseSink *sink)
{
    m_backendQueue->callInEventLoop(
        [this, type, sink]()
        {
            switch (type)
            {
            case firebolt::rialto::MediaSourceType::AUDIO:
                if (m_unavailableAudioStreams.insert(sink).second && m_audioStreams > 0)
                    m_audioStreams--;
                break;
            case firebolt::rialto::MediaSourceType::VIDEO:
                if (m_unavailableVideoStreams.insert(sink).second && m_videoStreams > 0)
                    m_videoStreams--;
                break;
            case firebolt::rialto::MediaSourceType::SUBTITLE:
                if (m_unavailableSubtitleStreams.insert(sink).second && m_subtitleStreams > 0)
                    m_subtitleStreams--;
                break;
            default:
                break;
            }
            sendAllSourcesAttachedIfPossibleInternal();
        });
}

void GStreamerMSEMediaPlayerClient::restoreUnavailableSource(firebolt::rialto::MediaSourceType type,
                                                             RialtoMSEBaseSink *sink)
{
    m_backendQueue->callInEventLoop(
        [this, type, sink]()
        {
            switch (type)
            {
            case firebolt::rialto::MediaSourceType::AUDIO:
                if (m_unavailableAudioStreams.erase(sink) != 0 && m_audioStreams != UNKNOWN_STREAMS_NUMBER)
                    m_audioStreams++;
                break;
            case firebolt::rialto::MediaSourceType::VIDEO:
                if (m_unavailableVideoStreams.erase(sink) != 0 && m_videoStreams != UNKNOWN_STREAMS_NUMBER)
                    m_videoStreams++;
                break;
            case firebolt::rialto::MediaSourceType::SUBTITLE:
                if (m_unavailableSubtitleStreams.erase(sink) != 0 && m_subtitleStreams != UNKNOWN_STREAMS_NUMBER)
                    m_subtitleStreams++;
                break;
            default:
                break;
            }
        });
}

void GStreamerMSEMediaPlayerClient::setStopping(bool stopping)
{
    m_backendQueue->callInEventLoop([this, stopping]() { m_isStopping = stopping; });
}

void GStreamerMSEMediaPlayerClient::sendAllSourcesAttachedIfPossibleInternal()
{
    if (m_isStopping)
    {
        GST_INFO("Skip sending allSourcesAttached, because a stop was already requested");
        return;
    }

    if (!m_wasAllSourcesAttachedSent && areAllStreamsAttached())
    {
        // RialtoServer doesn't support dynamic source attachment.
        // It means that when we notify that all sources were attached, we cannot add any more sources in the current session
        GST_INFO("All sources attached");
        m_clientBackend->allSourcesAttached();
        m_wasAllSourcesAttachedSent = true;
        m_clientState = ClientState::READY;

        // In playbin3 streams, confirmation about number of available sources comes after attaching the source,
        // so we need to check if all sources are ready to pause
        if (checkIfAllAttachedSourcesInStates({ClientState::AWAITING_PAUSED}))
        {
            GST_INFO("Sending pause command, because all attached sources are ready to pause");
            m_clientBackend->pause();
            m_clientState = ClientState::AWAITING_PAUSED;
        }
    }
}

void GStreamerMSEMediaPlayerClient::removeFailedSubtitleSink(const RialtoMSEBaseSink *sink)
{
    m_failedSubtitleSinksWithoutStreamId.erase(sink);

    const auto sinkIt = m_failedSubtitleSinkStreamIds.find(sink);
    if (sinkIt == m_failedSubtitleSinkStreamIds.end())
        return;

    const std::string streamId{sinkIt->second};
    m_failedSubtitleSinkStreamIds.erase(sinkIt);

    const bool streamStillHasFailure = std::any_of(m_failedSubtitleSinkStreamIds.begin(),
                                                   m_failedSubtitleSinkStreamIds.end(), [&streamId](const auto &failure)
                                                   { return failure.second == streamId; });
    if (!streamStillHasFailure)
        m_failedSubtitleStreamIds.erase(streamId);
}

void GStreamerMSEMediaPlayerClient::removeAttachedSubtitleSink(const RialtoMSEBaseSink *sink)
{
    m_attachedSubtitleSinksWithoutStreamId.erase(sink);

    const auto sinkIt = m_attachedSubtitleSinkStreamIds.find(sink);
    if (sinkIt == m_attachedSubtitleSinkStreamIds.end())
        return;

    const std::string streamId{sinkIt->second};
    m_attachedSubtitleSinkStreamIds.erase(sinkIt);

    const bool streamStillAttached = std::any_of(m_attachedSubtitleSinkStreamIds.begin(),
                                                 m_attachedSubtitleSinkStreamIds.end(), [&streamId](const auto &attached)
                                                 { return attached.second == streamId; });
    if (!streamStillAttached)
        m_attachedSubtitleStreamIds.erase(streamId);
}

void GStreamerMSEMediaPlayerClient::removeSupersededSubtitleSink(const RialtoMSEBaseSink *sink)
{
    m_supersededFailedSinksWithoutStreamId.erase(sink);

    const auto sinkIt = m_supersededFailedSubtitleSinkStreamIds.find(sink);
    if (sinkIt == m_supersededFailedSubtitleSinkStreamIds.end())
        return;

    const std::string streamId{sinkIt->second};
    m_supersededFailedSubtitleSinkStreamIds.erase(sinkIt);

    const bool streamStillSuperseded =
        std::any_of(m_supersededFailedSubtitleSinkStreamIds.begin(), m_supersededFailedSubtitleSinkStreamIds.end(),
                    [&streamId](const auto &failure) { return failure.second == streamId; });
    if (!streamStillSuperseded)
        m_supersededFailedSubtitleStreamIds.erase(streamId);
}

void GStreamerMSEMediaPlayerClient::snapshotSupersededSubtitleFailures()
{
    for (const auto &failure : m_failedSubtitleSinkStreamIds)
    {
        m_supersededFailedSubtitleSinkStreamIds[failure.first] = failure.second;
        m_supersededFailedSubtitleStreamIds.insert(failure.second);
    }
    for (const RialtoMSEBaseSink *sink : m_failedSubtitleSinksWithoutStreamId)
        m_supersededFailedSinksWithoutStreamId.insert(sink);
}

void GStreamerMSEMediaPlayerClient::reconcileSupersededSubtitleFailures()
{
    for (const auto &failure : m_supersededFailedSubtitleSinkStreamIds)
    {
        const auto current = m_failedSubtitleSinkStreamIds.find(failure.first);
        if (current != m_failedSubtitleSinkStreamIds.end() && current->second == failure.second)
            removeFailedSubtitleSink(failure.first);
    }

    for (const RialtoMSEBaseSink *sink : m_supersededFailedSinksWithoutStreamId)
        m_failedSubtitleSinksWithoutStreamId.erase(sink);

    m_supersededFailedSubtitleSinkStreamIds.clear();
    m_supersededFailedSinksWithoutStreamId.clear();
    m_supersededFailedSubtitleStreamIds.clear();
}

void GStreamerMSEMediaPlayerClient::clearFailedSubtitleSinks()
{
    m_failedSubtitleSinkStreamIds.clear();
    m_failedSubtitleSinksWithoutStreamId.clear();
    m_failedSubtitleStreamIds.clear();
}

void GStreamerMSEMediaPlayerClient::removeSource(int32_t sourceId, const RialtoMSEBaseSink *sink)
{
    m_backendQueue->callInEventLoop(
        [&]()
        {
            if (!sink)
            {
                const auto sourceIt = m_attachedSources.find(sourceId);
                if (sourceIt != m_attachedSources.end())
                    sink = sourceIt->second.m_rialtoSink;
            }
            if (sink)
            {
                removeFailedSubtitleSink(sink);
                removeAttachedSubtitleSink(sink);
            }
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt != m_attachedSources.end())
                sourceIt->second.m_requestPark.cancel(*sourceIt->second.m_delegate);
            if (!m_clientBackend->removeSource(sourceId))
            {
                GST_WARNING("Remove source %d failed", sourceId);
            }

            m_attachedSources.erase(sourceId);
            m_flushAndDataSynchronizer.removeSource(sourceId);
        });
}

void GStreamerMSEMediaPlayerClient::handlePlaybackStateChange(firebolt::rialto::PlaybackState state)
{
    GST_DEBUG("Received state change to state %u", static_cast<uint32_t>(state));
    m_backendQueue->callInEventLoop(
        [&]()
        {
            const auto kPreviousState{m_serverPlaybackState};
            m_serverPlaybackState = state;
            switch (state)
            {
            case firebolt::rialto::PlaybackState::PAUSED:
            case firebolt::rialto::PlaybackState::PLAYING:
            {
                wasPlayingBeforeEos = false;
                if (state == firebolt::rialto::PlaybackState::PAUSED && m_clientState == ClientState::AWAITING_PAUSED)
                {
                    m_clientState = ClientState::PAUSED;
                }
                else if (state == firebolt::rialto::PlaybackState::PLAYING &&
                         m_clientState == ClientState::AWAITING_PLAYING)
                {
                    m_clientState = ClientState::PLAYING;
                }
                else if (state == firebolt::rialto::PlaybackState::PLAYING &&
                         m_clientState == ClientState::AWAITING_PAUSED)
                {
                    GST_WARNING("Outdated Playback State change to PLAYING received. Discarding...");
                    break;
                }

                for (auto &source : m_attachedSources)
                {
                    if (state == firebolt::rialto::PlaybackState::PAUSED &&
                        source.second.m_state == ClientState::AWAITING_PAUSED)
                    {
                        source.second.m_state = ClientState::PAUSED;
                    }
                    else if (state == firebolt::rialto::PlaybackState::PLAYING &&
                             source.second.m_state == ClientState::AWAITING_PLAYING)
                    {
                        source.second.m_state = ClientState::PLAYING;
                    }
                    source.second.m_delegate->handleStateChanged(state);
                }

                break;
            }
            case firebolt::rialto::PlaybackState::END_OF_STREAM:
            {
                if (!wasPlayingBeforeEos && firebolt::rialto::PlaybackState::PLAYING == kPreviousState)
                {
                    wasPlayingBeforeEos = true;
                }
                for (const auto &source : m_attachedSources)
                {
                    source.second.m_delegate->handleEos();
                }
            }
            break;
            case firebolt::rialto::PlaybackState::SEEK_DONE:
            {
                GST_WARNING("firebolt::rialto::PlaybackState::SEEK_DONE notification not supported");
                break;
            }
            case firebolt::rialto::PlaybackState::FAILURE:
            {
                wasPlayingBeforeEos = false;
                for (auto &source : m_attachedSources)
                {
                    source.second.m_requestPark.cancel(*source.second.m_delegate);
                    source.second.m_delegate->handleError("Rialto server playback failed");
                }
                for (auto &source : m_attachedSources)
                {
                    source.second.m_position = 0;
                }
                {
                    std::unique_lock lock{m_playbackInfoMutex};
                    m_playbackInfo.currentPosition = 0;
                }

                break;
            }
            break;
            default:
                break;
            }
        });
}

void GStreamerMSEMediaPlayerClient::handleSourceFlushed(int32_t sourceId)
{
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                GST_ERROR("Cannot finish flush - there's no attached source with id %d", sourceId);
                return;
            }
            if (!sourceIt->second.m_isFlushing)
            {
                GST_ERROR("Cannot finish flush - source with id %d is not flushing!", sourceId);
                return;
            }
            sourceIt->second.m_isFlushing = false;
            sourceIt->second.m_delegate->handleFlushCompleted();
            m_flushAndDataSynchronizer.notifyFlushCompleted(sourceId);
        });
}

void GStreamerMSEMediaPlayerClient::setVideoRectangle(const std::string &rectangleString)
{
    m_backendQueue->callInEventLoop(
        [&]()
        {
            if (!m_clientBackend || !m_clientBackend->isMediaPlayerBackendCreated())
            {
                GST_WARNING("Missing RialtoClient backend - can't set video window now");
                return;
            }

            if (rectangleString.empty())
            {
                GST_WARNING("Empty video rectangle string");
                return;
            }

            Rectangle rect = {0, 0, 0, 0};
            if (sscanf(rectangleString.c_str(), "%u,%u,%u,%u", &rect.x, &rect.y, &rect.width, &rect.height) != 4)
            {
                GST_WARNING("Invalid video rectangle values");
                return;
            }

            m_clientBackend->setVideoWindow(rect.x, rect.y, rect.width, rect.height);
            m_videoRectangle = rect;
        });
}

std::string GStreamerMSEMediaPlayerClient::getVideoRectangle()
{
    char rectangle[64] = {0};
    m_backendQueue->callInEventLoop(
        [&]()
        {
            sprintf(rectangle, "%u,%u,%u,%u", m_videoRectangle.x, m_videoRectangle.y, m_videoRectangle.width,
                    m_videoRectangle.height);
        });

    return std::string(rectangle);
}

bool GStreamerMSEMediaPlayerClient::renderFrame()
{
    bool result = false;
    m_backendQueue->callInEventLoop([&]() { result = m_clientBackend->renderFrame(); });
    return result;
}

void GStreamerMSEMediaPlayerClient::setVolume(double targetVolume, uint32_t volumeDuration,
                                              firebolt::rialto::EaseType easeType)
{
    m_backendQueue->callInEventLoop(
        [&]()
        {
            m_clientBackend->setVolume(targetVolume, volumeDuration, easeType);
            std::unique_lock lock{m_playbackInfoMutex};
            m_playbackInfo.volume = targetVolume;
        });
}

bool GStreamerMSEMediaPlayerClient::getVolume(double &volume)
{
    bool success{false};
    m_backendQueue->callInEventLoop([&]() { success = m_clientBackend->getVolume(volume); });
    return success;
}

bool GStreamerMSEMediaPlayerClient::getCachedVolume(double &volume)
{
    std::unique_lock lock{m_playbackInfoMutex};
    volume = m_playbackInfo.volume;
    return true;
}

void GStreamerMSEMediaPlayerClient::setMute(bool mute, int32_t sourceId)
{
    m_backendQueue->callInEventLoop([&]() { m_clientBackend->setMute(mute, sourceId); });
}

bool GStreamerMSEMediaPlayerClient::getMute(int sourceId)
{
    bool mute{false};
    m_backendQueue->callInEventLoop([&]() { m_clientBackend->getMute(mute, sourceId); });

    return mute;
}

void GStreamerMSEMediaPlayerClient::setTextTrackIdentifier(const std::string &textTrackIdentifier)
{
    m_backendQueue->callInEventLoop([&]() { m_clientBackend->setTextTrackIdentifier(textTrackIdentifier); });
}

std::string GStreamerMSEMediaPlayerClient::getTextTrackIdentifier()
{
    std::string getTextTrackIdentifier;
    m_backendQueue->callInEventLoop([&]() { m_clientBackend->getTextTrackIdentifier(getTextTrackIdentifier); });
    return getTextTrackIdentifier;
}

bool GStreamerMSEMediaPlayerClient::setLowLatency(bool lowLatency)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->setLowLatency(lowLatency); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::setSync(bool sync)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->setSync(sync); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::getSync(bool &sync)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->getSync(sync); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::setSyncOff(bool syncOff)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->setSyncOff(syncOff); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::setStreamSyncMode(int32_t sourceId, int32_t streamSyncMode)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->setStreamSyncMode(sourceId, streamSyncMode); });
    return status;
}

bool GStreamerMSEMediaPlayerClient::getStreamSyncMode(int32_t &streamSyncMode)
{
    if (!m_clientBackend)
    {
        return false;
    }

    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->getStreamSyncMode(streamSyncMode); });
    return status;
}

ClientState GStreamerMSEMediaPlayerClient::getClientState()
{
    ClientState state{ClientState::IDLE};
    m_backendQueue->callInEventLoop([&]() { state = m_clientState; });
    return state;
}

void GStreamerMSEMediaPlayerClient::handleStreamCollection(int32_t audioStreams, int32_t videoStreams,
                                                           int32_t subtitleStreams)
{
    m_backendQueue->callInEventLoop(
        [&]()
        {
            if (m_audioStreams == UNKNOWN_STREAMS_NUMBER && audioStreams != UNKNOWN_STREAMS_NUMBER)
                m_audioStreams = std::max(0, audioStreams - static_cast<int32_t>(m_unavailableAudioStreams.size()));
            if (m_videoStreams == UNKNOWN_STREAMS_NUMBER && videoStreams != UNKNOWN_STREAMS_NUMBER)
                m_videoStreams = std::max(0, videoStreams - static_cast<int32_t>(m_unavailableVideoStreams.size()));
            if (m_subtitleStreams == UNKNOWN_STREAMS_NUMBER && subtitleStreams != UNKNOWN_STREAMS_NUMBER)
                m_subtitleStreams =
                    std::max(0, subtitleStreams - static_cast<int32_t>(m_unavailableSubtitleStreams.size()));

            if (m_subtitleStreams == 1)
                reconcileSupersededSubtitleFailures();

            sendAllSourcesAttachedIfPossibleInternal();

            GST_INFO("Updated number of streams. New streams' numbers; video=%d, audio=%d, text=%d", m_videoStreams,
                     m_audioStreams, m_subtitleStreams);
        });
}

void GStreamerMSEMediaPlayerClient::setBufferingLimit(uint32_t limitBufferingMs)
{
    if (!m_clientBackend)
    {
        return;
    }
    m_backendQueue->callInEventLoop([&]() { m_clientBackend->setBufferingLimit(limitBufferingMs); });
}

uint32_t GStreamerMSEMediaPlayerClient::getBufferingLimit()
{
    if (!m_clientBackend)
    {
        return kDefaultBufferingLimit;
    }

    uint32_t result{kDefaultBufferingLimit};
    m_backendQueue->callInEventLoop([&]() { m_clientBackend->getBufferingLimit(result); });
    return result;
}

void GStreamerMSEMediaPlayerClient::setUseBuffering(bool useBuffering)
{
    if (!m_clientBackend)
    {
        return;
    }
    m_backendQueue->callInEventLoop([&]() { m_clientBackend->setUseBuffering(useBuffering); });
}

bool GStreamerMSEMediaPlayerClient::getUseBuffering()
{
    if (!m_clientBackend)
    {
        return kDefaultUseBuffering;
    }

    bool result{kDefaultUseBuffering};
    m_backendQueue->callInEventLoop([&]() { m_clientBackend->getUseBuffering(result); });
    return result;
}

bool GStreamerMSEMediaPlayerClient::switchSource(const std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> &source)
{
    bool result = false;
    m_backendQueue->callInEventLoop([&]() { result = m_clientBackend->switchSource(source); });

    return result;
}

IFlushAndDataSynchronizer &GStreamerMSEMediaPlayerClient::getFlushAndDataSynchronizer()
{
    return m_flushAndDataSynchronizer;
}

bool GStreamerMSEMediaPlayerClient::checkIfAllAttachedSourcesInStates(const std::vector<ClientState> &states)
{
    return std::all_of(m_attachedSources.begin(), m_attachedSources.end(), [states](const auto &source)
                       { return std::find(states.begin(), states.end(), source.second.m_state) != states.end(); });
}

bool GStreamerMSEMediaPlayerClient::areAllStreamsAttached()
{
    int32_t attachedVideoSources = 0;
    int32_t attachedAudioSources = 0;
    int32_t attachedSubtitleSources = 0;
    for (auto &source : m_attachedSources)
    {
        if (source.second.getType() == firebolt::rialto::MediaSourceType::VIDEO)
        {
            attachedVideoSources++;
        }
        else if (source.second.getType() == firebolt::rialto::MediaSourceType::AUDIO)
        {
            attachedAudioSources++;
        }
        else if (source.second.getType() == firebolt::rialto::MediaSourceType::SUBTITLE)
        {
            // Known subtitle stream ids and unknown-id sinks are counted separately below.
        }
    }

    attachedSubtitleSources = static_cast<int32_t>(m_attachedSubtitleStreamIds.size()) +
                              static_cast<int32_t>(m_attachedSubtitleSinksWithoutStreamId.size());

    // A failed subtitle sink must not block startup; audio and video stay strictly required.
    const int32_t knownFailedSubtitleCount = static_cast<int32_t>(
        std::count_if(m_failedSubtitleStreamIds.begin(), m_failedSubtitleStreamIds.end(),
                      [this](const std::string &streamId)
                      { return m_attachedSubtitleStreamIds.find(streamId) == m_attachedSubtitleStreamIds.end(); }));
    const int32_t failedSubtitleCount = knownFailedSubtitleCount +
                                        static_cast<int32_t>(m_failedSubtitleSinksWithoutStreamId.size());
    const bool subtitlesAccountedFor = m_subtitleStreams != UNKNOWN_STREAMS_NUMBER &&
                                       attachedSubtitleSources + failedSubtitleCount >= m_subtitleStreams;

    return attachedVideoSources == m_videoStreams && attachedAudioSources == m_audioStreams && subtitlesAccountedFor;
}

void GStreamerMSEMediaPlayerClient::handleNeedData(int sourceId, size_t frameCount, uint32_t requestId)
{
    auto sourceIt = m_attachedSources.find(sourceId);
    if (sourceIt == m_attachedSources.end())
    {
        GST_ERROR("There's no attached source with id %d", sourceId);
        return;
    }

    auto &source = sourceIt->second;
    if (!source.m_requestPark.replaceIfNew(*source.m_delegate, requestId, frameCount))
        return;

    if (source.m_bufferPuller->isVideoParkEnabled() && frameCount > 0 && !source.m_isFlushing)
    {
        if (m_stoppingParkedRequests)
            return;
        source.m_requestPark.track(requestId, frameCount, m_flushAndDataSynchronizer.captureProgressToken(sourceId));
    }

    if (!source.m_bufferPuller->requestPullBuffer(sourceId, frameCount, requestId, this, source.m_requestPark))
    {
        GST_ERROR("Failed to pull buffer for sourceId=%d and NeedDataRequestId %u", sourceId, requestId);
        m_backendQueue->postMessage(std::make_shared<HaveDataMessage>(firebolt::rialto::MediaSourceStatus::ERROR, sourceId,
                                                                      requestId, this, source.m_requestPark.request()));
    }
}

bool GStreamerMSEMediaPlayerClient::handleQos(int sourceId, firebolt::rialto::QosInfo qosInfo)
{
    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                result = false;
                return;
            }
            sourceIt->second.m_delegate->handleQos(qosInfo.processed, qosInfo.dropped);
            result = true;
        });

    return result;
}

bool GStreamerMSEMediaPlayerClient::handleBufferUnderflow(int sourceId)
{
    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                result = false;
                return;
            }

            rialto_mse_base_handle_rialto_server_sent_buffer_underflow(sourceIt->second.m_rialtoSink);

            result = true;
        });

    return result;
}

bool GStreamerMSEMediaPlayerClient::handleFirstFrameReceived(int sourceId)
{
    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                result = false;
                return;
            }
            if (sourceIt->second.getType() == firebolt::rialto::MediaSourceType::VIDEO)
            {
                rialto_mse_video_handle_rialto_server_sent_first_video_frame_received(
                    RIALTO_MSE_VIDEO_SINK(sourceIt->second.m_rialtoSink));
                result = true;
            }
            else if (sourceIt->second.getType() == firebolt::rialto::MediaSourceType::AUDIO)
            {
                rialto_mse_audio_handle_rialto_server_sent_first_audio_frame_received(
                    RIALTO_MSE_AUDIO_SINK(sourceIt->second.m_rialtoSink));
                result = true;
            }
        });

    return result;
}

bool GStreamerMSEMediaPlayerClient::handlePlaybackError(int sourceId, firebolt::rialto::PlaybackError error)
{
    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = m_attachedSources.find(sourceId);
            if (sourceIt == m_attachedSources.end())
            {
                result = false;
                return;
            }

            // OUTPUT_PROTECTION is sent once when output protection (HDCP) is lost. Restore is reported separately
            // (notifyVideoData / notifyAudioData), where the HDCPProtectionFailure application message is posted.
            if (firebolt::rialto::PlaybackError::OUTPUT_PROTECTION == error)
            {
                if (!isOutputProtectionReported(sourceIt->second.m_delegate))
                {
                    GST_WARNING_OBJECT(sourceIt->second.m_rialtoSink,
                                       "Output protection restricted on %s sink, not reported "
                                       "(report-output-protection is FALSE)",
                                       toString(sourceIt->second.getType()));
                    result = true;
                    return;
                }
                GST_ERROR_OBJECT(sourceIt->second.m_rialtoSink, "Output protection restricted on %s sink",
                                 toString(sourceIt->second.getType()));
                sourceIt->second.m_delegate->handleError("Output protection (HDCP) restricted, protected frames are "
                                                         "dropped",
                                                         GST_STREAM_ERROR_DECRYPT);
                result = true;
            }
            else
            {
                // For other playback errors, fail the pipeline from rialto-gstreamer
                GST_ERROR("Received Playback error '%s', posting error on %s sink", toString(error),
                          toString(sourceIt->second.getType()));
                if (firebolt::rialto::PlaybackError::DECRYPTION == error)
                {
                    sourceIt->second.m_delegate->handleError("Rialto dropped a frame that failed to decrypt",
                                                             GST_STREAM_ERROR_DECRYPT);
                }
                else
                {
                    sourceIt->second.m_delegate->handleError("Rialto server playback failed");
                }

                result = true;
            }
        });

    return result;
}

bool GStreamerMSEMediaPlayerClient::handleOutputRestrictionCleared(firebolt::rialto::MediaSourceType type)
{
    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            auto sourceIt = std::find_if(m_attachedSources.begin(), m_attachedSources.end(),
                                         [type](const auto &source) { return source.second.getType() == type; });
            if (sourceIt == m_attachedSources.end())
            {
                return;
            }
            GST_WARNING_OBJECT(sourceIt->second.m_rialtoSink,
                               "Output protection restored on %s sink, posting HDCPProtectionFailure application "
                               "message",
                               toString(type));
            result = postHdcpProtectionFailure(sourceIt->second.m_rialtoSink);
        });

    return result;
}

firebolt::rialto::AddSegmentStatus GStreamerMSEMediaPlayerClient::addSegment(
    unsigned int needDataRequestId, const std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSegment> &mediaSegment)
{
    // rialto client's addSegment call is MT safe, so it's ok to call it from the Puller's thread
    return m_clientBackend->addSegment(needDataRequestId, mediaSegment);
}

BufferPuller::BufferPuller(const std::shared_ptr<IMessageQueueFactory> &messageQueueFactory, GstElement *rialtoSink,
                           const std::shared_ptr<BufferParser> &bufferParser,
                           const std::shared_ptr<IPullModePlaybackDelegate> &delegate, bool videoParkEnabled)
    : m_videoParkEnabled{videoParkEnabled}, m_rialtoSink{rialtoSink}, m_bufferParser{bufferParser},
      m_delegate{delegate}, m_queue{messageQueueFactory->createMessageQueue()}
{
}

void BufferPuller::start()
{
    m_queue->start();
}

void BufferPuller::stop()
{
    m_queue->stop();
}

bool BufferPuller::requestPullBuffer(int sourceId, size_t frameCount, unsigned int needDataRequestId,
                                     GStreamerMSEMediaPlayerClient *player, PullModeRequestPark &requestPark)
{
    auto message = std::make_shared<PullBufferMessage>(sourceId, frameCount, needDataRequestId, m_rialtoSink,
                                                       m_bufferParser, player, m_delegate, requestPark.request());
    return requestPark.postPull(m_queue, *m_delegate, message);
}

HaveDataMessage::HaveDataMessage(firebolt::rialto::MediaSourceStatus status, int sourceId,
                                 unsigned int needDataRequestId, GStreamerMSEMediaPlayerClient *player,
                                 const std::shared_ptr<ParkedNeedDataRequest> &parkedRequest)
    : m_status(status), m_sourceId(sourceId), m_needDataRequestId(needDataRequestId), m_player(player),
      m_parkedRequest{parkedRequest}
{
}

void HaveDataMessage::handle()
{
    if (m_parkedRequest && m_parkedRequest->cancelled)
        return;
    auto sourceIt = m_player->m_attachedSources.find(m_sourceId);
    if (sourceIt == m_player->m_attachedSources.end())
    {
        GST_WARNING("Source id %d is invalid", m_sourceId);
        return;
    }

    if (m_parkedRequest && (m_player->m_stoppingParkedRequests ||
                            !sourceIt->second.m_requestPark.complete(*sourceIt->second.m_delegate, m_parkedRequest)))
        return;

    m_player->m_clientBackend->haveData(m_status, m_needDataRequestId);
}

PullBufferMessage::PullBufferMessage(int sourceId, size_t frameCount, unsigned int needDataRequestId,
                                     GstElement *rialtoSink, const std::shared_ptr<BufferParser> &bufferParser,
                                     GStreamerMSEMediaPlayerClient *player,
                                     const std::shared_ptr<IPullModePlaybackDelegate> &delegate,
                                     const std::shared_ptr<ParkedNeedDataRequest> &parkedRequest)
    : m_sourceId(sourceId), m_frameCount(frameCount), m_needDataRequestId(needDataRequestId), m_rialtoSink(rialtoSink),
      m_bufferParser(bufferParser), m_player(player), m_delegate{delegate}, m_parkedRequest{parkedRequest}
{
}

bool PullBufferMessage::isCancelled()
{
    return m_parkedRequest && (m_parkedRequest->cancelled || m_player->m_stoppingParkedRequests);
}

bool PullBufferMessage::popSample(IPullModePlaybackDelegate &delegate, const GstRefSample &sample)
{
    if (isCancelled())
        return false;
    if (m_parkedRequest)
        return delegate.popSampleIfActive(sample, m_parkedRequest->cancelled);

    delegate.popSample();
    return true;
}

void PullBufferMessage::handle()
{
    if (isCancelled())
        return;
    auto delegate = m_delegate.lock();
    if (!delegate)
        return;

    bool isEos = false;
    bool isNoSpace{false};
    unsigned int addedSegments = 0;

    ParkedPullProgress progress{m_player->m_flushAndDataSynchronizer, m_parkedRequest};

    for (unsigned int frame = 0; frame < m_frameCount; ++frame)
    {
        if (isCancelled())
            return;

        if (!delegate->isReadyToSendData())
        {
            GST_INFO_OBJECT(m_rialtoSink, "Not ready to send data - segment or eos not received yet");
            break;
        }
        GstRefSample sample = delegate->getFrontSample();
        if (!sample)
        {
            if (delegate->isEos())
            {
                isEos = true;
                progress.markConsumed();
            }
            else
            {
                // it's not a critical issue. It might be caused by receiving too many need data requests.
                GST_INFO_OBJECT(m_rialtoSink, "Could not get a sample");
            }
            break;
        }

        // we pass GstMapInfo's pointers on data buffers to RialtoClient
        // so we need to hold it until RialtoClient copies them to shm
        GstBuffer *buffer = sample.getBuffer();
        GstMapInfo map;
        if (!gst_buffer_map(buffer, &map, GST_MAP_READ))
        {
            GST_ERROR_OBJECT(m_rialtoSink, "Could not map buffer");
            if (!popSample(*delegate, sample))
                return;
            continue;
        }

        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSegment> mseData =
            m_bufferParser->parseBuffer(sample, buffer, map, m_sourceId);
        if (!mseData)
        {
            GST_ERROR_OBJECT(m_rialtoSink, "No data returned from the parser");
            gst_buffer_unmap(buffer, &map);
            if (!popSample(*delegate, sample))
                return;
            continue;
        }

        if (isCancelled())
        {
            gst_buffer_unmap(buffer, &map);
            return;
        }

        firebolt::rialto::AddSegmentStatus addSegmentStatus = m_player->addSegment(m_needDataRequestId, mseData);
        gst_buffer_unmap(buffer, &map);
        if (isCancelled())
            return;

        // The server may have invalidated the tracked request before the client sees cancellation.
        if (m_parkedRequest && addSegmentStatus == firebolt::rialto::AddSegmentStatus::ERROR)
            break;
        if (addSegmentStatus == firebolt::rialto::AddSegmentStatus::NO_SPACE)
        {
            GST_INFO_OBJECT(m_rialtoSink, "There's no space to add sample");
            isNoSpace = true;
            break;
        }

        if (!popSample(*delegate, sample))
            return;
        addedSegments++;
        progress.markConsumed();
    }

    if (isCancelled())
        return;

    progress.publish();
    firebolt::rialto::MediaSourceStatus status = firebolt::rialto::MediaSourceStatus::OK;
    if (isEos)
    {
        status = firebolt::rialto::MediaSourceStatus::EOS;
    }
    else if (addedSegments == 0)
    {
        status = firebolt::rialto::MediaSourceStatus::NO_AVAILABLE_SAMPLES;
    }
    else if (addedSegments != m_frameCount && isNoSpace)
    {
        status = firebolt::rialto::MediaSourceStatus::NO_SPACE_FOR_SAMPLES;
    }
    if (!m_parkedRequest &&
        (status == firebolt::rialto::MediaSourceStatus::OK || status == firebolt::rialto::MediaSourceStatus::EOS))
    {
        m_player->getFlushAndDataSynchronizer().notifyDataPushed(m_sourceId);
    }

    m_player->m_backendQueue->postMessage(
        std::make_shared<HaveDataMessage>(status, m_sourceId, m_needDataRequestId, m_player, m_parkedRequest));
}

NeedDataMessage::NeedDataMessage(int sourceId, size_t frameCount, unsigned int needDataRequestId,
                                 GStreamerMSEMediaPlayerClient *player)
    : m_sourceId(sourceId), m_frameCount(frameCount), m_needDataRequestId(needDataRequestId), m_player(player)
{
}

void NeedDataMessage::handle()
{
    m_player->handleNeedData(m_sourceId, m_frameCount, m_needDataRequestId);
}

PlaybackStateMessage::PlaybackStateMessage(firebolt::rialto::PlaybackState state, GStreamerMSEMediaPlayerClient *player)
    : m_state(state), m_player(player)
{
}

void PlaybackStateMessage::handle()
{
    m_player->handlePlaybackStateChange(m_state);
}

QosMessage::QosMessage(int sourceId, firebolt::rialto::QosInfo qosInfo, GStreamerMSEMediaPlayerClient *player)
    : m_sourceId(sourceId), m_qosInfo(qosInfo), m_player(player)
{
}

void QosMessage::handle()
{
    if (!m_player->handleQos(m_sourceId, m_qosInfo))
    {
        GST_ERROR("Failed to handle qos for sourceId=%d", m_sourceId);
    }
}

BufferUnderflowMessage::BufferUnderflowMessage(int sourceId, GStreamerMSEMediaPlayerClient *player)
    : m_sourceId(sourceId), m_player(player)
{
}

void BufferUnderflowMessage::handle()
{
    if (!m_player->handleBufferUnderflow(m_sourceId))
    {
        GST_ERROR("Failed to handle buffer underflow for sourceId=%d", m_sourceId);
    }
}

FirstFrameReceivedMessage::FirstFrameReceivedMessage(int sourceId, GStreamerMSEMediaPlayerClient *player)
    : m_sourceId(sourceId), m_player(player)
{
}

void FirstFrameReceivedMessage::handle()
{
    if (!m_player->handleFirstFrameReceived(m_sourceId))
    {
        GST_ERROR("Failed to handle first frame received for sourceId=%d", m_sourceId);
    }
}

OutputRestrictionClearedMessage::OutputRestrictionClearedMessage(firebolt::rialto::MediaSourceType type,
                                                                 GStreamerMSEMediaPlayerClient *player)
    : m_type(type), m_player(player)
{
}

void OutputRestrictionClearedMessage::handle()
{
    if (!m_player->handleOutputRestrictionCleared(m_type))
    {
        GST_ERROR("Failed to handle output restriction cleared for %s", toString(m_type));
    }
}

PlaybackErrorMessage::PlaybackErrorMessage(int sourceId, firebolt::rialto::PlaybackError error,
                                           GStreamerMSEMediaPlayerClient *player)
    : m_sourceId(sourceId), m_error(error), m_player(player)
{
}

void PlaybackErrorMessage::handle()
{
    if (!m_player->handlePlaybackError(m_sourceId, m_error))
    {
        GST_ERROR("Failed to handle playback error for sourceId=%d, error %s", m_sourceId, toString(m_error));
    }
}

SetPositionMessage::SetPositionMessage(int64_t newPosition, std::unordered_map<int32_t, AttachedSource> &attachedSources)
    : m_newPosition(newPosition), m_attachedSources(attachedSources)
{
}

void SetPositionMessage::handle()
{
    for (auto &source : m_attachedSources)
    {
        source.second.setPosition(m_newPosition);
    }
}

SetDurationMessage::SetDurationMessage(int64_t newDuration, int64_t &targetDuration)
    : m_newDuration(newDuration), m_targetDuration(targetDuration)
{
}

void SetDurationMessage::handle()
{
    m_targetDuration = m_newDuration;
}

SourceFlushedMessage::SourceFlushedMessage(int32_t sourceId, GStreamerMSEMediaPlayerClient *player)
    : m_sourceId{sourceId}, m_player{player}
{
}

void SourceFlushedMessage::handle()
{
    m_player->handleSourceFlushed(m_sourceId);
}
