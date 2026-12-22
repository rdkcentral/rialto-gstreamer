/*
 * Copyright (C) 2025 Sky UK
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

#include "PullModeVideoPlaybackDelegate.h"
#include "GStreamerEMEUtils.h"
#include "GStreamerMSEUtils.h"
#include "GstreamerCatLog.h"
#include "RialtoVideoFrameCaptureHandle.h"

#define GST_CAT_DEFAULT rialtoGStreamerCat

namespace
{
// Applies a setting through the backend event loop, so settings reach the backend in the order they were accepted.
// With no client the setting is queued; the client is rechecked under the property mutex, which the queue drain in
// changeState also takes, so a setting can't be queued after the drain has run.
template <typename Manager, typename Client, typename Apply, typename Queue>
void applyOrQueue(Manager &manager, std::mutex &propertyMutex, Client client, const Apply &apply, const Queue &queue)
{
    if (!client)
    {
        std::unique_lock lock{propertyMutex};
        client = manager.getMediaPlayerClient();
        if (!client)
        {
            queue();
            return;
        }
    }
    client->updateVideoProperties([&]() { apply(client); });
}
} // namespace

PullModeVideoPlaybackDelegate::PullModeVideoPlaybackDelegate(GstElement *sink) : PullModePlaybackDelegate(sink)
{
    m_mediaSourceType = firebolt::rialto::MediaSourceType::VIDEO;
    m_isAsync = true;
}

GstStateChangeReturn PullModeVideoPlaybackDelegate::changeState(GstStateChange transition)
{
    switch (transition)
    {
    case GST_STATE_CHANGE_READY_TO_PAUSED:
    {
        if (!attachToMediaClientAndSetStreamsNumber(m_maxWidth, m_maxHeight))
        {
            return GST_STATE_CHANGE_FAILURE;
        }

        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if (!client)
        {
            GST_ERROR_OBJECT(m_sink, "MediaPlayerClient is nullptr");
            return GST_STATE_CHANGE_FAILURE;
        }

        bool captureAccepted{false};
        client->updateVideoProperties(
            [&]()
            {
                std::unique_lock lock{m_propertyMutex};
                captureAccepted = true;
                if (m_videoFrameCaptureQueued)
                {
                    captureAccepted = client->setVideoFrameCapture(m_videoFrameCapture);
                    if (!captureAccepted)
                    {
                        GST_ERROR_OBJECT(m_sink, "Cannot apply queued video frame capture after commit");
                        return;
                    }
                    m_videoFrameCaptureQueued = false;
                }
                if (m_rectangleSettingQueued && !m_videoFrameCapture)
                {
                    m_rectangleSettingQueued = false;
                    const std::string rectangle{m_videoRectangle};
                    lock.unlock();
                    client->setVideoRectangle(rectangle);
                }
            });
        if (!captureAccepted)
            return GST_STATE_CHANGE_FAILURE;
        break;
    }
    default:
        break;
    }
    return PullModePlaybackDelegate::changeState(transition);
}

gboolean PullModeVideoPlaybackDelegate::handleEvent(GstPad *pad, GstObject *parent, GstEvent *event)
{
    switch (GST_EVENT_TYPE(event))
    {
    case GST_EVENT_CAPS:
    {
        GstCaps *caps{nullptr};
        gst_event_parse_caps(event, &caps);
        if (m_sourceAttached)
        {
            GST_INFO_OBJECT(m_sink, "Source already attached. Skip calling attachSource");
            break;
        }

        GST_INFO_OBJECT(m_sink, "Attaching VIDEO source with caps %" GST_PTR_FORMAT, caps);

        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> vsource = createMediaSource(caps);
        if (vsource)
        {
            std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
            if ((!client) || (!client->attachSource(vsource, RIALTO_MSE_BASE_SINK(m_sink),
                                                    PullModePlaybackDelegate::shared_from_this())))
            {
                GST_ERROR_OBJECT(m_sink, "Failed to attach VIDEO source");
            }
            else
            {
                m_sourceAttached = true;

                // check if READY -> PAUSED was requested before source was attached
                if (GST_STATE_NEXT(m_sink) == GST_STATE_PAUSED)
                {
                    client->pause(m_sourceId);
                }
                // Replayed on the backend event loop, reading the values there, so a concurrent setter
                // (which also applies on the loop) can't be overtaken by an older value.
                client->updateVideoProperties(
                    [&]()
                    {
                        std::unique_lock lock{m_propertyMutex};
                        if (m_immediateOutputQueued)
                        {
                            GST_DEBUG_OBJECT(m_sink, "Set queued immediate-output");
                            m_immediateOutputQueued = false;
                            const bool immediateOutput{m_immediateOutput};
                            lock.unlock();
                            if (!client->setImmediateOutput(m_sourceId, immediateOutput))
                            {
                                GST_ERROR_OBJECT(m_sink, "Could not set immediate-output");
                            }
                            lock.lock();
                        }
                        if (m_reportDecodeErrorsQueued)
                        {
                            GST_DEBUG_OBJECT(m_sink, "Set queued report-decode-errors");
                            m_reportDecodeErrorsQueued = false;
                            const bool reportDecodeErrors{m_reportDecodeErrors};
                            lock.unlock();
                            if (!client->setReportDecodeErrors(m_sourceId, reportDecodeErrors))
                            {
                                GST_ERROR_OBJECT(m_sink, "Could not set report-decode-errors");
                            }
                            lock.lock();
                        }
                        if (m_syncmodeStreamingQueued)
                        {
                            GST_DEBUG_OBJECT(m_sink, "Set queued syncmode-streaming");
                            m_syncmodeStreamingQueued = false;
                            const bool syncmodeStreaming{m_syncmodeStreaming};
                            lock.unlock();
                            if (!client->setStreamSyncMode(m_sourceId, syncmodeStreaming))
                            {
                                GST_ERROR_OBJECT(m_sink, "Could not set syncmode-streaming");
                            }
                            lock.lock();
                        }
                        if (m_videoMuteQueued)
                        {
                            GST_DEBUG_OBJECT(m_sink, "Set queued show-video-window");
                            m_videoMuteQueued = false;
                            const bool videoMute{m_videoMute};
                            lock.unlock();
                            client->setMute(videoMute, m_sourceId);
                        }
                    });
            }
        }
        else
        {
            GST_ERROR_OBJECT(m_sink, "Failed to create VIDEO source");
        }

        break;
    }
    default:
        break;
    }
    return PullModePlaybackDelegate::handleEvent(pad, parent, event);
}

void PullModeVideoPlaybackDelegate::getProperty(const Property &type, GValue *value)
{
    switch (type)
    {
    case Property::WindowSet:
    {
        std::string rectangleValue;
        auto client = m_mediaPlayerManager.getMediaPlayerClient();
        auto readRectangle = [&]()
        {
            std::unique_lock lock{m_propertyMutex};
            if (m_videoFrameCapture || m_rectangleSettingQueued || !client)
            {
                rectangleValue = m_videoRectangle;
                if (!client)
                    m_rectangleSettingQueued = true;
            }
            else
            {
                lock.unlock();
                rectangleValue = client->getVideoRectangle();
            }
        };
        if (client)
        {
            client->updateVideoProperties(readRectangle);
        }
        else
            readRectangle();
        g_value_set_string(value, rectangleValue.c_str());
        break;
    }
    case Property::MaxVideoWidth:
    {
        g_value_set_uint(value, m_maxWidth);
        break;
    }
    case Property::MaxVideoHeight:
    {
        g_value_set_uint(value, m_maxHeight);
        break;
    }
    case Property::FrameStepOnPreroll:
    {
        g_value_set_boolean(value, m_stepOnPrerollEnabled);
        break;
    }
    case Property::QueuedFrames:
    {
        uint32_t queuedFrames = 0;

        std::unique_lock lock{m_propertyMutex};
        auto client = m_mediaPlayerManager.getMediaPlayerClient();
        if (!client)
        {
            GST_DEBUG_OBJECT(m_sink, "Getting queued frames: no client, returning 0");
        }
        else
        {
            lock.unlock();
            if (!client->getQueuedFrames(m_sourceId, queuedFrames))
            {
                GST_ERROR_OBJECT(m_sink, "Could not get queued frames");
            }
        }

        g_value_set_uint(value, queuedFrames);
        break;
    }
    case Property::ImmediateOutput:
    {
        bool immediateOutputValue = false;
        auto client = m_mediaPlayerManager.getMediaPlayerClient();

        {
            std::unique_lock lock{m_propertyMutex};
            if (!client)
            {
                // Return the default value and
                // queue a setting event (for the default value) so that it will become true when
                // the client connects...
                GST_DEBUG_OBJECT(m_sink,
                                 "Return default immediate-output setting, and queue an event to set the default "
                                 "upon client connect");
                m_immediateOutputQueued = true;
                immediateOutputValue = m_immediateOutput;
            }
            else
            {
                immediateOutputValue = m_immediateOutput;
            }
        } // lock released here

        if (client)
        {
            if (!client->getImmediateOutput(m_sourceId, immediateOutputValue))
            {
                GST_ERROR_OBJECT(m_sink, "Could not get immediate-output");
            }
        }
        g_value_set_boolean(value, immediateOutputValue);
        break;
    }
    case Property::VideoPts:
    {
        int64_t videoPts = 0;

        std::unique_lock lock{m_propertyMutex};
        auto client = m_mediaPlayerManager.getMediaPlayerClient();
        if (!client)
        {
            GST_DEBUG_OBJECT(m_sink, "Getting video PTS: no client, returning 0");
        }
        else
        {
            lock.unlock();
            gint64 position = client->getPosition(m_sourceId);
            videoPts = ((position / 100000) * 9LL); // 90Khz PTS
        }

        g_value_set_int64(value, videoPts);
        break;
    }
    case Property::VideoFrameCapture:
    {
        std::unique_lock lock{m_propertyMutex};
        g_value_take_boxed(value,
                           m_videoFrameCapture ? rialto_video_frame_capture_handle_new(m_videoFrameCapture) : nullptr);
        break;
    }
    default:
    {
        PullModePlaybackDelegate::getProperty(type, value);
        break;
    }
    }
}

void PullModeVideoPlaybackDelegate::setProperty(const Property &type, const GValue *value)
{
    std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
    switch (type)
    {
    case Property::VideoFrameCapture:
    {
        const auto *kHandle = static_cast<const RialtoVideoFrameCaptureHandle *>(g_value_get_boxed(value));
        const auto kCapture = rialto_video_frame_capture_handle_get(kHandle);
        auto updateCapture = [&](const auto &activeClient)
        {
            if (!activeClient->setVideoFrameCapture(kCapture))
            {
                GST_WARNING_OBJECT(m_sink, "Cannot change video-frame-capture after the pipeline was committed");
                return;
            }
            std::string rectangle;
            bool restoreRectangle{false};
            {
                std::unique_lock lock{m_propertyMutex};
                m_videoFrameCapture = kCapture;
                m_videoFrameCaptureQueued = false;
                // Retain only accepted values at sink level, across delegate recreation.
                rialto_mse_base_sink_store_property(RIALTO_MSE_BASE_SINK(m_sink), type, value);
                if (!kCapture && m_rectangleSettingQueued)
                {
                    restoreRectangle = true;
                    rectangle = m_videoRectangle;
                    m_rectangleSettingQueued = false;
                }
            }
            if (restoreRectangle)
                activeClient->setVideoRectangle(rectangle);
        };
        applyOrQueue(m_mediaPlayerManager, m_propertyMutex, client, updateCapture,
                     [&]()
                     {
                         m_videoFrameCapture = kCapture;
                         m_videoFrameCaptureQueued = true;
                         rialto_mse_base_sink_store_property(RIALTO_MSE_BASE_SINK(m_sink), type, value);
                     });
        break;
    }
    case Property::WindowSet:
    {
        const gchar *rectangle = g_value_get_string(value);
        if (!rectangle)
        {
            GST_WARNING_OBJECT(m_sink, "Rectangle string not valid");
            break;
        }
        const std::string videoRectangle{rectangle};
        auto updateRectangle = [&](const auto &activeClient)
        {
            std::unique_lock lock{m_propertyMutex};
            m_videoRectangle = videoRectangle;
            m_rectangleSettingQueued = static_cast<bool>(m_videoFrameCapture);
            if (!m_rectangleSettingQueued)
            {
                lock.unlock();
                activeClient->setVideoRectangle(videoRectangle);
            }
        };
        applyOrQueue(m_mediaPlayerManager, m_propertyMutex, client, updateRectangle,
                     [&]()
                     {
                         m_videoRectangle = videoRectangle;
                         m_rectangleSettingQueued = true;
                     });
        break;
    }
    case Property::MaxVideoWidth:
        m_maxWidth = g_value_get_uint(value);
        break;
    case Property::MaxVideoHeight:
        m_maxHeight = g_value_get_uint(value);
        break;
    case Property::FrameStepOnPreroll:
    {
        bool stepOnPrerollEnabled = g_value_get_boolean(value);
        if (client && stepOnPrerollEnabled && !m_stepOnPrerollEnabled)
        {
            GST_INFO_OBJECT(m_sink, "Frame stepping on preroll");
            client->renderFrame();
        }
        m_stepOnPrerollEnabled = stepOnPrerollEnabled;
        break;
    }
    case Property::ReportDecodeErrors:
    {
        bool reportDecodeErrors = g_value_get_boolean(value);
        applyOrQueue(
            m_mediaPlayerManager, m_propertyMutex, client,
            [&](const auto &activeClient)
            {
                {
                    std::unique_lock lock{m_propertyMutex};
                    m_reportDecodeErrors = reportDecodeErrors;
                }
                if (!activeClient->setReportDecodeErrors(m_sourceId, reportDecodeErrors))
                {
                    GST_ERROR_OBJECT(m_sink, "Could not set report-decode-errors");
                }
            },
            [&]()
            {
                GST_DEBUG_OBJECT(m_sink, "Report decode errors setting enqueued");
                m_reportDecodeErrors = reportDecodeErrors;
                m_reportDecodeErrorsQueued = true;
            });
        break;
    }
    case Property::ImmediateOutput:
    {
        bool immediateOutput = (g_value_get_boolean(value) != FALSE);
        applyOrQueue(
            m_mediaPlayerManager, m_propertyMutex, client,
            [&](const auto &activeClient)
            {
                {
                    std::unique_lock lock{m_propertyMutex};
                    m_immediateOutput = immediateOutput;
                    setParkImmediateOutput(immediateOutput);
                }
                if (!activeClient->setImmediateOutput(m_sourceId, immediateOutput))
                {
                    GST_ERROR_OBJECT(m_sink, "Could not set immediate-output");
                }
            },
            [&]()
            {
                GST_DEBUG_OBJECT(m_sink, "Immediate output setting enqueued");
                m_immediateOutput = immediateOutput;
                setParkImmediateOutput(immediateOutput);
                m_immediateOutputQueued = true;
            });
        break;
    }
    case Property::SyncmodeStreaming:
    {
        bool syncmodeStreaming = (g_value_get_boolean(value) != FALSE);
        applyOrQueue(
            m_mediaPlayerManager, m_propertyMutex, client,
            [&](const auto &activeClient)
            {
                {
                    std::unique_lock lock{m_propertyMutex};
                    m_syncmodeStreaming = syncmodeStreaming;
                }
                if (!activeClient->setStreamSyncMode(m_sourceId, syncmodeStreaming))
                {
                    GST_ERROR_OBJECT(m_sink, "Could not set syncmode-streaming");
                }
            },
            [&]()
            {
                GST_DEBUG_OBJECT(m_sink, "Syncmode streaming setting enqueued");
                m_syncmodeStreaming = syncmodeStreaming;
                m_syncmodeStreamingQueued = true;
            });
        break;
    }
    case Property::ShowVideoWindow:
    {
        bool videoMute = (g_value_get_boolean(value) == FALSE);
        applyOrQueue(
            m_mediaPlayerManager, m_propertyMutex, client,
            [&](const auto &activeClient)
            {
                {
                    std::unique_lock lock{m_propertyMutex};
                    m_videoMute = videoMute;
                    if (!m_sourceAttached)
                    {
                        GST_DEBUG_OBJECT(m_sink, "Show video window setting enqueued");
                        m_videoMuteQueued = true;
                        return;
                    }
                }
                activeClient->setMute(videoMute, m_sourceId);
            },
            [&]()
            {
                GST_DEBUG_OBJECT(m_sink, "Show video window setting enqueued");
                m_videoMute = videoMute;
                m_videoMuteQueued = true;
            });
        break;
    }
    default:
    {
        PullModePlaybackDelegate::setProperty(type, value);
        break;
    }
    }
}

void PullModeVideoPlaybackDelegate::handleQos(uint64_t processed, uint64_t dropped) const
{
    GstBus *bus = gst_element_get_bus(m_sink);
    /* Hardcode isLive to FALSE and set invalid timestamps */
    GstMessage *message = gst_message_new_qos(GST_OBJECT(m_sink), FALSE, GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE,
                                              GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE);

    gst_message_set_qos_stats(message, GST_FORMAT_BUFFERS, processed, dropped);
    gst_bus_post(bus, message);
    gst_object_unref(bus);
}

