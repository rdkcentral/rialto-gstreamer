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

#include "GStreamerWebAudioPlayerClient.h"
#include "GstreamerCatLog.h"

#include <pthread.h>
#include <sched.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifdef USE_ETHANLOG
#include <ethanlog.h>
#else
#include <syslog.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <thread>

#define GST_CAT_DEFAULT rialtoGStreamerCat

namespace
{
constexpr std::size_t kMaxQueueSize{40};

/**
 * @brief Name and real-time priority (SCHED_RR) of the web audio event loop thread, which sends every chunk to the
 *        server and waits for the replies.
 *
 * The application's UI audio streaming thread waits on this thread for each chunk (Netflix runs it at SCHED_RR 23;
 * natively it pushes straight into the audio sink). Below it, real-time media streaming threads preempt the event loop
 * for tens of milliseconds at media start and the audio runs dry. The thread uses very little CPU.
 * SCHED_RESET_ON_FORK is set, so threads created from it do not inherit the policy.
 */
constexpr char kEventLoopThreadName[]{"rlt-gst-wa"};
constexpr int kEventLoopRealtimePriority{23};

// Diagnostics: client side timing of the web audio data path
constexpr double kWriteGapLogThresholdMs{30.0};
constexpr std::chrono::milliseconds kWriteSummaryPeriod{1000};

double toMs(std::chrono::steady_clock::duration duration)
{
    return std::chrono::duration<double, std::milli>(duration).count();
}

bool isSet(std::chrono::steady_clock::time_point time)
{
    return time.time_since_epoch().count() != 0;
}

/**
 * @brief Logs a diagnostics line at milestone level, the same way (and in the same format) as the Rialto client
 *        library, so that it reaches the system log without enabling GStreamer debug output.
 */
void logDiagnostics(const char *function, int line, const char *format, ...) __attribute__((format(printf, 3, 4)));
void logDiagnostics(const char *function, int line, const char *format, ...)
{
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);

    const int kThreadId{static_cast<int>(syscall(SYS_gettid))};
#ifdef USE_ETHANLOG
    ethanlog(ETHAN_LOG_MILESTONE, "GStreamerWebAudioPlayerClient.cpp", function, line,
             "MIL: GST: < T:%d M:GStreamerWebAudioPlayerClient.cpp F:%s L:%d > %s", kThreadId, function, line, message);
#else
    syslog(LOG_NOTICE, "MIL: GST: < T:%d M:GStreamerWebAudioPlayerClient.cpp F:%s L:%d > %s", kThreadId, function,
           line, message);
#endif
    GST_INFO("%s", message);
}

/**
 * @brief Names the calling thread (the web audio event loop) and gives it the SCHED_RR real-time priority.
 */
void configureEventLoopThread()
{
    pthread_setname_np(pthread_self(), kEventLoopThreadName);
    struct sched_param param{};
    param.sched_priority = kEventLoopRealtimePriority;
    if (sched_setscheduler(0, SCHED_RR | SCHED_RESET_ON_FORK, &param) != 0)
    {
        const int kError{errno};
        logDiagnostics(__func__, __LINE__,
                       "WebAudio client: event loop thread named '%s', failed to set real-time priority SCHED_RR %d: "
                       "%s",
                       kEventLoopThreadName, kEventLoopRealtimePriority, strerror(kError));
        return;
    }
    logDiagnostics(__func__, __LINE__, "WebAudio client: event loop thread named '%s', real-time priority SCHED_RR %d",
                   kEventLoopThreadName, kEventLoopRealtimePriority);
}
bool parseGstStructureFormat(const std::string &format, uint32_t &sampleSize, bool &isBigEndian, bool &isSigned,
                             bool &isFloat)
{
    if (format.size() != 5)
    {
        return false;
    }
    std::string sampleSizeStr = format.substr(1, 2);
    char *pEnd = NULL;
    errno = 0;
    sampleSize = strtoul(sampleSizeStr.c_str(), &pEnd, 10);
    if (errno == ERANGE)
    {
        return false;
    }

    isBigEndian = format.substr(3) == "BE";

    switch (format[0])
    {
    case 'S':
        isSigned = true;
        isFloat = false;
        break;
    case 'U':
        isSigned = false;
        isFloat = false;
        break;
    case 'F':
        isSigned = false;
        isFloat = true;
        break;
    default:
        return false;
        break;
    }
    return true;
}

