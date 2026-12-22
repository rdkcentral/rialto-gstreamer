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

#define GST_CAT_DEFAULT rialtoGStreamerCat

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

        bool rectangleSettingQueued{false};
        {
            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
            rectangleSettingQueued = m_rectangleSettingQueued.load();
            m_rectangleSettingQueued = false;
        }
        if (rectangleSettingQueued)
        {
            GST_DEBUG_OBJECT(m_sink, "Set queued video rectangle");
            for (;;)
            {
                std::string videoRectangle;
                uint64_t rectangleGeneration{0};
                {
                    std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                    videoRectangle = m_videoRectangle;
                    rectangleGeneration = m_rectangleGeneration.load();
                }
                client->setVideoRectangle(videoRectangle);
                {
                    std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                    if (rectangleGeneration == m_rectangleGeneration.load())
                    {
                        break;
                    }
                }
            }
        }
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
            if (!client)
            {
                GST_ERROR_OBJECT(m_sink, "Failed to attach VIDEO source");
            }
            else
            {
                std::lock_guard<std::mutex> attachmentLock(m_attachmentMutex);
                if (m_isTeardown || m_sourceAttached)
                {
                    break;
                }
                if (!client->attachSource(vsource, RIALTO_MSE_BASE_SINK(m_sink),
                                          PullModePlaybackDelegate::shared_from_this()))
                {
                    GST_ERROR_OBJECT(m_sink, "Failed to attach VIDEO source");
                    break;
                }
                m_sourceAttached = true;

                // check if READY -> PAUSED was requested before source was attached
                if (GST_STATE_NEXT(m_sink) == GST_STATE_PAUSED)
                {
                    client->pause(m_sourceId);
                }
                bool immediateOutputQueued{false};
                bool reportDecodeErrorsQueued{false};
                bool syncmodeStreamingQueued{false};
                bool videoMuteQueued{false};
                {
                    std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                    immediateOutputQueued = m_immediateOutputQueued.load();
                    reportDecodeErrorsQueued = m_reportDecodeErrorsQueued.load();
                    syncmodeStreamingQueued = m_syncmodeStreamingQueued.load();
                    videoMuteQueued = m_videoMuteQueued.load();
                    m_immediateOutputQueued = false;
                    m_reportDecodeErrorsQueued = false;
                    m_syncmodeStreamingQueued = false;
                    m_videoMuteQueued = false;
                }
                if (immediateOutputQueued)
                {
                    GST_DEBUG_OBJECT(m_sink, "Set queued immediate-output");
                    for (;;)
                    {
                        bool immediateOutput{false};
                        uint64_t generation{0};
                        {
                            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                            immediateOutput = m_immediateOutput.load();
                            generation = m_immediateOutputGeneration.load();
                        }
                        if (!client->setImmediateOutput(m_sourceId, immediateOutput))
                        {
                            GST_ERROR_OBJECT(m_sink, "Could not set immediate-output");
                        }
                        std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                        if (generation == m_immediateOutputGeneration.load())
                        {
                            break;
                        }
                    }
                }
                if (reportDecodeErrorsQueued)
                {
                    GST_DEBUG_OBJECT(m_sink, "Set queued report-decode-errors");
                    for (;;)
                    {
                        bool reportDecodeErrors{false};
                        uint64_t generation{0};
                        {
                            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                            reportDecodeErrors = m_reportDecodeErrors.load();
                            generation = m_reportDecodeErrorsGeneration.load();
                        }
                        if (!client->setReportDecodeErrors(m_sourceId, reportDecodeErrors))
                        {
                            GST_ERROR_OBJECT(m_sink, "Could not set report-decode-errors");
                        }
                        std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                        if (generation == m_reportDecodeErrorsGeneration.load())
                        {
                            break;
                        }
                    }
                }
                if (syncmodeStreamingQueued)
                {
                    GST_DEBUG_OBJECT(m_sink, "Set queued syncmode-streaming");
                    for (;;)
                    {
                        bool syncmodeStreaming{false};
                        uint64_t generation{0};
                        {
                            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                            syncmodeStreaming = m_syncmodeStreaming.load();
                            generation = m_syncmodeStreamingGeneration.load();
                        }
                        if (!client->setStreamSyncMode(m_sourceId, syncmodeStreaming))
                        {
                            GST_ERROR_OBJECT(m_sink, "Could not set syncmode-streaming");
                        }
                        std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                        if (generation == m_syncmodeStreamingGeneration.load())
                        {
                            break;
                        }
                    }
                }
                if (videoMuteQueued)
                {
                    GST_DEBUG_OBJECT(m_sink, "Set queued show-video-window");
                    for (;;)
                    {
                        bool videoMute{false};
                        uint64_t generation{0};
                        {
                            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                            videoMute = m_videoMute.load();
                            generation = m_videoMuteGeneration.load();
                        }
                        client->setMute(videoMute, m_sourceId);
                        std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                        if (generation == m_videoMuteGeneration.load())
                        {
                            break;
                        }
                    }
                }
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

        {
            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
            if (!client)
            {
                // Return the default value and
                // queue a setting event (for the default value) so that it will become true when
                // the client connects...
                GST_DEBUG_OBJECT(m_sink, "Return default rectangle setting, and queue an event to set the default upon "
                                         "client connect");
                m_rectangleSettingQueued = true;
                rectangleValue = m_videoRectangle;
            }
        } // lock released here

        if (client)
        {
            rectangleValue = client->getVideoRectangle();
        }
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
            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
            if (!client)
            {
                // Return the default value and
                // queue a setting event (for the default value) so that it will become true when
                // the client connects...
                GST_DEBUG_OBJECT(m_sink,
                                 "Return default immediate-output setting, and queue an event to set the default "
                                 "upon client connect");
                m_immediateOutputQueued = true;
                immediateOutputValue = m_immediateOutput.load();
            }
            else
            {
                immediateOutputValue = m_immediateOutput.load();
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
    case Property::WindowSet:
    {
        const gchar *rectangle = g_value_get_string(value);
        if (!rectangle)
        {
            GST_WARNING_OBJECT(m_sink, "Rectangle string not valid");
            break;
        }
        std::string videoRectangle{rectangle};
        bool shouldSetRectangle = false;
        {
            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
            m_videoRectangle = videoRectangle;
            m_rectangleGeneration.fetch_add(1);
            if (!client)
            {
                GST_DEBUG_OBJECT(m_sink, "Rectangle setting enqueued");
                m_rectangleSettingQueued = true;
            }
            else
            {
                shouldSetRectangle = true;
            }
        } // lock released here

        if (shouldSetRectangle)
        {
            client->setVideoRectangle(videoRectangle);
        }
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
        {
            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
            m_reportDecodeErrors = reportDecodeErrors;
            m_reportDecodeErrorsGeneration.fetch_add(1);
            if (!client)
            {
                GST_DEBUG_OBJECT(m_sink, "Report decode errors setting enqueued");
                m_reportDecodeErrorsQueued = true;
            }
        }
        if (client)
        {
            if (!client->setReportDecodeErrors(m_sourceId, reportDecodeErrors))
            {
                GST_ERROR_OBJECT(m_sink, "Could not set report-decode-errors");
            }
        }
        break;
    }
    case Property::ImmediateOutput:
    {
        bool immediateOutput = (g_value_get_boolean(value) != FALSE);
        bool shouldSetImmediateOutput = false;
        {
            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
            m_immediateOutput = immediateOutput;
            m_immediateOutputGeneration.fetch_add(1);
            setParkImmediateOutput(immediateOutput);
            if (!client)
            {
                GST_DEBUG_OBJECT(m_sink, "Immediate output setting enqueued");
                m_immediateOutputQueued = true;
            }
            else
            {
                shouldSetImmediateOutput = true;
            }
        } // lock released here

        if (shouldSetImmediateOutput)
        {
            if (!client->setImmediateOutput(m_sourceId, immediateOutput))
            {
                GST_ERROR_OBJECT(m_sink, "Could not set immediate-output");
            }
        }
        break;
    }
    case Property::SyncmodeStreaming:
    {
        bool syncmodeStreaming = (g_value_get_boolean(value) != FALSE);
        bool shouldSetSyncMode = false;
        {
            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
            m_syncmodeStreaming = syncmodeStreaming;
            m_syncmodeStreamingGeneration.fetch_add(1);
            if (!client)
            {
                GST_DEBUG_OBJECT(m_sink, "Syncmode streaming setting enqueued");
                m_syncmodeStreamingQueued = true;
            }
            else
            {
                shouldSetSyncMode = true;
            }
        } // lock released here

        if (shouldSetSyncMode)
        {
            if (!client->setStreamSyncMode(m_sourceId, syncmodeStreaming))
            {
                GST_ERROR_OBJECT(m_sink, "Could not set syncmode-streaming");
            }
        }
        break;
    }
    case Property::ShowVideoWindow:
    {
        bool videoMute = (g_value_get_boolean(value) == FALSE);
        bool shouldSetMute = false;
        {
            std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
            m_videoMute = videoMute;
            m_videoMuteGeneration.fetch_add(1);
            if (!client || !m_sourceAttached)
            {
                GST_DEBUG_OBJECT(m_sink, "Show video window setting enqueued");
                m_videoMuteQueued = true;
            }
            else
            {
                shouldSetMute = true;
            }
        } // lock released here

        if (shouldSetMute)
        {
            client->setMute(videoMute, m_sourceId);
        }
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