std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource>
PullModeVideoPlaybackDelegate::createMediaSource(GstCaps *caps) const
{
    GstStructure *structure = gst_caps_get_structure(caps, 0);
    const gchar *strct_name = gst_structure_get_name(structure);

    firebolt::rialto::SegmentAlignment alignment = get_segment_alignment(structure);
    std::shared_ptr<firebolt::rialto::CodecData> codecData = get_codec_data(structure);
    firebolt::rialto::StreamFormat format = get_stream_format(structure);

    gint width{0};
    gint height{0};
    gst_structure_get_int(structure, "width", &width);
    gst_structure_get_int(structure, "height", &height);

    if (strct_name)
    {
        std::string mimeType{};
        if (g_str_has_prefix(strct_name, "video/x-h264"))
        {
            mimeType = "video/h264";
        }
        else if (g_str_has_prefix(strct_name, "video/x-h265"))
        {
            mimeType = "video/h265";

            uint32_t dolbyVisionProfile{0};
            if (get_dv_profile(structure, dolbyVisionProfile))
            {
                return std::make_unique<firebolt::rialto::IMediaPipeline::MediaSourceVideoDolbyVision>(mimeType,
                                                                                                       dolbyVisionProfile,
                                                                                                       m_hasDrm, width,
                                                                                                       height, alignment,
                                                                                                       format, codecData);
            }
        }
        else
        {
            mimeType = strct_name;
        }

        GST_INFO_OBJECT(m_sink, "%s video media source created", mimeType.c_str());
        return std::make_unique<firebolt::rialto::IMediaPipeline::MediaSourceVideo>(mimeType, m_hasDrm, width, height,
                                                                                    alignment, format, codecData);
    }
    else
    {
        GST_ERROR_OBJECT(m_sink,
                         "Empty caps' structure name! Failed to set mime type when constructing video media source");
    }

    return nullptr;
}