bool operator!=(const firebolt::rialto::WebAudioPcmConfig &lac, const firebolt::rialto::WebAudioPcmConfig &rac)
{
    return lac.rate != rac.rate || lac.channels != rac.channels || lac.sampleSize != rac.sampleSize ||
           lac.isBigEndian != rac.isBigEndian || lac.isSigned != rac.isSigned || lac.isFloat != rac.isFloat;
}
} // namespace

GStreamerWebAudioPlayerClient::GStreamerWebAudioPlayerClient(
    std::unique_ptr<firebolt::rialto::client::WebAudioClientBackendInterface> &&webAudioClientBackend,
    std::unique_ptr<IMessageQueue> &&backendQueue, IPlaybackDelegate &delegate,
    const std::shared_ptr<ITimerFactory> &timerFactory)
    : m_backendQueue{std::move(backendQueue)}, m_clientBackend{std::move(webAudioClientBackend)}, m_isOpen{false},
      m_dataBuffers{}, m_timerFactory{timerFactory}, m_pushSamplesTimer{nullptr}, m_preferredFrames{0},
      m_maximumFrames{0}, m_supportDeferredPlay{false}, m_isEos{false}, m_frameSize{0}, m_mimeType{}, m_config{{}},
      m_delegate{delegate}
{
    m_backendQueue->start();
}

GStreamerWebAudioPlayerClient::~GStreamerWebAudioPlayerClient()
{
    m_backendQueue->stop();
}

bool GStreamerWebAudioPlayerClient::open(GstCaps *caps)
{
    GST_DEBUG("entry:");

    bool result = false;
    GstStructure *structure = gst_caps_get_structure(caps, 0);
    std::string audioMimeType = gst_structure_get_name(structure);
    const auto spacePosition = audioMimeType.find(' ');
    if (spacePosition != std::string::npos)
    {
        audioMimeType.resize(spacePosition);
    }
    const gchar *formatCStr{gst_structure_get_string(structure, "format")};
    std::string format{formatCStr ? formatCStr : ""};
    firebolt::rialto::WebAudioPcmConfig pcm;
    gint tmp;

    if (format.empty())
    {
        GST_ERROR("Format not found in caps");
        return result;
    }

    if (!gst_structure_get_int(structure, "rate", &tmp))
    {
        GST_ERROR("Rate not found in caps");
        return result;
    }
    pcm.rate = tmp;

    if (!gst_structure_get_int(structure, "channels", &tmp))
    {
        GST_ERROR("Rate not found in caps");
        return result;
    }
    pcm.channels = tmp;

    if (!parseGstStructureFormat(format, pcm.sampleSize, pcm.isBigEndian, pcm.isSigned, pcm.isFloat))
    {
        GST_ERROR("Can't parse format or it is not supported: %s", format.c_str());
        return result;
    }

    m_backendQueue->callInEventLoop(
        [&]()
        {
            if (!m_isEventLoopThreadConfigured)
            {
                // Runs on the event loop thread, before any audio is sent
                configureEventLoopThread();
                m_isEventLoopThreadConfigured = true;
            }

            // "configWorkaround" is used because there doesn't seem to be an easy way to use
            // make_shared in conjunction with an initalizer list, and adding a constructor to
            // WebAudioConfig stops initalizer lists (used elsewhere in the code) from working...
            firebolt::rialto::WebAudioConfig configWorkaround{pcm};
            std::shared_ptr<firebolt::rialto::WebAudioConfig> config =
                std::make_shared<firebolt::rialto::WebAudioConfig>(configWorkaround);

            // Only recreate player if the config has changed
            if (!m_isOpen || isNewConfig(audioMimeType, config))
            {
                if (m_isOpen)
                {
                    // Destroy the previously created player
                    m_clientBackend->destroyWebAudioBackend();
                }

                uint32_t priority = 1;
                if (m_clientBackend->createWebAudioBackend(shared_from_this(), audioMimeType, priority, config))
                {
                    if (!m_clientBackend->getDeviceInfo(m_preferredFrames, m_maximumFrames, m_supportDeferredPlay))
                    {
                        GST_ERROR("GetDeviceInfo failed, could not process samples");
                    }
                    m_frameSize = (pcm.sampleSize * pcm.channels) / CHAR_BIT;

                    // Diagnostics: start a new measurement, and record what the server reports
                    m_writeDiagnostics = WriteDiagnostics{};
                    logDiagnostics(__func__, __LINE__,
                                   "WebAudio client diagnostics: player opened, server device info preferred %u / "
                                   "maximum %u frames, deferred play %s; %u Hz, %u channel(s), %u bytes per frame",
                                   m_preferredFrames, m_maximumFrames, m_supportDeferredPlay ? "supported" : "not supported",
                                   pcm.rate, pcm.channels, m_frameSize);
                    m_isOpen = true;

                    // Store config
                    m_config.pcm = pcm;
                    m_mimeType = audioMimeType;
                }
                else
                {
                    GST_ERROR("Could not create web audio backend");
                    m_isOpen = false;
                }
                result = m_isOpen;
            }
        });

    return result;
}

