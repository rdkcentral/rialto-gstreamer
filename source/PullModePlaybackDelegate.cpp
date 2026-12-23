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

#include "PullModePlaybackDelegate.h"
#include "ControlBackend.h"
#include "GStreamerMSEUtils.h"
#include "GstreamerCatLog.h"
#include "RialtoGStreamerMSEBaseSink.h"
#include "RialtoGStreamerMSEBaseSinkPrivate.h"

#define GST_CAT_DEFAULT rialtoGStreamerCat

namespace
{
GstObject *getOldestGstBinParent(GstElement *element)
{
    GstObject *parent = gst_object_get_parent(GST_OBJECT_CAST(element));
    GstObject *result = GST_OBJECT_CAST(element);
    if (parent)
    {
        if (GST_IS_BIN(parent))
        {
            result = getOldestGstBinParent(GST_ELEMENT_CAST(parent));
        }
        gst_object_unref(parent);
    }

    return result;
}

unsigned getGstPlayFlag(const char *nick)
{
    GFlagsClass *flagsClass = static_cast<GFlagsClass *>(g_type_class_ref(g_type_from_name("GstPlayFlags")));
    GFlagsValue *flag = g_flags_get_value_by_nick(flagsClass, nick);
    const unsigned kResult{flag ? flag->value : 0};
    g_type_class_unref(flagsClass);
    return kResult;
}

bool getNStreamsFromParent(GstObject *parentObject, gint &n_video, gint &n_audio, gint &n_text)
{
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(parentObject), "n-video") &&
        g_object_class_find_property(G_OBJECT_GET_CLASS(parentObject), "n-audio") &&
        g_object_class_find_property(G_OBJECT_GET_CLASS(parentObject), "n-text"))
    {
        g_object_get(parentObject, "n-video", &n_video, "n-audio", &n_audio, "n-text", &n_text, nullptr);

        if (g_object_class_find_property(G_OBJECT_GET_CLASS(parentObject), "flags"))
        {
            guint flags = 0;
            g_object_get(parentObject, "flags", &flags, nullptr);
            n_video = (flags & getGstPlayFlag("video")) ? n_video : 0;
            n_audio = (flags & getGstPlayFlag("audio")) ? n_audio : 0;
            n_text = (flags & getGstPlayFlag("text")) ? n_text : 0;
        }

        return true;
    }

    return false;
}
} // namespace

PullModePlaybackDelegate::PullModePlaybackDelegate(GstElement *sink) : m_sink{sink}
{
    m_sinkPad = RIALTO_MSE_BASE_SINK(sink)->priv->m_sinkPad;
    gst_segment_init(&m_lastSegment, GST_FORMAT_TIME);
}

void PullModePlaybackDelegate::createControlBackend()
{
    if (!m_rialtoControlClient)
    {
        m_rialtoControlClient = std::make_unique<firebolt::rialto::client::ControlBackend>(shared_from_this());
    }
}

PullModePlaybackDelegate::~PullModePlaybackDelegate()
{
    if (m_caps)
        gst_caps_unref(m_caps);
    clearBuffersUnlocked();
}

void PullModePlaybackDelegate::clearBuffersUnlocked()
{
    m_isSinkFlushOngoing = true;
    m_parkedPullWakeup.cancel();
    m_needDataCondVariable.notify_all();
    while (!m_samples.empty())
    {
        GstSample *sample = m_samples.front();
        m_samples.pop();
        gst_sample_unref(sample);
    }
    setLastBuffer(nullptr);
}

void PullModePlaybackDelegate::setSourceId(int32_t sourceId)
{
    m_sourceId = sourceId;
}

void PullModePlaybackDelegate::setSourceAttached(bool attached)
{
    m_sourceAttached = attached;
}

void PullModePlaybackDelegate::handleEos()
{
    if (!m_pauseNotificationPending.load() && !m_isPlaybackStateCommitted.load())
    {
        return;
    }

    uint64_t eosGeneration{0};
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        if (m_isSinkFlushOngoing || m_isServerFlushOngoing || m_isTeardown.load())
        {
            return;
        }
        eosGeneration = m_eosGeneration.fetch_add(1) + 1;
        m_isEos = true;
    }
    completePausedTransitionAndHandleEos(eosGeneration);
}

void PullModePlaybackDelegate::handleFlushCompleted()
{
    GST_INFO_OBJECT(m_sink, "Flush completed");
    std::unique_lock<std::mutex> lock(m_sinkMutex);
    m_isServerFlushOngoing = false;
    m_isTimeResetOngoing = false;
}

void PullModePlaybackDelegate::handleStateChanged(firebolt::rialto::PlaybackState state)
{
    if (state == firebolt::rialto::PlaybackState::PAUSED && m_isStateCommitNeeded.load())
    {
        m_pauseNotificationPending = true;
    }

    struct CallbackData
    {
        std::shared_ptr<PullModePlaybackDelegate> delegate;
        firebolt::rialto::PlaybackState state;
        uint64_t transitionGeneration;
    };
    auto *callbackData = new CallbackData{shared_from_this(), state, m_transitionGeneration.load()};
    gst_element_call_async(
        m_sink,
        [](GstElement *element, gpointer userData)
        {
            auto *data = static_cast<CallbackData *>(userData);
            bool completed{false};
            bool retryPlaying{false};
            GST_STATE_LOCK(element);
            if (data->delegate->m_transitionGeneration.load() == data->transitionGeneration &&
                !data->delegate->m_isTeardown.load() && data->delegate->m_isStateCommitNeeded)
            {
                GstState current = GST_STATE(element);
                GstState next = GST_STATE_NEXT(element);
                GstState pending = GST_STATE_PENDING(element);
                GstState postNext = next == pending ? GST_STATE_VOID_PENDING : pending;

                if ((data->state == firebolt::rialto::PlaybackState::PAUSED && next == GST_STATE_PAUSED) ||
                    (data->state == firebolt::rialto::PlaybackState::PLAYING && next == GST_STATE_PLAYING))
                {
                    GST_STATE(element) = next;
                    GST_STATE_NEXT(element) = postNext;
                    GST_STATE_PENDING(element) = GST_STATE_VOID_PENDING;
                    GST_STATE_RETURN(element) = GST_STATE_CHANGE_SUCCESS;
                    gst_element_post_message(element, gst_message_new_state_changed(GST_OBJECT_CAST(element), current,
                                                                                    next, pending));
                    GST_STATE_BROADCAST(element);
                    completed = true;
                    if (data->state == firebolt::rialto::PlaybackState::PAUSED ||
                        data->state == firebolt::rialto::PlaybackState::PLAYING)
                    {
                        data->delegate->m_isPlaybackStateCommitted = true;
                    }
                    if (data->state == firebolt::rialto::PlaybackState::PAUSED)
                    {
                        data->delegate->m_pauseNotificationPending = false;
                    }
                }
                else if (data->state == firebolt::rialto::PlaybackState::PAUSED && current == GST_STATE_PAUSED &&
                         next == GST_STATE_PLAYING)
                {
                    retryPlaying = true;
                }
            }
            if (completed)
            {
                data->delegate->postAsyncDone();
            }
            GST_STATE_UNLOCK(element);
            if (retryPlaying && data->delegate->m_transitionGeneration.load() == data->transitionGeneration &&
                !data->delegate->m_isTeardown.load())
            {
                data->delegate->changeState(GST_STATE_CHANGE_PAUSED_TO_PLAYING);
            }
        },
        callbackData, [](gpointer userData) { delete static_cast<CallbackData *>(userData); });
}

