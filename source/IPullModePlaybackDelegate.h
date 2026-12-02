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

#pragma once

#include "IPlaybackDelegate.h"

#include <cstddef>
#include <cstdint>

class IPullModePlaybackDelegate : public IPlaybackDelegate
{
public:
    IPullModePlaybackDelegate() = default;
    ~IPullModePlaybackDelegate() override = default;

    IPullModePlaybackDelegate(const IPullModePlaybackDelegate &) = delete;
    IPullModePlaybackDelegate(IPullModePlaybackDelegate &&) = delete;
    IPullModePlaybackDelegate &operator=(const IPullModePlaybackDelegate &) = delete;
    IPullModePlaybackDelegate &operator=(IPullModePlaybackDelegate &&) = delete;

    virtual void setSourceId(int32_t sourceId) = 0;
    virtual void handleFlushCompleted() = 0;
    virtual GstRefSample getFrontSample() const = 0;
    virtual void popSample() = 0;
    virtual bool isEos() const = 0;
    virtual void lostState() = 0;
    virtual bool isReadyToSendData() const = 0;

    /**
     * @brief Defers a pull request until a sample (or EOS) is available, for immediate output (low latency) sources.
     *
     * Only the request parameters are stored. When a sample or EOS arrives the request is resumed through the
     * media player client, which checks that the source is still attached.
     *
     * @param[in] sourceId          : The source id of the request.
     * @param[in] frameCount        : The number of frames requested.
     * @param[in] needDataRequestId : The need data request id.
     *
     * @retval true if the request was deferred or resumed, false if the caller should answer the request now.
     */
    virtual bool deferPullUntilSampleAvailable(int32_t sourceId, size_t frameCount, unsigned int needDataRequestId) = 0;
};