bool GStreamerWebAudioPlayerClient::close()
{
    GST_DEBUG("entry:");

    m_backendQueue->callInEventLoop(
        [&]()
        {
            m_clientBackend->destroyWebAudioBackend();
            m_pushSamplesTimer.reset();
            m_isOpen = false;
        });

    return true;
}

bool GStreamerWebAudioPlayerClient::play()
{
    GST_DEBUG("entry:");

    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            if (m_isOpen)
            {
                result = m_clientBackend->play();
            }
            else
            {
                GST_ERROR("No web audio backend");
            }
        });

    return result;
}

bool GStreamerWebAudioPlayerClient::pause()
{
    GST_DEBUG("entry:");

    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            if (m_isOpen)
            {
                result = m_clientBackend->pause();
            }
            else
            {
                GST_ERROR("No web audio backend");
            }
        });

    return result;
}

bool GStreamerWebAudioPlayerClient::setEos()
{
    GST_DEBUG("entry:");

    bool result = false;
    m_backendQueue->callInEventLoop(
        [&]()
        {
            if (m_isOpen && !m_isEos)
            {
                m_isEos = true;
                if (m_dataBuffers.empty())
                {
                    result = m_clientBackend->setEos();
                }
                else
                {
                    pushSamples();
                    result = true;
                }
            }
            else
            {
                GST_DEBUG("No web audio backend, valid scenario");
            }
        });

    return result;
}

bool GStreamerWebAudioPlayerClient::isOpen()
{
    GST_DEBUG("entry:");

    bool result = false;
    m_backendQueue->callInEventLoop([&]() { result = m_isOpen; });

    return result;
}

void GStreamerWebAudioPlayerClient::notifyPushSamplesTimerExpired()
{
    m_backendQueue->scheduleInEventLoop([&]() { pushSamples(); });
}