GstStateChangeReturn PullModePlaybackDelegate::changeState(GstStateChange transition)
{
    GstState current_state = GST_STATE_TRANSITION_CURRENT(transition);
    GstState next_state = GST_STATE_TRANSITION_NEXT(transition);
    GST_INFO_OBJECT(m_sink, "State change: (%s) -> (%s)", gst_element_state_get_name(current_state),
                    gst_element_state_get_name(next_state));

    GstStateChangeReturn status = GST_STATE_CHANGE_SUCCESS;
    std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();

    switch (transition)
    {
    case GST_STATE_CHANGE_NULL_TO_READY:
        if (!m_sinkPad)
        {
            GST_ERROR_OBJECT(m_sink, "Cannot start, because there's no sink pad");
            return GST_STATE_CHANGE_FAILURE;
        }
        if (!m_rialtoControlClient->waitForRunning())
        {
            GST_ERROR_OBJECT(m_sink, "Control: Rialto client cannot reach running state");
            return GST_STATE_CHANGE_FAILURE;
        }
        GST_INFO_OBJECT(m_sink, "Control: Rialto client reached running state");
        break;
    case GST_STATE_CHANGE_READY_TO_PAUSED:
    {
        {
            std::lock_guard<std::mutex> publishLock(m_eosPublishMutex);
            std::lock_guard<std::mutex> sinkLock(m_sinkMutex);
            m_isPlaybackStateCommitted = false;
            m_pauseNotificationPending = false;
            m_transitionGeneration.fetch_add(1);
            m_isTeardown = false;
        }
        if (!client)
        {
            GST_ERROR_OBJECT(m_sink, "Cannot get the media player client object");
            return GST_STATE_CHANGE_FAILURE;
        }

        client->setStopping(false);

        m_isSinkFlushOngoing = false;

        StateChangeResult result = client->pause(m_sourceId);
        if (result == StateChangeResult::SUCCESS_ASYNC || result == StateChangeResult::NOT_ATTACHED)
        {
            // NOT_ATTACHED is not a problem here, because source will be attached later when GST_EVENT_CAPS is received
            if (result == StateChangeResult::NOT_ATTACHED)
            {
                postAsyncStart();
            }
            status = GST_STATE_CHANGE_ASYNC;
        }

        break;
    }
    case GST_STATE_CHANGE_PAUSED_TO_PLAYING:
    {
        if (!client)
        {
            GST_ERROR_OBJECT(m_sink, "Cannot get the media player client object");
            return GST_STATE_CHANGE_FAILURE;
        }

        StateChangeResult result = client->play(m_sourceId);
        if (result == StateChangeResult::SUCCESS_ASYNC)
        {
            status = GST_STATE_CHANGE_ASYNC;
        }
        else if (result == StateChangeResult::SUCCESS_SYNC)
        {
            status = GST_STATE_CHANGE_SUCCESS;
        }
        else if (result == StateChangeResult::NOT_ATTACHED)
        {
            status = GST_STATE_CHANGE_ASYNC;
        }

        break;
    }
    case GST_STATE_CHANGE_PLAYING_TO_PAUSED:
    {
        if (!client)
        {
            GST_ERROR_OBJECT(m_sink, "Cannot get the media player client object");
            return GST_STATE_CHANGE_FAILURE;
        }

        StateChangeResult result = client->pause(m_sourceId);
        if (result == StateChangeResult::SUCCESS_ASYNC)
        {
            status = GST_STATE_CHANGE_ASYNC;
        }
        else if (result == StateChangeResult::NOT_ATTACHED)
        {
            GST_ERROR_OBJECT(m_sink, "Failed to change state to paused");
            return GST_STATE_CHANGE_FAILURE;
        }

        break;
    }
    case GST_STATE_CHANGE_PAUSED_TO_READY:
    {
        std::lock_guard<std::mutex> publishLock(m_eosPublishMutex);
        std::lock_guard<std::mutex> sinkLock(m_sinkMutex);
        m_isTeardown = true;
    }
        if (!client)
        {
            GST_ERROR_OBJECT(m_sink, "Cannot get the media player client object");
            return GST_STATE_CHANGE_FAILURE;
        }

        client->setStopping(true);

        if (m_isStateCommitNeeded)
        {
            GST_DEBUG_OBJECT(m_sink, "Sending async_done in PAUSED->READY transition");
            postAsyncDone();
        }

        client->removeSource(m_sourceId, RIALTO_MSE_BASE_SINK(m_sink));
        {
            std::lock_guard<std::mutex> lock(m_sinkMutex);
            clearBuffersUnlocked();
            m_sourceAttached = false;
        }
        break;
    case GST_STATE_CHANGE_READY_TO_NULL:
        m_isTeardown = true;
        // Playback will be stopped once all sources are finished and ref count
        // of the media pipeline object reaches 0
        m_mediaPlayerManager.releaseMediaPlayerClient();
        m_rialtoControlClient->removeControlBackend();
        break;
    default:
        break;
    }

    return status;
}

