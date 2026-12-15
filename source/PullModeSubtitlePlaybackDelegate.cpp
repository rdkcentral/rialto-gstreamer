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

GstStateChangeReturn PullModeSubtitlePlaybackDelegate::changeState(GstStateChange transition)
{
    switch (transition)
    {
    case GST_STATE_CHANGE_READY_TO_PAUSED:
    {
        if (!attachToMediaClientAndSetStreamsNumber())
        {
            return GST_STATE_CHANGE_FAILURE;
        }
        std::unique_lock lock{m_mutex};
        ++m_attachmentGeneration;
        m_acceptingAttachments = true;
        break;
    }
    case GST_STATE_CHANGE_PAUSED_TO_READY:
    case GST_STATE_CHANGE_READY_TO_NULL:
    {
        std::unique_lock lock{m_mutex};
        ++m_attachmentGeneration;
        m_acceptingAttachments = false;
        break;
    }
    default:
        break;
    }
    return PullModePlaybackDelegate::changeState(transition);
}

gboolean PullModeSubtitlePlaybackDelegate::handleEvent(GstPad *pad, GstObject *parent, GstEvent *event)
{
    switch (GST_EVENT_TYPE(event))
    {
    case GST_EVENT_CAPS:
    {
        GstCaps *caps;
        gst_event_parse_caps(event, &caps);
        uint64_t attachmentGeneration{0};
        {
            std::unique_lock lock{m_mutex};
            if (!m_acceptingAttachments)
            {
                break;
            }
            attachmentGeneration = m_attachmentGeneration.load();
            if (m_sourceAttached)
            {
                GST_INFO_OBJECT(m_sink, "Source already attached. Skip calling attachSource");
                break;
            }
        }

        GST_INFO_OBJECT(m_sink, "Attaching SUBTITLE source with caps %" GST_PTR_FORMAT, caps);

        std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> subtitleSource{createMediaSource(caps)};
        if (subtitleSource)
        {
            std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
            const auto attachmentIsCurrent = [this, attachmentGeneration]()
            {
                std::unique_lock lock{m_mutex};
                return m_acceptingAttachments.load() && attachmentGeneration == m_attachmentGeneration.load();
            };
            if ((!client) ||
                (!client->attachSource(subtitleSource, RIALTO_MSE_BASE_SINK(m_sink),
                                       PullModePlaybackDelegate::shared_from_this(), attachmentIsCurrent, true)))
            {
                GST_ERROR_OBJECT(m_sink, "Failed to attach SUBTITLE source");
            }
            else
            {
                const int32_t attachedSourceId{subtitleSource->getId()};
                bool attachmentCompleted{false};
                std::optional<bool> appliedMute;
                std::optional<std::string> appliedTextTrackIdentifier;
                std::optional<int64_t> appliedOffset;
                while (!attachmentCompleted)
                {
                    while (true)
                    {
                        std::optional<bool> queuedMute;
                        std::optional<std::string> queuedTextTrackIdentifier;
                        std::optional<int64_t> queuedOffset;
                        {
                            std::unique_lock lock{m_mutex};
                            if (!m_acceptingAttachments.load() || attachmentGeneration != m_attachmentGeneration.load())
                            {
                                GST_DEBUG_OBJECT(m_sink, "Subtitle attachment invalidated by state transition");
                                break;
                            }
                            if (m_isMuteQueued.load())
                            {
                                const bool muteValue{m_isMuted.load()};
                                if (!appliedMute || *appliedMute != muteValue)
                                {
                                    queuedMute = muteValue;
                                }
                            }
                            if (m_isTextTrackIdentifierQueued)
                            {
                                if (!appliedTextTrackIdentifier || *appliedTextTrackIdentifier != m_textTrackIdentifier)
                                {
                                    queuedTextTrackIdentifier = m_textTrackIdentifier;
                                }
                            }
                            if (m_queuedOffset && (!appliedOffset || *appliedOffset != *m_queuedOffset))
                            {
                                queuedOffset = m_queuedOffset;
                            }

                            const bool muteApplied{!m_isMuteQueued.load() ||
                                                   (appliedMute && *appliedMute == m_isMuted.load())};
                            const bool textTrackIdentifierApplied{
                                !m_isTextTrackIdentifierQueued ||
                                (appliedTextTrackIdentifier && *appliedTextTrackIdentifier == m_textTrackIdentifier)};
                            const bool offsetApplied{!m_queuedOffset ||
                                                     (appliedOffset && *appliedOffset == *m_queuedOffset)};
                            if (muteApplied && textTrackIdentifierApplied && offsetApplied)
                            {
                                break;
                            }
                        }

                        if (queuedMute)
                        {
                            client->setMute(*queuedMute, m_sourceId);
                            appliedMute = queuedMute;
                        }
                        if (queuedTextTrackIdentifier)
                        {
                            client->setTextTrackIdentifier(*queuedTextTrackIdentifier);
                            appliedTextTrackIdentifier = std::move(queuedTextTrackIdentifier);
                        }
                        if (queuedOffset)
                        {
                            GST_DEBUG_OBJECT(m_sink, "Setting subtitle offset to: %" GST_TIME_FORMAT,
                                             GST_TIME_ARGS(queuedOffset.value()));
                            client->setSubtitleOffset(m_sourceId, queuedOffset.value());
                            appliedOffset = queuedOffset;
                        }

                        {
                            std::unique_lock lock{m_mutex};
                            if (!m_acceptingAttachments.load() || attachmentGeneration != m_attachmentGeneration.load())
                            {
                                GST_DEBUG_OBJECT(m_sink, "Subtitle attachment invalidated by state transition");
                                break;
                            }
                        }
                    }

                    if (!attachmentIsCurrent())
                    {
                        break;
                    }

                    const std::optional<bool> completionResult =
                        client->completeSourceAttachment(attachedSourceId,
                                                         [this, attachmentGeneration, &appliedMute,
                                                          &appliedTextTrackIdentifier,
                                                          &appliedOffset](const std::function<void()> &commit)
                                                         {
                                                             std::unique_lock lock{m_mutex};
                                                             if (!m_acceptingAttachments.load() ||
                                                                 attachmentGeneration != m_attachmentGeneration.load())
                                                             {
                                                                 return false;
                                                             }

                                                             const bool muteApplied{
                                                                 !m_isMuteQueued.load() ||
                                                                 (appliedMute && *appliedMute == m_isMuted.load())};
                                                             const bool textTrackIdentifierApplied{
                                                                 !m_isTextTrackIdentifierQueued ||
                                                                 (appliedTextTrackIdentifier &&
                                                                  *appliedTextTrackIdentifier == m_textTrackIdentifier)};
                                                             const bool offsetApplied{
                                                                 !m_queuedOffset ||
                                                                 (appliedOffset && *appliedOffset == *m_queuedOffset)};
                                                             if (!muteApplied || !textTrackIdentifierApplied ||
                                                                 !offsetApplied)
                                                             {
                                                                 return false;
                                                             }

                                                             m_isMuteQueued.store(false);
                                                             m_isTextTrackIdentifierQueued = false;
                                                             m_queuedOffset.reset();
                                                             m_sourceAttached = true;
                                                             commit();
                                                             return true;
                                                         });

                    if (!completionResult)
                    {
                        break;
                    }
                    attachmentCompleted = completionResult.value();

                    if (!attachmentCompleted && !attachmentIsCurrent())
                    {
                        break;
                    }
                }

                if (!attachmentCompleted)
                {
                    client->removeSource(attachedSourceId);
                    break;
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
                std::unique_lock lock{m_sinkMutex};

                std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
                {
                    std::unique_lock queuedLock{m_mutex};
                    if (!client || !m_sourceAttached)
                    {
                        GST_DEBUG_OBJECT(m_sink, "offset setting enqueued");
                        m_queuedOffset = static_cast<int64_t>(ptsOffset);
                        break;
                    }
                }

                GST_DEBUG_OBJECT(m_sink, "Setting subtitle offset to: %" GST_TIME_FORMAT, GST_TIME_ARGS(ptsOffset));
                client->setSubtitleOffset(m_sourceId, ptsOffset);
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
    return PullModePlaybackDelegate::handleEvent(pad, parent, event);
}

void PullModeSubtitlePlaybackDelegate::getProperty(const Property &type, GValue *value)
{
    std::shared_ptr<GStreamerMSEMediaPlayerClient> client{m_mediaPlayerManager.getMediaPlayerClient()};

    switch (type)
    {
    case Property::Mute:
    {
        if (!client)
        {
            g_value_set_boolean(value, m_isMuted);
            return;
        }
        g_value_set_boolean(value, client->getMute(m_sourceId));
        break;
    }
    case Property::TextTrackIdentifier:
    {
        {
            std::unique_lock lock{m_mutex};
            if (!client)
            {
                g_value_set_string(value, m_textTrackIdentifier.c_str());
                return;
            }
        }
        g_value_set_string(value, client->getTextTrackIdentifier().c_str());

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
        bool muteValue{g_value_get_boolean(value) != FALSE};
        {
            std::lock_guard lock{m_mutex};
            m_isMuted = muteValue;
            if (!client || !m_sourceAttached)
            {
                m_isMuteQueued.store(true);
                return;
            }
        }

        while (true)
        {
            client->setMute(muteValue, m_sourceId);

            std::unique_lock lock{m_mutex};
            const bool latestMute{m_isMuted.load()};
            if (muteValue == latestMute)
            {
                break;
            }
            muteValue = latestMute;
        }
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

        std::string textTrackIdentifierToApply{textTrackIdentifier};
        {
            std::unique_lock lock{m_mutex};
            m_textTrackIdentifier = textTrackIdentifierToApply;
            if (!client || !m_sourceAttached)
            {
                GST_DEBUG_OBJECT(m_sink, "Text track identifier setting enqueued");
                m_isTextTrackIdentifierQueued = true;
                break;
            }
        }

        while (true)
        {
            client->setTextTrackIdentifier(textTrackIdentifierToApply);

            std::unique_lock lock{m_mutex};
            if (textTrackIdentifierToApply == m_textTrackIdentifier)
            {
                break;
            }
            textTrackIdentifierToApply = m_textTrackIdentifier;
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

        // Access m_textTrackIdentifier with mutex held to avoid data race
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