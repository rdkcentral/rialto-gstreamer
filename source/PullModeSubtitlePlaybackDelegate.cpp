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

#include "PullModeSubtitlePlaybackDelegate.h"
#include "GstreamerCatLog.h"

#define GST_CAT_DEFAULT rialtoGStreamerCat

PullModeSubtitlePlaybackDelegate::PullModeSubtitlePlaybackDelegate(GstElement *sink) : PullModePlaybackDelegate(sink)
{
    m_mediaSourceType = firebolt::rialto::MediaSourceType::SUBTITLE;
    m_isAsync = false;
}

bool PullModeSubtitlePlaybackDelegate::isAttachmentFailed() const
{
    std::lock_guard<std::mutex> lock(m_propertyMutex);
    return m_attachmentFailed.load();
}

GstStateChangeReturn PullModeSubtitlePlaybackDelegate::changeState(GstStateChange transition)
{
    switch (transition)
    {
    case GST_STATE_CHANGE_READY_TO_PAUSED:
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        m_attachmentFailed = false;
    }
        if (!attachToMediaClientAndSetStreamsNumber())
        {
            return GST_STATE_CHANGE_FAILURE;
        }
        break;
    case GST_STATE_CHANGE_PAUSED_TO_PLAYING:
        if (isAttachmentFailed() || !m_sourceAttached)
        {
            return GST_STATE_CHANGE_SUCCESS;
        }
        break;
    case GST_STATE_CHANGE_PLAYING_TO_PAUSED:
        if (isAttachmentFailed() || !m_sourceAttached)
        {
            return GST_STATE_CHANGE_SUCCESS;
        }
        break;
    default:
        break;
    }
    return PullModePlaybackDelegate::changeState(transition);
}