void PullModePlaybackDelegate::handleError(const std::string &message, gint code)
{
    GError *gError{g_error_new_literal(GST_STREAM_ERROR, code, message.c_str())};
    gst_element_post_message(GST_ELEMENT_CAST(m_sink),
                             gst_message_new_error(GST_OBJECT_CAST(m_sink), gError, message.c_str()));
    g_error_free(gError);
}

void PullModePlaybackDelegate::notifyApplicationState(firebolt::rialto::ApplicationState state)
{
    if (state == firebolt::rialto::ApplicationState::UNKNOWN)
    {
        GST_WARNING_OBJECT(m_sink, "Rialto control sent unknown application state");
        handleError("Rialto client reached unknown application state");
    }
}

void PullModePlaybackDelegate::postAsyncStart()
{
    m_isStateCommitNeeded = true;
    gst_element_post_message(GST_ELEMENT_CAST(m_sink), gst_message_new_async_start(GST_OBJECT(m_sink)));
}

bool PullModePlaybackDelegate::completePausedTransitionAndHandleEos(uint64_t eosGeneration)
{
    const uint64_t transitionGeneration{m_transitionGeneration.load()};
    struct CallbackData
    {
        std::shared_ptr<PullModePlaybackDelegate> delegate;
        uint64_t transitionGeneration;
        uint64_t eosGeneration;
    };
    auto *callbackData = new CallbackData{shared_from_this(), transitionGeneration, eosGeneration};
    gst_element_call_async(
        m_sink,
        [](GstElement *element, gpointer userData)
        {
            auto *data = static_cast<CallbackData *>(userData);
            GST_STATE_LOCK(element);
            const bool transitionValid{data->delegate->m_transitionGeneration.load() == data->transitionGeneration &&
                                       !data->delegate->m_isTeardown.load()};
            bool eosValid{false};
            {
                std::lock_guard<std::mutex> sinkLock(data->delegate->m_sinkMutex);
                eosValid = transitionValid && data->delegate->m_eosGeneration.load() == data->eosGeneration &&
                           !data->delegate->m_isSinkFlushOngoing && !data->delegate->m_isServerFlushOngoing;
            }
            const bool pausedValid{GST_STATE(element) == GST_STATE_READY && GST_STATE_NEXT(element) == GST_STATE_PAUSED};
            const bool shouldContinue = transitionValid && eosValid && pausedValid &&
                                        data->delegate->m_isStateCommitNeeded.load();
            GST_STATE_UNLOCK(element);

            if (shouldContinue && data->delegate->m_transitionGeneration.load() == data->transitionGeneration &&
                data->delegate->m_eosGeneration.load() == data->eosGeneration && !data->delegate->m_isTeardown.load())
            {
                data->delegate->m_isStateCommitNeeded = false;
                gst_element_continue_state(element, GST_STATE_CHANGE_SUCCESS);
                gst_element_post_message(element,
                                         gst_message_new_async_done(GST_OBJECT_CAST(element), GST_CLOCK_TIME_NONE));
            }

            bool stateCanPostEos{false};
            GST_STATE_LOCK(element);
            stateCanPostEos = data->delegate->m_transitionGeneration.load() == data->transitionGeneration &&
                              (GST_STATE(element) == GST_STATE_PAUSED || GST_STATE(element) == GST_STATE_PLAYING);
            GST_STATE_UNLOCK(element);

            if (eosValid && stateCanPostEos)
            {
                std::lock_guard<std::mutex> publishLock(data->delegate->m_eosPublishMutex);
                bool postEos{false};
                {
                    std::lock_guard<std::mutex> sinkLock(data->delegate->m_sinkMutex);
                    postEos = data->delegate->m_transitionGeneration.load() == data->transitionGeneration &&
                              !data->delegate->m_isTeardown.load() && !data->delegate->m_isSinkFlushOngoing &&
                              !data->delegate->m_isServerFlushOngoing &&
                              data->delegate->m_eosGeneration.load() == data->eosGeneration &&
                              data->delegate->m_isEos && data->delegate->m_publishedEosGeneration != data->eosGeneration;
                    if (postEos)
                    {
                        data->delegate->m_publishedEosGeneration = data->eosGeneration;
                    }
                }
                if (postEos)
                {
                    gst_element_post_message(element, gst_message_new_eos(GST_OBJECT_CAST(element)));
                }
            }
        },
        callbackData, [](gpointer userData) { delete static_cast<CallbackData *>(userData); });
    return true;
}

void PullModePlaybackDelegate::postAsyncDone()
{
    m_isStateCommitNeeded = false;
    gst_element_post_message(m_sink, gst_message_new_async_done(GST_OBJECT_CAST(m_sink), GST_CLOCK_TIME_NONE));
}

void PullModePlaybackDelegate::clearBuffers()
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    clearBuffersUnlocked();
}

void PullModePlaybackDelegate::invalidatePausedTransition()
{
    m_pausedTransitionGeneration++;
}

