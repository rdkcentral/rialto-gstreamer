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

#include "PullModePlaybackDelegate.h"
#include <atomic>
#include <mutex>
#include <string>

class PullModeSubtitlePlaybackDelegate : public PullModePlaybackDelegate
{
public:
    explicit PullModeSubtitlePlaybackDelegate(GstElement *sink);
    ~PullModeSubtitlePlaybackDelegate() override = default;

    GstStateChangeReturn changeState(GstStateChange transition) override;
    gboolean handleEvent(GstPad *pad, GstObject *parent, GstEvent *event) override;
    GstFlowReturn handleBuffer(GstBuffer *buffer) override;
    void getProperty(const Property &type, GValue *value) override;
    void setProperty(const Property &type, const GValue *value) override;
    void handleQos(uint64_t processed, uint64_t dropped) const override;

private:
    bool isAttachmentFailed() const;
    void notifyAttachmentUnavailable();
    std::unique_ptr<firebolt::rialto::IMediaPipeline::MediaSource> createMediaSource(GstCaps *caps) const;

private:
    mutable std::mutex m_mutex;
    std::weak_ptr<GStreamerMSEMediaPlayerClient> m_unavailableClient;
    mutable std::mutex m_controlDispatchMutex;
    std::atomic<uint64_t> m_muteControlSequence{0};
    std::atomic<uint64_t> m_textTrackControlSequence{0};
    std::atomic<uint64_t> m_offsetControlSequence{0};
    std::atomic<bool> m_attachmentFailed{false};
    bool m_isLocalEos{false};
    std::string m_textTrackIdentifier{};
    bool m_isTextTrackIdentifierQueued{false};
    std::atomic<bool> m_isMuted{false};
    bool m_isMuteQueued{false};
    uint32_t m_videoId{0};
    std::optional<int64_t> m_queuedOffset{};
};
