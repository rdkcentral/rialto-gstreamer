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

#include "IControl.h"
#include "IPullModePlaybackDelegate.h"
#include <gst/gst.h>

#include <string>

#include "ControlBackendInterface.h"
#include "MediaPlayerManager.h"
#include "PullModeRequestPark.h"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <vector>

class PullModePlaybackDelegate : public IPullModePlaybackDelegate,
                                 public firebolt::rialto::IControlClient,
                                 public std::enable_shared_from_this<PullModePlaybackDelegate>
{
protected:
    explicit PullModePlaybackDelegate(GstElement *sink);
    ~PullModePlaybackDelegate() override;

public:
    void createControlBackend();

    void setSourceId(int32_t sourceId) override;
    void setSourceAttached(bool attached) override;

    void handleEos() override;
    void handleFlushCompleted() override;
    void handleStateChanged(firebolt::rialto::PlaybackState state) override;
    void handleError(const std::string &message, gint code = 0) override;
    void notifyApplicationState(firebolt::rialto::ApplicationState state) override;
    GstStateChangeReturn changeState(GstStateChange transition) override;
    void postAsyncStart() override;
    void setProperty(const Property &type, const GValue *value) override;
    void getProperty(const Property &type, GValue *value) override;
    std::optional<gboolean> handleQuery(GstQuery *query) const override;
    gboolean handleSendEvent(GstEvent *event) override;
    gboolean handleEvent(GstPad *pad, GstObject *parent, GstEvent *event) override;
    GstFlowReturn handleBuffer(GstBuffer *buffer) override;
    GstRefSample getFrontSample() const override;
    void popSample() override;
    bool popSampleIfActive(const GstRefSample &sample, const std::atomic<bool> &cancelled) override;
    VideoPullAvailability prepareVideoPull(std::function<void()> wake,
                                           std::weak_ptr<std::atomic<bool>> cancelled) override;
    void clearParkedPull() override;
    bool isEos() const override;
    void lostState() override;
    bool isReadyToSendData() const override;

protected:
    bool attachToMediaClientAndSetStreamsNumber(const uint32_t maxVideoWidth = 0, const uint32_t maxVideoHeight = 0);
    void clearBuffers();
    void invalidatePausedTransition();
    bool completePausedTransition();
    void postAsyncDone();
    bool completePausedTransitionAndHandleEos(uint64_t eosGeneration);

private:
    void clearBuffersUnlocked();
    void copySegment(GstEvent *event);
    void setSegment();
    void changePlaybackRate(GstEvent *event);
    void startFlushing();
    void stopFlushing(bool resetTime);
    void flushServer(bool resetTime);
    bool setStreamsNumber(GstObject *parentObject);
    bool isLiveLatencyEnabled() const;
    GstSample *getLastSample() const;
    void setLastBuffer(GstBuffer *buffer);

    bool m_parkImmediateOutput{false};
    ParkedPullWakeup m_parkedPullWakeup;
    void popSampleUnlocked();

protected:
    void setParkImmediateOutput(bool immediateOutput);
    GstElement *m_sink{nullptr};
    GstPad *m_sinkPad{nullptr};
    GstSegment m_lastSegment{};
    GstCaps *m_caps{nullptr};

    std::atomic<int32_t> m_sourceId{-1};
    std::queue<GstSample *> m_samples{};
    bool m_isEos{false};
    std::atomic<bool> m_segmentSet{false};
    std::atomic<bool> m_isSinkFlushOngoing{false};
    bool m_isServerFlushOngoing{false};
    bool m_isTimeResetOngoing{false};
    std::atomic<bool> m_isStateCommitNeeded{false};
    std::atomic<bool> m_pauseNotificationPending{false};
    std::atomic<bool> m_isPlaybackStateCommitted{false};
    std::atomic<bool> m_isTeardown{false};
    std::atomic<uint64_t> m_transitionGeneration{0};
    std::atomic<uint64_t> m_eosGeneration{0};
    uint64_t m_publishedEosGeneration{0};
    mutable std::mutex m_sinkMutex{};
    mutable std::mutex m_eosPublishMutex{};

    std::condition_variable m_needDataCondVariable{};

    MediaPlayerManager m_mediaPlayerManager{};
    std::unique_ptr<firebolt::rialto::client::ControlBackendInterface> m_rialtoControlClient{};
    std::atomic<bool> m_sourceAttached{false};
    bool m_isSinglePathStream{false};
    int32_t m_numOfStreams{1};
    std::atomic<bool> m_hasDrm{true};
    std::atomic<bool> m_reportOutputProtection{false};
    std::atomic<bool> m_isAsync{false};
    bool m_enableLastSample{false};
    GstBuffer *m_lastBuffer{nullptr};
    std::mutex m_metricSubscriptionMutex;
    std::optional<guint> m_queuedMetricSubscription{};
    firebolt::rialto::PlaybackState m_serverPlaybackState{firebolt::rialto::PlaybackState::UNKNOWN};
    firebolt::rialto::MediaSourceType m_mediaSourceType{firebolt::rialto::MediaSourceType::UNKNOWN};
    guint32 m_lastInstantRateChangeSeqnum{GST_SEQNUM_INVALID};
    std::atomic<guint32> m_currentInstantRateChangeSeqnum{GST_SEQNUM_INVALID};
    std::atomic<gdouble> m_lastPlaybackRate{1.0};
};