bool PullModePlaybackDelegate::completePausedTransition()
{
    if (!m_isStateCommitNeeded.load())
    {
        return false;
    }

    const uint64_t generation = m_pausedTransitionGeneration.load();

    struct CallbackData
    {
        std::shared_ptr<PullModePlaybackDelegate> delegate;
        uint64_t generation;
    };
    auto *callbackData = new CallbackData{shared_from_this(), generation};
    gst_element_call_async(
        m_sink,
        [](GstElement *element, gpointer userData)
        {
            auto *data = static_cast<CallbackData *>(userData);
            GST_STATE_LOCK(element);
            const bool shouldContinue = data->delegate->m_pausedTransitionGeneration.load() == data->generation &&
                                        data->delegate->m_isStateCommitNeeded.load() &&
                                        GST_STATE(element) == GST_STATE_READY &&
                                        GST_STATE_NEXT(element) == GST_STATE_PAUSED;
            if (shouldContinue)
            {
                data->delegate->m_isStateCommitNeeded = false;
                gst_element_continue_state(element, GST_STATE_CHANGE_SUCCESS);
                gst_element_post_message(element,
                                         gst_message_new_async_done(GST_OBJECT_CAST(element), GST_CLOCK_TIME_NONE));
            }
            GST_STATE_UNLOCK(element);
        },
        callbackData, [](gpointer userData) { delete static_cast<CallbackData *>(userData); });
    return true;
}

void PullModePlaybackDelegate::setProperty(const Property &type, const GValue *value)
{
    switch (type)
    {
    case Property::IsSinglePathStream:
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        m_isSinglePathStream = g_value_get_boolean(value) != FALSE;
        break;
    }
    case Property::NumberOfStreams:
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        m_numOfStreams = g_value_get_int(value);
        break;
    }
    case Property::HasDrm:
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        m_hasDrm = g_value_get_boolean(value) != FALSE;
        break;
    }
    case Property::ReportOutputProtection:
    {
        m_reportOutputProtection = g_value_get_boolean(value) != FALSE;
        break;
    }
    case Property::EnableLastSample:
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        m_enableLastSample = g_value_get_boolean(value) != FALSE;
        if (!m_enableLastSample)
        {
            if (m_lastBuffer)
            {
                gst_buffer_unref(m_lastBuffer);
                m_lastBuffer = nullptr;
            }
        }
        break;
    }
    case Property::MetricSubscription:
    {
        const guint flags{g_value_get_flags(value)};
        std::lock_guard<std::mutex> lock(m_metricSubscriptionMutex);
        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if (!client)
        {
            GST_DEBUG_OBJECT(m_sink, "Metric subscription setting enqueued");
            m_queuedMetricSubscription = flags;
        }
        else
        {
            // A direct set is newer than anything still queued, so it must not be replayed on attach
            m_queuedMetricSubscription.reset();
            if (!client->setMetricSubscription(flags))
            {
                GST_ERROR_OBJECT(m_sink, "Could not set metric-subscription");
            }
        }
        break;
    }
    default:
    {
        break;
    }
    }
}

void PullModePlaybackDelegate::getProperty(const Property &type, GValue *value)
{
    switch (type)
    {
    case Property::IsSinglePathStream:
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        g_value_set_boolean(value, m_isSinglePathStream ? TRUE : FALSE);
        break;
    }
    case Property::NumberOfStreams:
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        g_value_set_int(value, m_numOfStreams);
        break;
    }
    case Property::HasDrm:
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        g_value_set_boolean(value, m_hasDrm ? TRUE : FALSE);
        break;
    }
    case Property::ReportOutputProtection:
    {
        g_value_set_boolean(value, m_reportOutputProtection ? TRUE : FALSE);
        break;
    }
    case Property::Stats:
    {
        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if (!client)
        {
            GST_ERROR_OBJECT(m_sink, "Could not get the media player client");
            break;
        }

        guint64 totalVideoFrames{0};
        guint64 droppedVideoFrames{0};
        if (client->getStats(m_sourceId, totalVideoFrames, droppedVideoFrames))
        {
            GstStructure *stats{gst_structure_new("stats", "rendered", G_TYPE_UINT64, totalVideoFrames, "dropped",
                                                  G_TYPE_UINT64, droppedVideoFrames, nullptr)};
            g_value_set_pointer(value, stats);
        }
        else
        {
            GST_ERROR_OBJECT(m_sink, "No stats returned from client");
        }
        break;
    }
    case Property::FrameCounters:
    {
        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if (!client)
        {
            GST_ERROR_OBJECT(m_sink, "Could not get the media player client");
            break;
        }

        FrameCounters counters{};
        if (client->getFrameCounters(m_sourceId, counters))
        {
            GstStructure *frameCounters{gst_structure_new("frame-counters", "rendered", G_TYPE_UINT64,
                                                          counters.renderedFrames, "dropped", G_TYPE_UINT64,
                                                          counters.droppedFrames, "corrupted", G_TYPE_UINT64,
                                                          counters.corruptedFrames, nullptr)};
            g_value_set_pointer(value, frameCounters);
        }
        else
        {
            GST_ERROR_OBJECT(m_sink, "No frame counters returned from client");
        }
        break;
    }
    case Property::EnableLastSample:
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        g_value_set_boolean(value, m_enableLastSample ? TRUE : FALSE);
        break;
    }
    case Property::LastSample:
    {
        // Mutex inside getLastSample function
        gst_value_take_sample(value, getLastSample());
        break;
    }
    case Property::MetricSubscription:
    {
        std::lock_guard<std::mutex> lock(m_metricSubscriptionMutex);
        if (m_queuedMetricSubscription)
        {
            g_value_set_flags(value, *m_queuedMetricSubscription);
        }
        else
        {
            std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
            g_value_set_flags(value, client ? client->getMetricSubscriptionFlags() : 0);
        }
        break;
    }
    default:
    {
        break;
    }
    }
}

