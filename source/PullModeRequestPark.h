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

#pragma once

#include "FlushAndDataSynchronizer.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class IMessageQueue;
class IPullModePlaybackDelegate;
class PullBufferMessage;

// Shared by the backend, sink wakeup callback and puller. Only cancellation is mutable.
struct ParkedNeedDataRequest
{
    ParkedNeedDataRequest(uint32_t id, size_t frameCount,
                          std::optional<FlushAndDataSynchronizer::ProgressToken> progressToken)
        : id{id}, frameCount{frameCount}, progressToken{progressToken}
    {
    }

    const uint32_t id;
    const size_t frameCount;
    const std::optional<FlushAndDataSynchronizer::ProgressToken> progressToken;
    std::atomic<bool> cancelled{false};
};

// One per attached source. Only the backend queue thread accesses it, or teardown after
// the backend queue has stopped. Copies share the request token and destruction is passive.
class PullModeRequestPark
{
public:
    // Returns false for an active duplicate. Otherwise cancels the old request so
    // the caller can track an eligible replacement.
    bool replaceIfNew(IPullModePlaybackDelegate &delegate, uint32_t id, size_t frameCount);
    // Called after replaceIfNew accepts the request.
    void track(uint32_t id, size_t frameCount, std::optional<FlushAndDataSynchronizer::ProgressToken> progressToken);
    const std::shared_ptr<ParkedNeedDataRequest> &request() const { return m_request; }

    bool postPull(const std::shared_ptr<IMessageQueue> &queue, IPullModePlaybackDelegate &delegate,
                  const std::shared_ptr<PullBufferMessage> &message);

    void cancel(IPullModePlaybackDelegate &delegate);
    // The completion message supplies its non-null request token.
    bool complete(IPullModePlaybackDelegate &delegate, const std::shared_ptr<ParkedNeedDataRequest> &request);
    std::shared_ptr<ParkedNeedDataRequest> clearIfCancelled(IPullModePlaybackDelegate &delegate);

private:
    void clear(IPullModePlaybackDelegate &delegate);

    std::shared_ptr<ParkedNeedDataRequest> m_request;
};

// The sink holds its mutex for all operations, except during exclusive teardown.
// Readiness checks and callback registration take place under that same mutex.
class ParkedPullWakeup
{
public:
    void trackCancellation(std::weak_ptr<std::atomic<bool>> cancelled);
    void arm(std::function<void()> wake);
    void wake();
    void clear();
    void cancel();

private:
    std::function<void()> m_wake;
    std::weak_ptr<std::atomic<bool>> m_cancelled;
};

// Lives on the puller thread for one pull. Publish consumed progress even when the
// pull exits early and the IPC completion is suppressed.
class ParkedPullProgress
{
public:
    ParkedPullProgress(FlushAndDataSynchronizer &synchronizer, const std::shared_ptr<ParkedNeedDataRequest> &request);
    ~ParkedPullProgress();

    ParkedPullProgress(const ParkedPullProgress &) = delete;
    ParkedPullProgress &operator=(const ParkedPullProgress &) = delete;

    void markConsumed() { m_consumed = true; }
    void publish();

private:
    FlushAndDataSynchronizer &m_synchronizer;
    std::optional<FlushAndDataSynchronizer::ProgressToken> m_token;
    bool m_consumed{false};
};