gboolean PullModeSubtitlePlaybackDelegate::handleEvent(GstPad *pad, GstObject *parent, GstEvent *event)
{
    const GstEventType eventType{GST_EVENT_TYPE(event)};
    switch (eventType)
    {
    case GST_EVENT_EOS:
        if (isAttachmentFailed() || !m_sourceAttached)
        {
            uint64_t eosGeneration{0};
            bool shouldHandleEos{false};
            {
                std::lock_guard<std::mutex> publishLock(m_eosPublishMutex);
                std::lock_guard<std::mutex> sinkLock(m_sinkMutex);
                if (!m_isSinkFlushOngoing && !m_isServerFlushOngoing)
                {
                    eosGeneration = m_eosGeneration.fetch_add(1) + 1;
                    m_isEos = true;
                    shouldHandleEos = true;
                }
            }
            if (shouldHandleEos)
            {
                completePausedTransitionAndHandleEos(eosGeneration);
            }
            else
            {
                GST_WARNING_OBJECT(m_sink, "Skip handling EOS while flushing");
            }
            gst_event_unref(event);
            return TRUE;
        }
        break;
    case GST_EVENT_CAPS:
    {
        GstCaps *caps;
        gst_event_parse_caps(event, &caps);
        if (isAttachmentFailed())
        {
            GST_INFO_OBJECT(m_sink, "Subtitle attachment already failed. Skip calling attachSource");
            break;
        }
        if (m_sourceAttached)
        {
            GST_INFO_OBJECT(m_sink, "Source already attached. Skip calling attachSource");
            break;
        }

        GST_INFO_OBJECT(m_sink, "Attaching SUBTITLE source with caps %" GST_PTR_FORMAT, caps);

        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> subtitleSource{createMediaSource(caps)};
        if (subtitleSource)
        {
            std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
            if (!client)
            {
                GST_INFO_OBJECT(m_sink, "Deferring SUBTITLE attachment until client is available");
                break;
            }
            std::lock_guard<std::mutex> attachmentLock(m_attachmentMutex);
            if (m_isTeardown || m_sourceAttached)
            {
                break;
            }
            {
                std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                m_isSourceAttachmentInProgress = true;
            }
            if (!client->attachSource(subtitleSource, RIALTO_MSE_BASE_SINK(m_sink),
                                      PullModePlaybackDelegate::shared_from_this()))
            {
                GST_ERROR_OBJECT(m_sink, "Failed to attach SUBTITLE source");
                {
                    std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                    m_attachmentFailed = true;
                    m_isMuteQueued = false;
                    m_queuedOffset.reset();
                    m_isSourceAttachmentInProgress = false;
                }
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_isTextTrackIdentifierQueued = false;
                }
                completePausedTransition();
            }
            else
            {
                m_sourceAttached = true;
                bool isMuteQueued{false};
                std::optional<int64_t> queuedOffset;
                {
                    std::lock_guard<std::mutex> lock(m_propertyMutex);
                    isMuteQueued = m_isMuteQueued;
                    queuedOffset = m_queuedOffset;
                    m_isMuteQueued = false;
                    m_queuedOffset.reset();
                }

                if (isMuteQueued)
                {
                    for (;;)
                    {
                        bool isMuted{false};
                        uint64_t muteGeneration{0};
                        {
                            std::lock_guard<std::mutex> lock(m_propertyMutex);
                            isMuted = m_isMuted.load();
                            muteGeneration = m_muteGeneration.load();
                            m_isMuteQueued = false;
                        }
                        client->setMute(isMuted, m_sourceId);
                        std::lock_guard<std::mutex> lock(m_propertyMutex);
                        if (muteGeneration == m_muteGeneration.load())
                        {
                            break;
                        }
                    }
                }

                if (queuedOffset)
                {
                    GST_DEBUG_OBJECT(m_sink, "Setting subtitle offset to: %" GST_TIME_FORMAT,
                                     GST_TIME_ARGS(queuedOffset.value()));
                    client->setSubtitleOffset(m_sourceId, queuedOffset.value());
                }
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    const bool isTextTrackQueued{m_isTextTrackIdentifierQueued};
                    const std::string textTrackIdentifier{m_textTrackIdentifier};
                    m_isTextTrackIdentifierQueued = false;
                    if (isTextTrackQueued)
                    {
                        client->setTextTrackIdentifier(textTrackIdentifier);
                    }
                }
                for (;;)
                {
                    {
                        std::lock_guard<std::mutex> lock(m_propertyMutex);
                        queuedOffset = m_queuedOffset;
                        m_queuedOffset.reset();
                        if (!queuedOffset)
                        {
                            m_isSourceAttachmentInProgress = false;
                        }
                    }
                    if (!queuedOffset)
                    {
                        break;
                    }
                    GST_DEBUG_OBJECT(m_sink, "Applying subtitle offset queued during attachment: %" GST_TIME_FORMAT,
                                     GST_TIME_ARGS(queuedOffset.value()));
                    client->setSubtitleOffset(m_sourceId, queuedOffset.value());
                }

                // check if READY -> PAUSED was requested before source was attached
                if (GST_STATE_NEXT(m_sink) == GST_STATE_PAUSED)
                {
                    client->pause(m_sourceId);
                }
            }
        }
        else
        {
            GST_ERROR_OBJECT(m_sink, "Failed to create SUBTITLE source");
        }

        break;
    }
    case GST_EVENT_CUSTOM_DOWNSTREAM:
    case GST_EVENT_CUSTOM_DOWNSTREAM_OOB:
    {
        if (gst_event_has_name(event, "set-pts-offset"))
        {
            GST_DEBUG_OBJECT(m_sink, "Set pts offset event received");
            const GstStructure *structure{gst_event_get_structure(event)};
            guint64 ptsOffset{GST_CLOCK_TIME_NONE};
            if (gst_structure_get_uint64(structure, "pts-offset", &ptsOffset) == TRUE)
            {
                std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
                int32_t sourceId{-1};
                bool shouldSetOffset{false};
                {
                    std::lock_guard<std::mutex> propertyLock(m_propertyMutex);
                    if (m_attachmentFailed || m_isTeardown)
                    {
                        break;
                    }
                    if (!client || !m_sourceAttached || m_isSourceAttachmentInProgress)
                    {
                        GST_DEBUG_OBJECT(m_sink, "offset setting enqueued");
                        m_queuedOffset = static_cast<int64_t>(ptsOffset);
                    }
                    else
                    {
                        sourceId = m_sourceId;
                        shouldSetOffset = true;
                    }
                }
                if (shouldSetOffset)
                {
                    GST_DEBUG_OBJECT(m_sink, "Setting subtitle offset to: %" GST_TIME_FORMAT, GST_TIME_ARGS(ptsOffset));
                    client->setSubtitleOffset(sourceId, ptsOffset);
                }
            }
            else
            {
                GST_WARNING_OBJECT(m_sink, "Unable to set pts offset. Value not present");
            }
        }
        break;
    }
    default:
        break;
    }
    const gboolean result{PullModePlaybackDelegate::handleEvent(pad, parent, event)};
    if (result && eventType == GST_EVENT_FLUSH_STOP && isAttachmentFailed())
    {
        completePausedTransition();
    }
    return result;
}