std::optional<gboolean> PullModePlaybackDelegate::handleQuery(GstQuery *query) const
{
    GST_DEBUG_OBJECT(m_sink, "handling query '%s'", GST_QUERY_TYPE_NAME(query));
    switch (GST_QUERY_TYPE(query))
    {
    case GST_QUERY_SEEKING:
    {
        if (m_sinkPad && gst_pad_peer_query(m_sinkPad, query))
        {
            return TRUE;
        }
        GstFormat fmt;
        gst_query_parse_seeking(query, &fmt, NULL, NULL, NULL);
        gst_query_set_seeking(query, fmt, FALSE, 0, -1);
        return TRUE;
    }
    case GST_QUERY_POSITION:
    {
        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if (!client)
        {
            return FALSE;
        }
        {
            std::unique_lock<std::mutex> lock(m_sinkMutex);
            if (m_isServerFlushOngoing && m_isTimeResetOngoing)
            {
                GST_WARNING_OBJECT(m_sink, "Position query during server flush and time reset, returning FALSE");
                return FALSE;
            }
        }

        GstFormat fmt;
        gst_query_parse_position(query, &fmt, NULL);
        switch (fmt)
        {
        case GST_FORMAT_TIME:
        {
            gint64 position = client->getPosition(m_sourceId);
            GST_DEBUG_OBJECT(m_sink, "Queried position is %" GST_TIME_FORMAT, GST_TIME_ARGS(position));
            if (position < 0)
            {
                return FALSE;
            }

            gst_query_set_position(query, fmt, position);
            break;
        }
        default:
            break;
        }
        return TRUE;
    }
    case GST_QUERY_SEGMENT:
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        GstFormat format{m_lastSegment.format};
        gint64 start{static_cast<gint64>(gst_segment_to_stream_time(&m_lastSegment, format, m_lastSegment.start))};
        gint64 stop{0};
        if (m_lastSegment.stop == GST_CLOCK_TIME_NONE)
        {
            stop = m_lastSegment.duration;
        }
        else
        {
            stop = gst_segment_to_stream_time(&m_lastSegment, format, m_lastSegment.stop);
        }
        gst_query_set_segment(query, m_lastSegment.rate, format, start, stop);
        return TRUE;
    }
    case GST_QUERY_DURATION:
    {
        GstFormat fmt;
        gst_query_parse_duration(query, &fmt, NULL);
        if (GST_FORMAT_TIME != fmt)
        {
            return FALSE;
        }

        if (m_sinkPad && gst_pad_peer_query(m_sinkPad, query))
        {
            gint64 upstreamDuration{-1};
            gst_query_parse_duration(query, nullptr, &upstreamDuration);
            if (upstreamDuration > 0)
            {
                GST_DEBUG_OBJECT(m_sink, "Duration from upstream is %" GST_TIME_FORMAT, GST_TIME_ARGS(upstreamDuration));
                return TRUE;
            }
        }

        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if (!client)
        {
            return FALSE;
        }
        int64_t duration{-1};
        if (!client->getDuration(duration))
        {
            return FALSE;
        }
        gst_query_set_duration(query, fmt, duration);
        return TRUE;
    }
    default:
        break;
    }
    return std::nullopt;
}

gboolean PullModePlaybackDelegate::handleSendEvent(GstEvent *event)
{
    GST_DEBUG_OBJECT(m_sink, "handling event '%s'", GST_EVENT_TYPE_NAME(event));
    bool shouldForwardUpstream = GST_EVENT_IS_UPSTREAM(event);

    switch (GST_EVENT_TYPE(event))
    {
    case GST_EVENT_SEEK:
    {
        gdouble rate{1.0};
        GstFormat seekFormat{GST_FORMAT_UNDEFINED};
        GstSeekFlags flags{GST_SEEK_FLAG_NONE};
        GstSeekType startType{GST_SEEK_TYPE_NONE}, stopType{GST_SEEK_TYPE_NONE};
        gint64 start{0}, stop{0};
        gst_event_parse_seek(event, &rate, &seekFormat, &flags, &startType, &start, &stopType, &stop);

        if (flags & GST_SEEK_FLAG_FLUSH)
        {
            if (seekFormat == GST_FORMAT_TIME && startType == GST_SEEK_TYPE_END)
            {
                GST_ERROR_OBJECT(m_sink, "GST_SEEK_TYPE_END seek is not supported");
                gst_event_unref(event);
                return FALSE;
            }
            // Update last segment
            if (seekFormat == GST_FORMAT_TIME)
            {
                gboolean update{FALSE};
                std::lock_guard<std::mutex> lock(m_sinkMutex);
                gst_segment_do_seek(&m_lastSegment, rate, seekFormat, flags, startType, start, stopType, stop, &update);
            }
        }
#if GST_CHECK_VERSION(1, 18, 0)
        else if (flags & GST_SEEK_FLAG_INSTANT_RATE_CHANGE)
        {
            gdouble rateMultiplier = rate / m_lastSegment.rate;
            GstEvent *rateChangeEvent = gst_event_new_instant_rate_change(rateMultiplier, (GstSegmentFlags)flags);
            gst_event_set_seqnum(rateChangeEvent, gst_event_get_seqnum(event));
            gst_event_unref(event);
            if (gst_pad_send_event(m_sinkPad, rateChangeEvent) != TRUE)
            {
                GST_ERROR_OBJECT(m_sink, "Sending instant rate change failed.");
                return FALSE;
            }
            return TRUE;
        }
#endif
        else
        {
            GST_WARNING_OBJECT(m_sink, "Seek with flags 0x%X is not supported", flags);
            gst_event_unref(event);
            return FALSE;
        }
        break;
    }
#if GST_CHECK_VERSION(1, 18, 0)
    case GST_EVENT_INSTANT_RATE_SYNC_TIME:
    {
        double rate{0.0};
        GstClockTime runningTime{GST_CLOCK_TIME_NONE}, upstreamRunningTime{GST_CLOCK_TIME_NONE};
        guint32 seqnum = gst_event_get_seqnum(event);
        gst_event_parse_instant_rate_sync_time(event, &rate, &runningTime, &upstreamRunningTime);

        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if ((client) && (m_mediaPlayerManager.hasControl()))
        {
            GST_DEBUG_OBJECT(m_sink, "Instant playback rate change: %.2f", rate);
            m_currentInstantRateChangeSeqnum = seqnum;
            client->setPlaybackRate(rate);
            m_lastPlaybackRate = rate;
        }
        break;
    }
#endif
    default:
        break;
    }

    if (shouldForwardUpstream)
    {
        bool result = gst_pad_push_event(m_sinkPad, event);
        if (!result)
        {
            GST_DEBUG_OBJECT(m_sink, "forwarding upstream event '%s' failed", GST_EVENT_TYPE_NAME(event));
        }

        return result;
    }

    gst_event_unref(event);
    return TRUE;
}

