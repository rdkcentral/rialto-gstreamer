/*
 * Copyright (C) 2026 Sky UK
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

#include "PullModeRequestPark.h"
#include "GStreamerMSEMediaPlayerClient.h"
#include "IMessageQueue.h"
#include "IPullModePlaybackDelegate.h"
#include <utility>

bool PullModeRequestPark::replaceIfNew(IPullModePlaybackDelegate &delegate, uint32_t id, size_t frameCount)
{
    if (m_request && !m_request->cancelled && m_request->id == id && m_request->frameCount == frameCount)
        return false;

    cancel(delegate);
    return true;
}

void PullModeRequestPark::track(uint32_t id, size_t frameCount,
                                std::optional<FlushAndDataSynchronizer::ProgressToken> progressToken)
{
    m_request = std::make_shared<ParkedNeedDataRequest>(id, frameCount, progressToken);
}

bool PullModeRequestPark::postPull(const std::shared_ptr<IMessageQueue> &queue, IPullModePlaybackDelegate &delegate,
                                   const std::shared_ptr<PullBufferMessage> &message)
{
    if (m_request)
    {
        const auto availability = delegate.prepareVideoPull(
            [queue = std::weak_ptr<IMessageQueue>{queue}, message, request = m_request]()
            {
                if (request->cancelled)
                    return;
                if (auto pullerQueue = queue.lock())
                {
                    if (!pullerQueue->postMessage(message))
                        request->cancelled = true;
                }
            },
            std::shared_ptr<std::atomic<bool>>(m_request, &m_request->cancelled));

        if (availability == VideoPullAvailability::PARKED)
            return true;
        if (availability == VideoPullAvailability::ORDINARY)
        {
            message->clearParkedRequest();
            m_request.reset();
        }
    }

    return queue->postMessage(message);
}

void PullModeRequestPark::clear(IPullModePlaybackDelegate &delegate)
{
    delegate.clearParkedPull();
    m_request.reset();
}

void PullModeRequestPark::cancel(IPullModePlaybackDelegate &delegate)
{
    if (m_request)
    {
        m_request->cancelled = true;
        clear(delegate);
    }
}

bool PullModeRequestPark::complete(IPullModePlaybackDelegate &delegate,
                                   const std::shared_ptr<ParkedNeedDataRequest> &request)
{
    if (m_request != request)
        return false;

    delegate.clearParkedPull();
    // A sink flush can cancel the request before disarming it takes the sink lock.
    // Keep that request available so a failed server flush can answer it.
    if (request->cancelled)
        return false;

    m_request.reset();
    return true;
}

std::shared_ptr<ParkedNeedDataRequest> PullModeRequestPark::clearIfCancelled(IPullModePlaybackDelegate &delegate)
{
    auto cancelledRequest = m_request;
    if (!cancelledRequest || !cancelledRequest->cancelled)
        return nullptr;

    clear(delegate);
    return cancelledRequest;
}

void ParkedPullWakeup::trackCancellation(std::weak_ptr<std::atomic<bool>> cancelled)
{
    // The sink can invalidate work even after it has reached the puller queue.
    m_cancelled = std::move(cancelled);
}

void ParkedPullWakeup::arm(std::function<void()> wake)
{
    m_wake = std::move(wake);
}

void ParkedPullWakeup::wake()
{
    if (m_wake)
    {
        auto wakeCallback = std::move(m_wake);
        m_wake = {};
        wakeCallback(); // Only posts to the puller queue.
    }
}

void ParkedPullWakeup::clear()
{
    m_cancelled.reset();
    m_wake = {};
}

void ParkedPullWakeup::cancel()
{
    if (auto cancelled = m_cancelled.lock())
        *cancelled = true;
    clear();
}

ParkedPullProgress::ParkedPullProgress(FlushAndDataSynchronizer &synchronizer,
                                       const std::shared_ptr<ParkedNeedDataRequest> &request)
    : m_synchronizer{synchronizer}, m_token{request ? request->progressToken : std::nullopt}
{
}

ParkedPullProgress::~ParkedPullProgress()
{
    publish();
}

void ParkedPullProgress::publish()
{
    if (m_token && m_consumed)
    {
        m_synchronizer.notifyDataPushed(*m_token);
        m_token.reset();
    }
}