bool GStreamerWebAudioPlayerClient::notifyNewSample(GstBuffer *buf)
{
    GST_DEBUG("entry:");

    bool result = false;

    // Diagnostics: when the application handed over this buffer
    const auto kArrival{std::chrono::steady_clock::now()};

    {
        std::unique_lock lock{m_queueSizeMutex};
        m_queueSizeCv.wait(lock, [&]() { return m_dataBuffers.size() < kMaxQueueSize; });
    }

    const auto kQueued{std::chrono::steady_clock::now()};

    m_backendQueue->callInEventLoop(
        [&]()
        {
            const auto kLoopStart{std::chrono::steady_clock::now()};
            if (buf)
            {
                // Diagnostics: record where the time went before this buffer reached the event loop
                WriteDiagnostics &diag{m_writeDiagnostics};
                const bool kHasReturn{isSet(m_lastReturnToApplication)};
                diag.arrivalGapMs = diag.hasArrival ? toMs(kArrival - diag.lastArrival) : 0.0;
                diag.idleMs = kHasReturn ? toMs(kArrival - m_lastReturnToApplication) : 0.0;
                diag.prevReturnMs = (kHasReturn && isSet(diag.lastWriteDone) &&
                                     m_lastReturnToApplication >= diag.lastWriteDone)
                                        ? toMs(m_lastReturnToApplication - diag.lastWriteDone)
                                        : 0.0;
                diag.queueWaitMs = toMs(kQueued - kArrival);
                diag.dispatchMs = toMs(kLoopStart - kQueued);
                diag.lastArrival = kArrival;
                diag.hasArrival = true;
                diag.arrivalConsumed = false;
                ++diag.windowArrivals;
                diag.windowMaxArrivalGapMs = std::max(diag.windowMaxArrivalGapMs, diag.arrivalGapMs);
                diag.windowMaxIdleMs = std::max(diag.windowMaxIdleMs, diag.idleMs);
                diag.windowMaxDispatchMs = std::max(diag.windowMaxDispatchMs, diag.dispatchMs + diag.queueWaitMs);
                diag.windowMaxPrevReturnMs = std::max(diag.windowMaxPrevReturnMs, diag.prevReturnMs);

                if (m_pushSamplesTimer)
                {
                    m_pushSamplesTimer->cancel();
                    m_pushSamplesTimer.reset();
                }
                {
                    std::unique_lock lock{m_queueSizeMutex};
                    m_dataBuffers.push(buf);
                }
                pushSamples();
                result = true;
            }
        });

    // Diagnostics: when this buffer was returned to the application (read during the next call)
    m_lastReturnToApplication = std::chrono::steady_clock::now();

    return result;
}

void GStreamerWebAudioPlayerClient::pushSamples()
{
    GST_DEBUG("entry:");
    if (!m_isOpen || m_dataBuffers.empty())
    {
        return;
    }

    uint32_t availableFrames = 0u;
    do
    {
        const auto kGetBufferAvailableStart{std::chrono::steady_clock::now()};
        const bool kGotBufferAvailable{m_clientBackend->getBufferAvailable(availableFrames)};
        m_writeDiagnostics.getBufferAvailableMs = toMs(std::chrono::steady_clock::now() - kGetBufferAvailableStart);
        m_writeDiagnostics.windowMaxGetBufferAvailableMs =
            std::max(m_writeDiagnostics.windowMaxGetBufferAvailableMs, m_writeDiagnostics.getBufferAvailableMs);
        m_writeDiagnostics.lastAvailableFrames = kGotBufferAvailable ? availableFrames : 0;
        if (kGotBufferAvailable && 0 == availableFrames)
        {
            ++m_writeDiagnostics.windowNoSpace;
            // The buffer will be written from the retry timer: do not attribute that write to its arrival
            m_writeDiagnostics.arrivalConsumed = true;
        }
        if (!kGotBufferAvailable)
        {
            GST_ERROR("getBufferAvailable failed, could not process the samples");
            // clear the queue if getBufferAvailable failed
            std::queue<GstBuffer *> empty;
            std::unique_lock lock{m_queueSizeMutex};
            std::swap(m_dataBuffers, empty);
            m_queueSizeCv.notify_one();
        }
        else if (0 != availableFrames)
        {
            bool writeFailure = false;
            GstBuffer *buffer = m_dataBuffers.front();
            gsize bufferSize = gst_buffer_get_size(buffer);
            auto framesToWrite = std::min(availableFrames, static_cast<uint32_t>(bufferSize / m_frameSize));
            if (framesToWrite > 0)
            {
                GstMapInfo bufferMap;
                if (!gst_buffer_map(buffer, &bufferMap, GST_MAP_READ))
                {
                    GST_ERROR("Could not map audio buffer, discarding buffer!");
                    writeFailure = true;
                }
                else
                {
                    const auto kWriteStart{std::chrono::steady_clock::now()};
                    if (!m_clientBackend->writeBuffer(framesToWrite, bufferMap.data))
                    {
                        GST_ERROR("Could not map audio buffer, discarding buffer!");
                        writeFailure = true;
                    }
                    else
                    {
                        recordWrite(kWriteStart, std::chrono::steady_clock::now(), framesToWrite,
                                    !m_writeDiagnostics.arrivalConsumed);
                        m_writeDiagnostics.arrivalConsumed = true;
                    }
                    gst_buffer_unmap(buffer, &bufferMap);
                }
            }

            if ((!writeFailure) && (framesToWrite * m_frameSize < bufferSize))
            {
                // Handle any leftover data
                uint32_t leftoverData = bufferSize - (availableFrames * m_frameSize);
                gst_buffer_resize(buffer, framesToWrite * m_frameSize, leftoverData);
                if ((leftoverData / m_frameSize == 0) && (m_dataBuffers.size() > 1))
                {
                    // If the leftover data is smaller than a frame, it must be processed with the next buffer
                    std::unique_lock lock{m_queueSizeMutex};
                    m_dataBuffers.pop();
                    GstBuffer *nextBuffer = m_dataBuffers.front();
                    GstBuffer *combinedBuffer = gst_buffer_append(buffer, nextBuffer);
                    m_dataBuffers.front() = combinedBuffer;
                    gst_buffer_unref(buffer);
                    m_queueSizeCv.notify_one();
                }
            }
            else
            {
                std::unique_lock lock{m_queueSizeMutex};
                m_dataBuffers.pop();
                gst_buffer_unref(buffer);
                m_queueSizeCv.notify_one();
            }
        }
    } while (!m_dataBuffers.empty() && availableFrames != 0);

    // If we still have samples stored that could not be pushed
    // This avoids any stoppages in the pushing of samples to the server if the consumption of
    // samples is slow.
    if (m_dataBuffers.size())
    {
        m_pushSamplesTimer =
            m_timerFactory->createTimer(std::chrono::milliseconds(10), [this]() { notifyPushSamplesTimerExpired(); });
    }
    else if (m_isEos)
    {
        m_clientBackend->setEos();
    }
}