gboolean PullModePlaybackDelegate::handleEvent(GstPad *pad, GstObject *parent, GstEvent *event)
{
    GST_DEBUG_OBJECT(m_sink, "handling event %" GST_PTR_FORMAT, event);
    switch (GST_EVENT_TYPE(event))
    {
    case GST_EVENT_SEGMENT:
    {
        copySegment(event);
        setSegment();
        break;
    }
    case GST_EVENT_EOS:
    {
        m_eosGeneration.fetch_add(1);
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        m_isEos = true;
        m_parkedPullWakeup.wake();
        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if (client)
        {
            client->getFlushAndDataSynchronizer().notifyDataReceived(m_sourceId);
        }
        break;
    }
    case GST_EVENT_CAPS:
    {
        GstCaps *caps;
        gst_event_parse_caps(event, &caps);
        {
            std::lock_guard<std::mutex> lock(m_sinkMutex);
            if (m_caps)
            {
                if (!gst_caps_is_equal(caps, m_caps))
                {
                    gst_caps_unref(m_caps);
                    m_caps = gst_caps_copy(caps);
                }
            }
            else
            {
                m_caps = gst_caps_copy(caps);
            }
        }
        break;
    }
    case GST_EVENT_SINK_MESSAGE:
    {
        GstMessage *message = nullptr;
        gst_event_parse_sink_message(event, &message);

        if (message)
        {
            gst_element_post_message(m_sink, message);
        }

        break;
    }
    case GST_EVENT_CUSTOM_DOWNSTREAM:
    case GST_EVENT_CUSTOM_DOWNSTREAM_OOB:
    {
        if (gst_event_has_name(event, "custom-instant-rate-change"))
        {
            GST_DEBUG_OBJECT(m_sink, "Change rate event received");
            changePlaybackRate(event);
        }
        break;
    }
    case GST_EVENT_FLUSH_START:
    {
        m_eosGeneration.fetch_add(1);
        startFlushing();
        break;
    }
    case GST_EVENT_FLUSH_STOP:
    {
        gboolean resetTime{FALSE};
        gst_event_parse_flush_stop(event, &resetTime);

        stopFlushing(resetTime);
        break;
    }
    case GST_EVENT_STREAM_COLLECTION:
    {
        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if (!client)
        {
            gst_event_unref(event);
            return FALSE;
        }
        int32_t videoStreams{0}, audioStreams{0}, textStreams{0};
        GstStreamCollection *streamCollection{nullptr};
        gst_event_parse_stream_collection(event, &streamCollection);
        guint streamsSize = gst_stream_collection_get_size(streamCollection);
        for (guint i = 0; i < streamsSize; ++i)
        {
            auto *stream = gst_stream_collection_get_stream(streamCollection, i);
            auto type = gst_stream_get_stream_type(stream);
            if (type & GST_STREAM_TYPE_AUDIO)
            {
                ++audioStreams;
            }
            else if (type & GST_STREAM_TYPE_VIDEO)
            {
                ++videoStreams;
            }
            else if (type & GST_STREAM_TYPE_TEXT)
            {
                ++textStreams;
            }
        }
        gst_object_unref(streamCollection);
        client->handleStreamCollection(audioStreams, videoStreams, textStreams);
        client->sendAllSourcesAttachedIfPossible();
        break;
    }
#if GST_CHECK_VERSION(1, 18, 0)
    case GST_EVENT_INSTANT_RATE_CHANGE:
    {
        guint32 seqnum = gst_event_get_seqnum(event);
        if (m_lastInstantRateChangeSeqnum == seqnum || m_currentInstantRateChangeSeqnum.load() == seqnum)
        {
            /* Ignore if we already received the instant-rate-sync-time event from the pipeline */
            GST_DEBUG_OBJECT(m_sink, "Instant rate change event with seqnum %u already handled. Ignoring...", seqnum);
            break;
        }

        m_lastInstantRateChangeSeqnum = seqnum;
        gdouble rate{0.0};
        GstSegmentFlags flags{GST_SEGMENT_FLAG_NONE};
        gst_event_parse_instant_rate_change(event, &rate, &flags);
        GstMessage *msg = gst_message_new_instant_rate_request(GST_OBJECT_CAST(m_sink), rate);
        gst_message_set_seqnum(msg, seqnum);
        gst_element_post_message(m_sink, msg);
        break;
    }
#endif
    default:
        break;
    }

    gst_event_unref(event);

    return TRUE;
}

void PullModePlaybackDelegate::copySegment(GstEvent *event)
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    gst_event_copy_segment(event, &m_lastSegment);
}

void PullModePlaybackDelegate::setSegment()
{
    std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
    if (!client)
    {
        GST_ERROR_OBJECT(m_sink, "Could not get the media player client");
        return;
    }
    const bool kResetTime{m_lastSegment.flags == GST_SEGMENT_FLAG_RESET};
    int64_t position = static_cast<int64_t>(m_lastSegment.start);
    client->setSourcePosition(m_sourceId, position, kResetTime, m_lastSegment.applied_rate, m_lastSegment.stop);

    // Send Playback Rate if it differs from the last rate we applied.
    if (m_mediaPlayerManager.hasControl() && m_lastSegment.rate != m_lastPlaybackRate.load())
    {
        GST_DEBUG_OBJECT(m_sink, "Setting playback rate to %.2f", m_lastSegment.rate);
        client->setPlaybackRate(m_lastSegment.rate);
        m_lastPlaybackRate = m_lastSegment.rate;
    }

    m_segmentSet = true;
}

void PullModePlaybackDelegate::changePlaybackRate(GstEvent *event)
{
    const GstStructure *structure{gst_event_get_structure(event)};
    gdouble playbackRate{1.0};
    if (gst_structure_get_double(structure, "rate", &playbackRate) == TRUE)
    {
        std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
        if (client && m_mediaPlayerManager.hasControl())
        {
            GST_DEBUG_OBJECT(m_sink, "Instant playback rate change: %.2f", playbackRate);
            client->setPlaybackRate(playbackRate);
            m_lastPlaybackRate = playbackRate;
        }
    }
}

