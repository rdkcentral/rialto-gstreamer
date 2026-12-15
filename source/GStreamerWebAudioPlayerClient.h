/*
 * Copyright (C) 2023 Sky UK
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

#include "Constants.h"
#include "IMessageQueue.h"
#include "IPlaybackDelegate.h"
#include "ITimer.h"
#include "MediaCommon.h"
#include "WebAudioClientBackendInterface.h"

#include <gst/app/gstappsink.h>
#include <gst/base/gstbasesink.h>
#include <gst/gst.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

/**
 * @brief Diagnostics: resource usage counters of a thread at one point in time.
 */
struct WebAudioThreadUsage
{
    int64_t voluntarySwitches{0};   // The thread gave up the CPU: it waited for something
    int64_t involuntarySwitches{0}; // The thread was taken off the CPU while it still wanted to run
    int64_t majorFaults{0};
    double cpuMs{0.0};
    int cpu{-1};
};

/**
 * @brief Diagnostics: usage of one step of the data path (latest occurrence, and the total to know the usual count).
 */
struct WebAudioStepUsage
{
    int64_t voluntarySwitches{0};
    int64_t involuntarySwitches{0};
    int64_t totalVoluntarySwitches{0};
    int64_t occurrences{0};
};

class GStreamerWebAudioPlayerClient : public firebolt::rialto::IWebAudioPlayerClient,
                                      public std::enable_shared_from_this<GStreamerWebAudioPlayerClient>
{
public:
    /**
     * @brief Constructor.
     *
     * @param[in] webAudioClientBackend : The web audio client backend interface.
     * @param[in] backendQueue          : The backend message queue.
     * @param[in] delegate              : The playback delegate.
     * @param[in] timerFactory          : The timer factory.
     */
    GStreamerWebAudioPlayerClient(
        std::unique_ptr<firebolt::rialto::client::WebAudioClientBackendInterface> &&webAudioClientBackend,
        std::unique_ptr<IMessageQueue> &&backendQueue, IPlaybackDelegate &delegate,
        const std::shared_ptr<ITimerFactory> &timerFactory);

    /**
     * @brief Destructor.
     */
    virtual ~GStreamerWebAudioPlayerClient();

    /**
     * @brief Extracts the sample info from the gstreamer capabilities
     *        and opens the web audio.
     *
     * @param[in] caps : Sample gstreamer capabilities.
     *
     * @retval true on success.
     */
    bool open(GstCaps *caps);

    /**
     * @brief Closes the web audio player.
     *
     * @retval true on success.
     */
    bool close();

    /**
     * @brief Play the web audio.
     *
     * @retval true on success.
     */
    bool play();

    /**
     * @brief Pause the web audio.
     *
     * @retval true on success.
     */
    bool pause();

    /**
     * @brief Notify EOS.
     *
     * @retval true on success.
     */
    bool setEos();

    /**
     * @brief Get the volume.
     *
     * @param[out] volume : The volume level
     *
     * @retval true on success.
     */
    bool getVolume(double &volume);

    /**
     * @brief Set the volume.
     *
     * @param[in] volume : The volume level
     *
     * @retval true on success.
     */
    bool setVolume(double volume);

    /**
     * @brief Whether the backend has been opened or not.
     *
     * @retval true if open.
     */
    bool isOpen();

    /**
     * @brief Notifies that there is a new sample in gstreamer.
     *
     * @param[in] buf : The new sample buffer.
     *
     * @retval true on success.
     */
    bool notifyNewSample(GstBuffer *buf);

    /**
     * @brief Notify push sample timer expiry.
     */
    void notifyPushSamplesTimerExpired();

    /**
     * @brief Implements the player state change notification.
     *
     * @param[in] state : The new playback state.
     */
    void notifyState(firebolt::rialto::WebAudioPlayerState state) override;

private:
    /**
     * @brief Perform the next push operation.
     *
     * The samples are pushed only when there is the available buffer
     * in RialtoServer.
     */
    void pushSamples();

    /**
     * @brief Checks the config against that previously stored in the object.
     *
     * @retval true if this is a new config.
     */
    bool isNewConfig(const std::string &audioMimeType, std::weak_ptr<const firebolt::rialto::WebAudioConfig> config);

    /**
     * @brief Backend message queue.
     */
    std::unique_ptr<IMessageQueue> m_backendQueue;

    /**
     * @brief The web audio client backend interface.
     */
    std::unique_ptr<firebolt::rialto::client::WebAudioClientBackendInterface> m_clientBackend;

    /**
     * @brief Whether the web audio backend is currently open.
     */
    std::atomic<bool> m_isOpen;

    /**
     * @brief Vector to store the gst sample buffers.
     */
    std::queue<GstBuffer *> m_dataBuffers;

    /**
     * @brief The timer factory.
     */
    std::shared_ptr<ITimerFactory> m_timerFactory;

    /**
     * @brief The push samples timer.
     */
    std::unique_ptr<ITimer> m_pushSamplesTimer;

    /**
     * @brief The preferred number of frames to be written.
     */
    uint32_t m_preferredFrames;

    /**
     * @brief The maximum number of frames that can be written.
     */
    uint32_t m_maximumFrames;

    /**
     * @brief Whether defered play is supported.
     */
    bool m_supportDeferredPlay;

    /**
     * @brief Whether the sink element has received EOS.
     */
    bool m_isEos;

    /**
     * @brief The number of bytes in the frame.
     */
    uint32_t m_frameSize;

    /**
     * @brief The mutex protecting m_dataBuffers size reads
     */
    std::mutex m_queueSizeMutex;

    /**
     * @brief The condition variable used to block webaudio chain function
     *        when m_dataBuffers queue size is too large
     */
    std::condition_variable m_queueSizeCv;

    /**
     * @brief The current web audio player mime type.
     */
    std::string m_mimeType;

    /**
     * @brief The current web audio player config.
     */
    firebolt::rialto::WebAudioConfig m_config;

    /**
     * @brief The reference to delegate object.
     */
    IPlaybackDelegate &m_delegate;

    /**
     * @brief Diagnostics: timing of the client side of the web audio data path, to tell a buffer that the application
     *        handed over late apart from a slow hand-off or IPC call in this client. Accessed on the event loop thread
     *        (notifyNewSample passes its streaming thread timestamps in through its synchronous event loop call).
     */
    struct WriteDiagnostics
    {
        // Latest buffer from the application
        bool hasArrival{false};
        bool arrivalConsumed{true};
        double arrivalGapMs{0.0};   // Since the previous buffer arrived
        double idleMs{0.0};         // From returning the previous buffer to the application until this one arrived
        double prevReturnMs{0.0};   // From the previous write's reply until returning that buffer to the application
        double queueWaitMs{0.0};    // Waiting for space in the queue (kMaxQueueSize)
        double dispatchMs{0.0};     // From the streaming thread handing over until the event loop ran it
        std::chrono::steady_clock::time_point lastArrival{};

        // Latest calls to the server
        double getBufferAvailableMs{0.0};
        uint32_t lastAvailableFrames{0};
        std::chrono::steady_clock::time_point lastWriteDone{};

        // Context switches of the event loop thread per step. A slow step with its usual number of voluntary switches
        // waited for a CPU after it was woken (or was woken late); extra voluntary switches mean it also blocked.
        bool hasLoopIdleUsage{false};
        WebAudioThreadUsage loopIdleUsage{}; // When the event loop finished the previous buffer
        int dispatchCpuBefore{-1};
        int dispatchCpuAfter{-1};
        WebAudioStepUsage dispatchUsage{};
        WebAudioStepUsage getBufferAvailableUsage{};
        WebAudioStepUsage writeBufferUsage{};
        WebAudioThreadUsage lastWriteUsage{};

        // Context switches of the Rialto client IPC thread, which receives every reply (0 = thread not found)
        int ipcThreadId{0};
        int ipcThreadLookups{0}; // Since the counters were last read
        bool hasIpcThreadUsage{false};
        WebAudioThreadUsage ipcThreadUsage{};
        WebAudioStepUsage ipcThreadStep{};

        // Summary of the current window
        std::chrono::steady_clock::time_point windowStart{};
        unsigned windowWrites{0};
        unsigned windowArrivals{0};
        unsigned windowNoSpace{0};
        unsigned windowGaps{0};
        double windowMaxWriteGapMs{0.0};
        double windowMaxArrivalGapMs{0.0};
        double windowMaxIdleMs{0.0};
        double windowMaxDispatchMs{0.0};
        double windowMaxPrevReturnMs{0.0};
        double windowMaxGetBufferAvailableMs{0.0};
        double windowMaxWriteBufferMs{0.0};
    };

    /**
     * @brief Whether the event loop thread has been named and given its real-time priority (event loop thread only).
     */
    bool m_isEventLoopThreadConfigured{false};

    /**
     * @brief Diagnostics: see WriteDiagnostics (event loop thread only).
     */
    WriteDiagnostics m_writeDiagnostics;

    /**
     * @brief Diagnostics: when notifyNewSample last returned to the application (streaming thread; read by the event
     *        loop during the next synchronous notifyNewSample call).
     */
    std::chrono::steady_clock::time_point m_lastReturnToApplication{};

    /**
     * @brief Diagnostics: records a write in m_writeDiagnostics and logs a long gap between writes and a summary once
     *        per period. Event loop thread only.
     *
     * @param[in] writeStart      : When the writeBuffer call started.
     * @param[in] writeDone       : When the writeBuffer call returned.
     * @param[in] framesWritten   : Frames written.
     * @param[in] fromNewBuffer   : True if the write was triggered by a new buffer, false if by the retry timer.
     */
    void recordWrite(std::chrono::steady_clock::time_point writeStart, std::chrono::steady_clock::time_point writeDone,
                     uint32_t framesWritten, bool fromNewBuffer);

    /**
     * @brief Diagnostics: updates the context switch counters after a write. Event loop thread only.
     *
     * @param[in] usage  : Usage of the event loop thread after the write.
     * @param[in] logGap : True to log the counters of the gap that this write ended.
     */
    void recordWriteUsage(const WebAudioThreadUsage &usage, bool logGap);
};