void GStreamerWebAudioPlayerClient::recordWrite(std::chrono::steady_clock::time_point writeStart,
                                                std::chrono::steady_clock::time_point writeDone, uint32_t framesWritten,
                                                bool fromNewBuffer)
{
    WriteDiagnostics &diag{m_writeDiagnostics};
    const double kWriteBufferMs{toMs(writeDone - writeStart)};
    if (!isSet(diag.windowStart))
    {
        diag.windowStart = writeDone;
    }
    ++diag.windowWrites;
    diag.windowMaxWriteBufferMs = std::max(diag.windowMaxWriteBufferMs, kWriteBufferMs);

    if (isSet(diag.lastWriteDone))
    {
        const double kGapMs{toMs(writeDone - diag.lastWriteDone)};
        diag.windowMaxWriteGapMs = std::max(diag.windowMaxWriteGapMs, kGapMs);
        if (kGapMs >= kWriteGapLogThresholdMs)
        {
            ++diag.windowGaps;
            if (fromNewBuffer && diag.hasArrival)
            {
                logDiagnostics(__func__, __LINE__,
                               "WebAudio client: write gap %.1f ms = previous return to the application %.1f + waiting "
                               "for the next buffer from the application %.1f + queue-full wait %.1f + event loop "
                               "dispatch %.1f + getBufferAvailable %.1f + writeBuffer %.1f ms (buffers arrived %.1f ms "
                               "apart, %zu queued, %u frames written)",
                               kGapMs, diag.prevReturnMs, diag.idleMs, diag.queueWaitMs, diag.dispatchMs,
                               diag.getBufferAvailableMs, kWriteBufferMs, diag.arrivalGapMs, m_dataBuffers.size(),
                               framesWritten);
            }
            else
            {
                logDiagnostics(__func__, __LINE__,
                               "WebAudio client: write gap %.1f ms, written from the retry timer or a queued buffer "
                               "(getBufferAvailable %.1f ms, writeBuffer %.1f ms, %zu queued, %u frames written)",
                               kGapMs, diag.getBufferAvailableMs, kWriteBufferMs, m_dataBuffers.size(), framesWritten);
            }
        }
    }
    diag.lastWriteDone = writeDone;

    if (writeDone - diag.windowStart >= kWriteSummaryPeriod)
    {
        logDiagnostics(__func__, __LINE__,
                       "WebAudio client: %.0f ms window, %u buffers in, %u writes, %u gaps >= %.0f ms, %u times no "
                       "space; max: write gap %.1f, buffer arrival gap %.1f, waiting for the application %.1f, "
                       "queue wait + event loop dispatch %.1f, return to the application %.1f, getBufferAvailable "
                       "%.1f, writeBuffer %.1f ms",
                       toMs(writeDone - diag.windowStart), diag.windowArrivals, diag.windowWrites, diag.windowGaps,
                       kWriteGapLogThresholdMs, diag.windowNoSpace, diag.windowMaxWriteGapMs,
                       diag.windowMaxArrivalGapMs, diag.windowMaxIdleMs, diag.windowMaxDispatchMs,
                       diag.windowMaxPrevReturnMs, diag.windowMaxGetBufferAvailableMs, diag.windowMaxWriteBufferMs);
        diag.windowStart = writeDone;
        diag.windowWrites = 0;
        diag.windowArrivals = 0;
        diag.windowNoSpace = 0;
        diag.windowGaps = 0;
        diag.windowMaxWriteGapMs = 0.0;
        diag.windowMaxArrivalGapMs = 0.0;
        diag.windowMaxIdleMs = 0.0;
        diag.windowMaxDispatchMs = 0.0;
        diag.windowMaxPrevReturnMs = 0.0;
        diag.windowMaxGetBufferAvailableMs = 0.0;
        diag.windowMaxWriteBufferMs = 0.0;
    }
}