void PullModePlaybackDelegate::startFlushing()
{
    std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
    if (client)
    {
        client->getFlushAndDataSynchronizer().waitIfRequired(m_sourceId);
    }
    std::lock_guard<std::mutex> publishLock(m_eosPublishMutex);
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    if (!m_isSinkFlushOngoing)
    {
        GST_INFO_OBJECT(m_sink, "Starting flushing");
        if (m_isEos)
        {
            GST_DEBUG_OBJECT(m_sink, "Flush will clear EOS state.");
            m_isEos = false;
        }
        m_isSinkFlushOngoing = true;
        m_segmentSet = false;
        clearBuffersUnlocked();
    }
}

void PullModePlaybackDelegate::stopFlushing(bool resetTime)
{
    GST_INFO_OBJECT(m_sink, "Stopping flushing");
    flushServer(resetTime);
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    m_isSinkFlushOngoing = false;

    if (resetTime)
    {
        GST_DEBUG_OBJECT(m_sink, "sending reset_time message");
        gst_element_post_message(m_sink, gst_message_new_reset_time(GST_OBJECT_CAST(m_sink), 0));
    }
}

void PullModePlaybackDelegate::flushServer(bool resetTime)
{
    std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
    if (!client)
    {
        GST_ERROR_OBJECT(m_sink, "Could not get the media player client");
        return;
    }

    {
        std::unique_lock<std::mutex> lock(m_sinkMutex);
        m_isServerFlushOngoing = true;
        m_isTimeResetOngoing = true;
    }
    client->flush(m_sourceId, resetTime);
}

GstFlowReturn PullModePlaybackDelegate::handleBuffer(GstBuffer *buffer)
{
    constexpr size_t kMaxInternalBuffersQueueSize = 24;
    GST_LOG_OBJECT(m_sink, "Handling buffer %p with PTS %" GST_TIME_FORMAT, buffer,
                   GST_TIME_ARGS(GST_BUFFER_PTS(buffer)));

    std::unique_lock<std::mutex> lock(m_sinkMutex);

    const auto maxSize = kMaxInternalBuffersQueueSize;
    if (m_samples.size() >= maxSize)
    {
        GST_DEBUG_OBJECT(m_sink, "Waiting for more space in buffers queue");
        m_needDataCondVariable.wait(lock, [this, maxSize]() { return m_samples.size() < maxSize; });
    }

    if (m_isSinkFlushOngoing)
    {
        GST_DEBUG_OBJECT(m_sink, "Discarding buffer which was received during flushing");
        gst_buffer_unref(buffer);
        return GST_FLOW_FLUSHING;
    }

    GstSample *sample = gst_sample_new(buffer, m_caps, &m_lastSegment, nullptr);
    if (sample)
    {
        m_samples.push(sample);
        m_parkedPullWakeup.wake();
    }
    else
        GST_ERROR_OBJECT(m_sink, "Failed to create a sample");

    std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
    if (client)
    {
        client->getFlushAndDataSynchronizer().notifyDataReceived(m_sourceId);
    }

    setLastBuffer(buffer);

    gst_buffer_unref(buffer);

    return GST_FLOW_OK;
}

VideoPullAvailability PullModePlaybackDelegate::prepareVideoPull(std::function<void()> wake,
                                                                 std::weak_ptr<std::atomic<bool>> cancelled)
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    if (!m_parkImmediateOutput || m_isServerFlushOngoing || m_isSinkFlushOngoing)
        return VideoPullAvailability::ORDINARY;

    m_parkedPullWakeup.trackCancellation(std::move(cancelled));
    if (m_isEos || !m_segmentSet || !m_samples.empty())
        return VideoPullAvailability::READY;

    m_parkedPullWakeup.arm(std::move(wake));
    return VideoPullAvailability::PARKED;
}

void PullModePlaybackDelegate::clearParkedPull()
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    m_parkedPullWakeup.clear();
}

void PullModePlaybackDelegate::setParkImmediateOutput(bool immediateOutput)
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    m_parkImmediateOutput = immediateOutput;
    if (!immediateOutput)
        m_parkedPullWakeup.wake();
}

GstRefSample PullModePlaybackDelegate::getFrontSample() const
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    if (m_isServerFlushOngoing)
    {
        GST_WARNING_OBJECT(m_sink, "Skip pulling buffer - flush is ongoing on server side...");
        return GstRefSample{};
    }
    if (!m_samples.empty())
    {
        GstSample *sample = m_samples.front();
        GstBuffer *buffer = gst_sample_get_buffer(sample);
        GST_LOG_OBJECT(m_sink, "Pulling buffer %p with PTS %" GST_TIME_FORMAT, buffer,
                       GST_TIME_ARGS(GST_BUFFER_PTS(buffer)));

        return GstRefSample{sample};
    }

    return GstRefSample{};
}

void PullModePlaybackDelegate::popSample()
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    popSampleUnlocked();
}

bool PullModePlaybackDelegate::popSampleIfActive(const GstRefSample &sample, const std::atomic<bool> &cancelled)
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    if (cancelled || m_samples.empty() || m_samples.front() != sample.get())
        return false;
    popSampleUnlocked();
    return true;
}

void PullModePlaybackDelegate::popSampleUnlocked()
{
    if (!m_samples.empty())
    {
        gst_sample_unref(m_samples.front());
        m_samples.pop();
    }
    m_needDataCondVariable.notify_all();
}

bool PullModePlaybackDelegate::isEos() const
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    return m_samples.empty() && m_isEos;
}

bool PullModePlaybackDelegate::isReadyToSendData() const
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    return m_isEos || m_segmentSet;
}