void PullModeSubtitlePlaybackDelegate::getProperty(const Property &type, GValue *value)
{
    std::shared_ptr<GStreamerMSEMediaPlayerClient> client{m_mediaPlayerManager.getMediaPlayerClient()};

    switch (type)
    {
    case Property::Mute:
    {
        if (!client || !m_sourceAttached)
        {
            g_value_set_boolean(value, m_isMuted);
            return;
        }
        g_value_set_boolean(value, client->getMute(m_sourceId));
        break;
    }
    case Property::TextTrackIdentifier:
    {
        std::string textTrackIdentifier;
        bool getFromBackend{false};
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!client || !m_sourceAttached)
            {
                textTrackIdentifier = m_textTrackIdentifier;
            }
            else
            {
                getFromBackend = true;
            }
        }
        if (getFromBackend)
        {
            textTrackIdentifier = client->getTextTrackIdentifier();
        }
        g_value_set_string(value, textTrackIdentifier.c_str());

        break;
    }
    case Property::WindowId:
    {
        g_value_set_uint(value, m_videoId);
        break;
    }
    case Property::Async:
    {
        g_value_set_boolean(value, m_isAsync);
        break;
    }
    default:
    {
        PullModePlaybackDelegate::getProperty(type, value);
        break;
    }
    }
}

void PullModeSubtitlePlaybackDelegate::setProperty(const Property &type, const GValue *value)
{
    std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();

    switch (type)
    {
    case Property::Mute:
    {
        bool isMuted{false};
        {
            std::unique_lock lock{m_propertyMutex};
            m_isMuted = g_value_get_boolean(value);
            isMuted = m_isMuted.load();
            m_muteGeneration.fetch_add(1);
            if (!client || !m_sourceAttached)
            {
                m_isMuteQueued = true;
                return;
            }
        }

        client->setMute(isMuted, m_sourceId);
        break;
    }
    case Property::TextTrackIdentifier:
    {
        const gchar *textTrackIdentifier = g_value_get_string(value);
        if (!textTrackIdentifier)
        {
            GST_WARNING_OBJECT(m_sink, "TextTrackIdentifier string not valid");
            break;
        }

        std::string queuedTextTrackIdentifier{textTrackIdentifier};
        std::lock_guard<std::mutex> lock(m_mutex);
        m_textTrackIdentifier = queuedTextTrackIdentifier;
        if (!client || !m_sourceAttached)
        {
            GST_DEBUG_OBJECT(m_sink, "Text track identifier setting enqueued");
            m_isTextTrackIdentifierQueued = true;
        }
        else
        {
            client->setTextTrackIdentifier(queuedTextTrackIdentifier);
        }

        break;
    }
    case Property::WindowId:
    {
        m_videoId = g_value_get_uint(value);
        break;
    }
    case Property::Async:
    {
        m_isAsync = g_value_get_boolean(value);
        break;
    }
    default:
    {
        PullModePlaybackDelegate::setProperty(type, value);
        break;
    }
    }
}

void PullModeSubtitlePlaybackDelegate::handleQos(uint64_t processed, uint64_t dropped) const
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
PullModeSubtitlePlaybackDelegate::createMediaSource(GstCaps *caps) const
{
    GstStructure *structure = gst_caps_get_structure(caps, 0);
    const gchar *mimeName = gst_structure_get_name(structure);
    if (mimeName)
    {
        std::string mimeType{};
        if (g_str_has_prefix(mimeName, "text/vtt") || g_str_has_prefix(mimeName, "application/x-subtitle-vtt"))
        {
            mimeType = "text/vtt";
        }
        else if (g_str_has_prefix(mimeName, "application/ttml+xml"))
        {
            mimeType = "text/ttml";
        }
        else if (g_str_has_prefix(mimeName, "closedcaption/x-cea-608") ||
                 g_str_has_prefix(mimeName, "closedcaption/x-cea-708") ||
                 g_str_has_prefix(mimeName, "application/x-cea-608") ||
                 g_str_has_prefix(mimeName, "application/x-cea-708") ||
                 g_str_has_prefix(mimeName, "application/x-subtitle-cc"))
        {
            mimeType = "text/cc";
        }
        else
        {
            mimeType = mimeName;
        }

        GST_INFO_OBJECT(m_sink, "%s subtitle media source created", mimeType.c_str());

        std::string textTrackIdentifierCopy;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            textTrackIdentifierCopy = m_textTrackIdentifier;
        }

        return std::make_unique<firebolt::rialto::IMediaPipeline::MediaSourceSubtitle>(mimeType, textTrackIdentifierCopy);
    }
    else
    {
        GST_ERROR_OBJECT(m_sink,
                         "Empty caps' structure name! Failed to set mime type when constructing subtitle media source");
    }

    return nullptr;
}