bool GStreamerWebAudioPlayerClient::isNewConfig(const std::string &audioMimeType,
                                                std::weak_ptr<const firebolt::rialto::WebAudioConfig> webAudioConfig)
{
    if (audioMimeType != m_mimeType)
    {
        return true;
    }

    if (audioMimeType != "audio/x-raw")
    {
        GST_ERROR("Cannot compare none pcm config");
        return true;
    }

    std::shared_ptr<const firebolt::rialto::WebAudioConfig> config = webAudioConfig.lock();
    if (!config || config->pcm != m_config.pcm)
    {
        return true;
    }

    return false;
}

void GStreamerWebAudioPlayerClient::notifyState(firebolt::rialto::WebAudioPlayerState state)
{
    switch (state)
    {
    case firebolt::rialto::WebAudioPlayerState::END_OF_STREAM:
    {
        GST_INFO("Notify end of stream.");
        m_delegate.handleEos();
        m_isEos = false;
        break;
    }
    case firebolt::rialto::WebAudioPlayerState::FAILURE:
    {
        std::string errMessage = "Rialto server webaudio playback failed";
        GST_ERROR("%s", errMessage.c_str());
        m_delegate.handleError(errMessage);
        break;
    }
    case firebolt::rialto::WebAudioPlayerState::IDLE:
    {
        m_delegate.handleStateChanged(firebolt::rialto::PlaybackState::IDLE);
        break;
    }
    case firebolt::rialto::WebAudioPlayerState::PLAYING:
    {
        m_delegate.handleStateChanged(firebolt::rialto::PlaybackState::PLAYING);
        break;
    }
    case firebolt::rialto::WebAudioPlayerState::PAUSED:
    {
        m_delegate.handleStateChanged(firebolt::rialto::PlaybackState::PAUSED);
        break;
    }
    case firebolt::rialto::WebAudioPlayerState::UNKNOWN:
    default:
    {
        GST_WARNING("Web audio player sent unknown state");
        break;
    }
    }
}

bool GStreamerWebAudioPlayerClient::setVolume(double volume)
{
    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->setVolume(volume); });
    return status;
}

bool GStreamerWebAudioPlayerClient::getVolume(double &volume)
{
    bool status{false};
    m_backendQueue->callInEventLoop([&]() { status = m_clientBackend->getVolume(volume); });
    return status;
}