void PullModePlaybackDelegate::lostState()
{
    m_isPlaybackStateCommitted = false;
    m_pauseNotificationPending = false;
    m_transitionGeneration.fetch_add(1);
    m_isStateCommitNeeded = true;

    struct CallbackData
    {
        std::shared_ptr<PullModePlaybackDelegate> delegate;
        uint64_t transitionGeneration;
    };
    auto *callbackData = new CallbackData{shared_from_this(), m_transitionGeneration.load()};
    gst_element_call_async(
        m_sink,
        [](GstElement *element, gpointer userData)
        {
            auto *data = static_cast<CallbackData *>(userData);
            GST_STATE_LOCK(element);
            if (data->delegate->m_transitionGeneration.load() == data->transitionGeneration &&
                !data->delegate->m_isTeardown.load())
            {
                gst_element_lost_state(element);
            }
            GST_STATE_UNLOCK(element);
        },
        callbackData, [](gpointer userData) { delete static_cast<CallbackData *>(userData); });
}

bool PullModePlaybackDelegate::attachToMediaClientAndSetStreamsNumber(const uint32_t maxVideoWidth,
                                                                      const uint32_t maxVideoHeight)
{
    GstObject *parentObject = getOldestGstBinParent(m_sink);
    if (!m_mediaPlayerManager.attachMediaPlayerClient(parentObject, maxVideoWidth, maxVideoHeight, isLiveLatencyEnabled()))
    {
        GST_ERROR_OBJECT(m_sink, "Cannot attach the MediaPlayerClient");
        return false;
    }

    gchar *parentObjectName = gst_object_get_name(parentObject);
    GST_INFO_OBJECT(m_sink, "Attached media player client with parent %s(%p)", parentObjectName, parentObject);
    g_free(parentObjectName);

    {
        std::lock_guard<std::mutex> lock(m_metricSubscriptionMutex);
        if (m_queuedMetricSubscription)
        {
            std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
            if (client)
            {
                if (!client->setMetricSubscription(*m_queuedMetricSubscription))
                {
                    GST_ERROR_OBJECT(m_sink, "Could not set queued metric-subscription");
                }
            }
            m_queuedMetricSubscription.reset();
        }
    }

    return setStreamsNumber(parentObject);
}

bool PullModePlaybackDelegate::setStreamsNumber(GstObject *parentObject)
{
    int32_t videoStreams{-1}, audioStreams{-1}, subtitleStreams{-1};

    GstContext *context = gst_element_get_context(m_sink, "streams-info");
    if (context)
    {
        GST_DEBUG_OBJECT(m_sink, "Getting number of streams from \"streams-info\" context");

        guint n_video{0}, n_audio{0}, n_text{0};

        const GstStructure *streamsInfoStructure = gst_context_get_structure(context);
        gst_structure_get_uint(streamsInfoStructure, "video-streams", &n_video);
        gst_structure_get_uint(streamsInfoStructure, "audio-streams", &n_audio);
        gst_structure_get_uint(streamsInfoStructure, "text-streams", &n_text);

        if (n_video > std::numeric_limits<int32_t>::max() || n_audio > std::numeric_limits<int32_t>::max() ||
            n_text > std::numeric_limits<int32_t>::max())
        {
            GST_ERROR_OBJECT(m_sink, "Number of streams is too big, video=%u, audio=%u, text=%u", n_video, n_audio,
                             n_text);
            gst_context_unref(context);
            return false;
        }

        videoStreams = n_video;
        audioStreams = n_audio;
        subtitleStreams = n_text;

        gst_context_unref(context);
    }
    else if (getNStreamsFromParent(parentObject, videoStreams, audioStreams, subtitleStreams))
    {
        GST_DEBUG_OBJECT(m_sink, "Got number of streams from playbin2 properties");
    }
    else
    {
        // The default value of streams is V:1, A:1, S:0
        // Changing the default setting via properties is considered as DEPRECATED
        subtitleStreams = 0;
        std::lock_guard<std::mutex> lock{m_sinkMutex};
        if (m_mediaSourceType == firebolt::rialto::MediaSourceType::VIDEO)
        {
            videoStreams = m_numOfStreams;
            if (m_isSinglePathStream)
            {
                audioStreams = 0;
                subtitleStreams = 0;
            }
        }
        else if (m_mediaSourceType == firebolt::rialto::MediaSourceType::AUDIO)
        {
            audioStreams = m_numOfStreams;
            if (m_isSinglePathStream)
            {
                videoStreams = 0;
                subtitleStreams = 0;
            }
        }
        else if (m_mediaSourceType == firebolt::rialto::MediaSourceType::SUBTITLE)
        {
            subtitleStreams = m_numOfStreams;
            if (m_isSinglePathStream)
            {
                videoStreams = 0;
                audioStreams = 0;
            }
        }
    }

    std::shared_ptr<GStreamerMSEMediaPlayerClient> client = m_mediaPlayerManager.getMediaPlayerClient();
    if (!client)
    {
        GST_ERROR_OBJECT(m_sink, "MediaPlayerClient is nullptr");
        return false;
    }

    client->handleStreamCollection(audioStreams, videoStreams, subtitleStreams);

    return true;
}

bool PullModePlaybackDelegate::isLiveLatencyEnabled() const
{
    GstContext *context = gst_element_get_context(m_sink, "streams-info");
    if (context)
    {
        GST_DEBUG_OBJECT(m_sink, "Checking if live latency is enabled from \"streams-info\" context");

        gboolean isEnabled{FALSE};

        const GstStructure *streamsInfoStructure = gst_context_get_structure(context);
        gst_structure_get_boolean(streamsInfoStructure, "enable-live-latency", &isEnabled);

        gst_context_unref(context);
        return isEnabled != FALSE;
    }
    return false;
}

GstSample *PullModePlaybackDelegate::getLastSample() const
{
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    if (m_enableLastSample && m_lastBuffer)
    {
        return gst_sample_new(m_lastBuffer, m_caps, &m_lastSegment, nullptr);
    }
    return nullptr;
}

void PullModePlaybackDelegate::setLastBuffer(GstBuffer *buffer)
{
    if (m_enableLastSample)
    {
        if (m_lastBuffer)
        {
            gst_buffer_unref(m_lastBuffer);
        }
        if (buffer)
        {
            m_lastBuffer = gst_buffer_ref(buffer);
        }
        else
        {
            m_lastBuffer = nullptr;
        }
    }
}
