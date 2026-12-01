// AudioBridge iOS engine: RemoteIO playback + microphone, Opus, and the DTLS
// connection protocol. Ported from android/app/src/main/cpp/native_audio.cpp; the
// jitter buffer, packet formats and pairing flow are kept identical so both phones
// behave the same against the PC server. Only the audio device layer differs
// (Oboe -> AudioToolbox RemoteIO) and the Dart bridge (JNI -> C API for Swift).
#include "audiobridge_ios.h"

#include <AudioToolbox/AudioToolbox.h>
#include <os/log.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <opus.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <sys/socket.h>
#include <unistd.h>

#include "playback_frame.h"
#include "dtls_session.h"
#include "secure_pairing.h"
#include <mbedtls/error.h>
#include <mbedtls/ssl.h>

// --- Logging (visible in Xcode's console and Console.app, filter "AudioBridge") ---

static void abLog(os_log_type_t type, const char* format, ...) __attribute__((format(printf, 2, 3)));
static void abLog(os_log_type_t type, const char* format, ...) {
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    os_log_with_type(OS_LOG_DEFAULT, type, "[AudioBridge] %{public}s", message);
}
#define LOGI(...) abLog(OS_LOG_TYPE_DEFAULT, __VA_ARGS__)
#define LOGE(...) abLog(OS_LOG_TYPE_ERROR, __VA_ARGS__)

// --- Events to Dart ---

static std::atomic<ab_event_handler> g_eventHandler{nullptr};

static void notifyDart(const char* method, const char* data) {
    if (ab_event_handler handler = g_eventHandler.load()) handler(method, data);
}

// Audio constants matching spec
static constexpr int SAMPLE_RATE = 48000;
static constexpr int CHANNELS = 2;
static std::atomic<int> g_frameSizeMs{2};     // 2 => 2.5ms (120 samples), 5, 10, or 20 ms
static std::atomic<int> g_frameSamples{120};  // exact stereo sample frames per server packet
static std::atomic<bool> g_isRawPcm{true};    // server streaming codec mode (true = Raw PCM)
static constexpr int HEADER_SIZE = 16;
static constexpr uint8_t PACKET_AUDIO = 0x01;
static constexpr uint8_t PACKET_MIC_AUDIO = 0x04;
static constexpr uint8_t PACKET_AUDIO_PCM = 0x09;

// Sample-exact jitter buffer defaults (at 48 kHz stereo)
static constexpr int INITIAL_TARGET_SAMPLE_FRAMES = 480; // 10.0 ms default startup target
static constexpr int MAX_TARGET_SAMPLE_FRAMES = 7200;    // 150.0 ms ceiling

// Same algorithm as the Android client (native_audio.cpp JitterBuffer).
class JitterBuffer {
public:
    JitterBuffer() : targetSampleFrames_(INITIAL_TARGET_SAMPLE_FRAMES) {}

    void push(const AudioFrame& frame) {
        if (frame.frameCount <= 0) return;
        std::lock_guard<std::mutex> lock(mutex_);

        // Track sequence gaps (server increments sequence only for audio packets)
        if (lastPushSeq_ > 0 && frame.sequence > lastPushSeq_ + 1) {
            uint32_t missed = frame.sequence - lastPushSeq_ - 1;
            totalMissedPackets_ += missed;
            if (totalMissedPackets_ <= 20 || (totalMissedPackets_ % 50) == 0) {
                LOGI("[JITTER] SEQ GAP: expected %u, got %u (missed %u packets, total missed=%llu)",
                     lastPushSeq_ + 1, frame.sequence, missed, (unsigned long long)totalMissedPackets_);
            }
        }
        lastPushSeq_ = frame.sequence;
        totalPushes_++;

        // Insert sorted by sequence number, drop duplicates
        if (!frames_.empty() && frame.sequence <= frames_.back().sequence) {
            if (frame.sequence < frames_.front().sequence) {
                totalDroppedOld_++;
                return;
            }
            for (auto it = frames_.begin(); it != frames_.end(); ++it) {
                if (it->sequence == frame.sequence) { totalDuplicates_++; return; }
                if (it->sequence > frame.sequence) {
                    frames_.insert(it, frame);
                    queuedSamples_ += frame.frameCount;
                    queuedSamplesAtomic_.store(queuedSamples_, std::memory_order_relaxed);
                    totalReordered_++;
                    return;
                }
            }
            return;
        }

        if (primed_ && queuedSamples_ < windowMinSamples_) {
            windowMinSamples_ = queuedSamples_;
        }
        frames_.push_back(frame);
        queuedSamples_ += frame.frameCount;

        const int target = std::max(targetSampleFrames_, 96); // >= 2.0ms floor for windowing

        // Dynamic hard cap (at least 25ms = 1200 frames, or 5x target) bounds Wi-Fi stall bursts.
        const int maxAbsoluteSamples = std::max(1200, target * 5);
        while (queuedSamples_ > maxAbsoluteSamples && !frames_.empty()) {
            queuedSamples_ -= frames_.front().frameCount;
            frames_.pop_front();
            totalOverflows_++;
        }
        if (queuedSamples_ < 0) queuedSamples_ = 0;

        // 1.0-second windowed minimum-depth latency catch-up (see Android implementation).
        if (primed_) {
            windowPushedSamples_ += frame.frameCount;
            if (windowPushedSamples_ >= SAMPLE_RATE) {
                const int troughFloor = std::max(120, target - 480);
                if (windowMinSamples_ > troughFloor && queuedSamples_ > troughFloor) {
                    int excessSamples = windowMinSamples_ - troughFloor;
                    size_t droppedPkts = 0;
                    int droppedSamples = 0;
                    while (!frames_.empty() &&
                           frames_.front().frameCount <= excessSamples &&
                           (queuedSamples_ - frames_.front().frameCount) >= troughFloor) {
                        int fc = frames_.front().frameCount;
                        frames_.pop_front();
                        queuedSamples_ -= fc;
                        excessSamples -= fc;
                        droppedSamples += fc;
                        droppedPkts++;
                    }
                    if (droppedPkts > 0) {
                        totalTrimmed_ += droppedPkts;
                        if (totalTrimmed_ <= 200 || (totalTrimmed_ % 100) == 0) {
                            LOGI("[JITTER] Window catch-up trimmed %zu pkts / %.1fms (winMin=%.1fms, floor=%.1fms, target=%.1fms, total trimmed=%llu)",
                                 droppedPkts, droppedSamples * 1000.0 / SAMPLE_RATE,
                                 windowMinSamples_ * 1000.0 / SAMPLE_RATE,
                                 troughFloor * 1000.0 / SAMPLE_RATE,
                                 target * 1000.0 / SAMPLE_RATE,
                                 (unsigned long long)totalTrimmed_);
                        }
                    }
                }
                resetWindowLocked();
            }
        }

        queuedSamplesAtomic_.store(queuedSamples_, std::memory_order_relaxed);
    }

    // Discard stale packets accumulated while the I/O unit was starting.
    void trimPreStartBacklog() {
        std::lock_guard<std::mutex> lock(mutex_);
        const int keep = std::max(targetSampleFrames_, 240);
        while (!frames_.empty() && (queuedSamples_ - frames_.front().frameCount) >= keep) {
            queuedSamples_ -= frames_.front().frameCount;
            frames_.pop_front();
        }
        if (queuedSamples_ < 0) queuedSamples_ = 0;
        queuedSamplesAtomic_.store(queuedSamples_, std::memory_order_relaxed);
        resetWindowLocked();
    }

    bool pop(AudioFrame& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (frames_.empty()) {
            totalUnderruns_++;
            primed_ = false; // Re-prime up to targetSampleFrames_ to survive subsequent jitter
            resetWindowLocked();
            queuedSamples_ = 0;
            queuedSamplesAtomic_.store(0, std::memory_order_relaxed);
            return false;
        }

        if (!primed_ && targetSampleFrames_ > 0 && queuedSamples_ < targetSampleFrames_) {
            return false;
        }
        primed_ = true;

        out = frames_.front();
        frames_.pop_front();
        queuedSamples_ -= out.frameCount;
        if (queuedSamples_ < 0) queuedSamples_ = 0;
        queuedSamplesAtomic_.store(queuedSamples_, std::memory_order_relaxed);
        totalPops_++;

        if (queuedSamples_ < windowMinSamples_) {
            windowMinSamples_ = queuedSamples_;
        }
        return true;
    }

    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        frames_.clear();
        queuedSamples_ = 0;
        queuedSamplesAtomic_.store(0, std::memory_order_relaxed);
        // Do NOT reset targetSampleFrames_ here; the server controls it explicitly
        primed_ = false;
        resetWindowLocked();
        lastPushSeq_ = 0;
        totalPushes_ = 0;
        totalPops_ = 0;
        totalUnderruns_ = 0;
        totalMissedPackets_ = 0;
        totalDuplicates_ = 0;
        totalReordered_ = 0;
        totalDroppedOld_ = 0;
        totalOverflows_ = 0;
        totalTrimmed_ = 0;
    }

    // Lock-free sample frame depth for UI latency polling and audio callback diagnostics
    int queuedSampleFrames() const {
        return queuedSamplesAtomic_.load(std::memory_order_relaxed);
    }

    void setTargetMs(int jitterMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (jitterMs < 0) jitterMs = 0;
        int samples = (jitterMs * SAMPLE_RATE) / 1000;
        if (samples > MAX_TARGET_SAMPLE_FRAMES) samples = MAX_TARGET_SAMPLE_FRAMES;
        targetSampleFrames_ = samples;
        resetWindowLocked();
        LOGI("[JITTER] Server set explicit target to %d ms (%d sample frames)", jitterMs, samples);
    }

    void logStats() {
        std::lock_guard<std::mutex> lock(mutex_);
        LOGI("[JITTER] Stats: pkts=%zu (%.1fms), target=%.1fms, pushes=%llu, pops=%llu, "
             "underruns=%llu, trimmed=%llu, missed=%llu, dupes=%llu, reorder=%llu, "
             "dropped_old=%llu, overflows=%llu",
             frames_.size(), queuedSamples_ * 1000.0 / SAMPLE_RATE,
             targetSampleFrames_ * 1000.0 / SAMPLE_RATE,
             (unsigned long long)totalPushes_, (unsigned long long)totalPops_,
             (unsigned long long)totalUnderruns_, (unsigned long long)totalTrimmed_,
             (unsigned long long)totalMissedPackets_,
             (unsigned long long)totalDuplicates_, (unsigned long long)totalReordered_,
             (unsigned long long)totalDroppedOld_, (unsigned long long)totalOverflows_);
    }

private:
    void resetWindowLocked() {
        windowMinSamples_ = std::numeric_limits<int>::max();
        windowPushedSamples_ = 0;
    }

    std::deque<AudioFrame> frames_;
    mutable std::mutex mutex_;
    int queuedSamples_ = 0;
    std::atomic<int> queuedSamplesAtomic_{0};
    int targetSampleFrames_;
    bool primed_ = false;
    int windowMinSamples_ = std::numeric_limits<int>::max();
    int windowPushedSamples_ = 0;
    uint32_t lastPushSeq_ = 0;

    // Cumulative diagnostic counters
    uint64_t totalPushes_ = 0;
    uint64_t totalPops_ = 0;
    uint64_t totalUnderruns_ = 0;
    uint64_t totalMissedPackets_ = 0;
    uint64_t totalDuplicates_ = 0;
    uint64_t totalReordered_ = 0;
    uint64_t totalDroppedOld_ = 0;
    uint64_t totalOverflows_ = 0;
    uint64_t totalTrimmed_ = 0;
};

// --- Audio engine: one RemoteIO unit for playback (bus 0) and microphone (bus 1) ---
// Phone mics are mono; the server's mic decoder is configured for mono.
static constexpr int MIC_CHANNELS = 1;
// iOS raises the slice size to 4096 frames while the screen is locked.
static constexpr UInt32 MAX_IO_FRAMES = 4096;

// Enqueue into the authenticated connection; never perform socket I/O on the audio thread.
static void sendEncryptedMic(const uint8_t* data, size_t len);

static AudioStreamBasicDescription pcm16Format(UInt32 channels) {
    AudioStreamBasicDescription format{};
    format.mSampleRate = SAMPLE_RATE;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    format.mChannelsPerFrame = channels;
    format.mBitsPerChannel = 16;
    format.mBytesPerFrame = static_cast<UInt32>(sizeof(int16_t)) * channels;
    format.mFramesPerPacket = 1;
    format.mBytesPerPacket = format.mBytesPerFrame;
    return format;
}

class IosAudioEngine {
public:
    // Called on the Swift audio queue after AVAudioSession is configured and active.
    bool apply(bool playback, bool capture) {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        teardownUnitLocked();

        bool ok = true;
        if (playback && !decoder_) {
            int error = OPUS_OK;
            decoder_ = opus_decoder_create(SAMPLE_RATE, CHANNELS, &error);
            if (error != OPUS_OK || !decoder_) {
                LOGE("Failed to create Opus decoder: %s", opus_strerror(error));
                decoder_ = nullptr;
                playback = false;
                ok = false;
            }
        }
        if (playback && !playbackWanted_.load()) {
            jitterBuffer_.reset();
            lastSampleL_ = 0;
            lastSampleR_ = 0;
            framesSinceLog_ = 0;
            callbackCount_ = 0;
            renderedPeak_ = 0;
        }
        if (!playback) {
            if (decoder_) {
                opus_decoder_destroy(decoder_);
                decoder_ = nullptr;
            }
            jitterBuffer_.reset();
        }
        playbackWanted_.store(playback);

        if (capture && !encoder_) {
            int error = OPUS_OK;
            // Restricted low-delay mono, same as the Android client.
            encoder_ = opus_encoder_create(SAMPLE_RATE, MIC_CHANNELS, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error);
            if (error != OPUS_OK || !encoder_) {
                LOGE("Failed to create Opus encoder: %s", opus_strerror(error));
                encoder_ = nullptr;
                capture = false;
                ok = false;
            }
        }
        if (capture && !captureWanted_.load()) {
            micStreamStart_ = std::chrono::steady_clock::now();
            micSequence_ = 0;
        }
        if (!capture) {
            if (encoder_) {
                opus_encoder_destroy(encoder_);
                encoder_ = nullptr;
            }
            micMuted_.store(false);
        }
        captureWanted_.store(capture);

        if (!playback && !capture) return ok;
        if (!buildUnitLocked(capture)) return false;
        jitterBuffer_.trimPreStartBacklog();
        return ok;
    }

    void halt() {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        teardownUnitLocked();
    }

    ab_audio_state state() const {
        ab_audio_state s{};
        s.playing = playbackActive_.load();
        s.muted = muted_.load();
        s.volume = volume_.load();
        s.mic_requested = captureWanted_.load();
        s.mic_capturing = captureActive_.load() && receivedFrames_.load();
        s.mic_muted = s.mic_requested && micMuted_.load();
        return s;
    }

    void setMuted(bool muted) { muted_.store(muted); }
    void setVolume(float vol) { volume_.store(vol < 0.0f ? 0.0f : (vol > 1.0f ? 1.0f : vol)); }
    void setMicMuted(bool muted) { micMuted_.store(muted); }
    void setJitterBufferMs(int jitterMs) { jitterBuffer_.setTargetMs(jitterMs); }

    double getLatency() const {
        const int totalFrames = jitterBuffer_.queuedSampleFrames() +
                                remainingPlaybackFrames_.load(std::memory_order_relaxed);
        return (totalFrames * 1000.0) / SAMPLE_RATE;
    }

    float getOutputPeakLevel() {
        int16_t peak = outputPeak_;
        return peak / 32768.0f;
    }

    void feedPacket(const uint8_t* data, int length) {
        // Serialize decoder lifetime with apply()/halt() without blocking the receive
        // worker during a rebuild. The real-time render callback never takes this lock.
        std::unique_lock<std::recursive_mutex> lifecycle(lifecycleMutex_, std::try_to_lock);
        if (!lifecycle.owns_lock()) return;
        if (!playbackActive_.load() || length < HEADER_SIZE) return;

        uint8_t version = data[0];
        uint8_t type = data[1];
        if (version != 0x01 || (type != PACKET_AUDIO && type != PACKET_AUDIO_PCM)) return;

        uint32_t seq;
        uint64_t timestamp;
        uint16_t payloadLen;
        memcpy(&seq, data + 2, 4);
        memcpy(&timestamp, data + 6, 8);
        memcpy(&payloadLen, data + 14, 2);
        if (payloadLen == 0 || length < HEADER_SIZE + payloadLen) return;
        const uint8_t* payload = data + HEADER_SIZE;

        auto now = std::chrono::steady_clock::now();
        double feedGapMs = std::chrono::duration<double, std::milli>(now - lastFeedTime_).count();
        lastFeedTime_ = now;
        feedCount_++;

        const int cfgSamples = std::max(48, g_frameSamples.load(std::memory_order_relaxed));
        const double expectedFeedMs = (cfgSamples * 1000.0) / SAMPLE_RATE;
        if (feedGapMs > std::max(15.0, expectedFeedMs * 2.5) && feedCount_ > 1) {
            largeFeedGapCount_++;
            if (largeFeedGapCount_ <= 20 || (largeFeedGapCount_ % 50) == 0) {
                LOGI("[FEED] LARGE GAP #%llu: %.1fms between feeds (seq=%u, jbufMs=%.1f)",
                     (unsigned long long)largeFeedGapCount_, feedGapMs, seq,
                     jitterBuffer_.queuedSampleFrames() * 1000.0 / SAMPLE_RATE);
            }
        }

        AudioFrame frame;
        frame.sequence = seq;
        frame.timestamp = timestamp;
        double decodeMs = 0.0;

        if (type == PACKET_AUDIO_PCM) {
            // Zero-lookahead Raw 16-bit Stereo PCM fast path (4 bytes per stereo frame)
            if ((payloadLen % 4) != 0) return;
            int pcmFrames = payloadLen / 4;
            if (pcmFrames <= 0 || pcmFrames > AudioFrame::maxFrames) return;
            memcpy(frame.samples, payload, static_cast<size_t>(pcmFrames) * 4);
            frame.frameCount = pcmFrames;
        } else {
            // Opus decode path (receive thread only, never the render callback)
            if (!decoder_) return;
            auto beforeDecode = std::chrono::steady_clock::now();
            int decoded = opus_decode(decoder_, payload, payloadLen,
                                      frame.samples, AudioFrame::maxFrames, 0);
            decodeMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - beforeDecode).count();
            if (decoded <= 0) {
                LOGE("Opus decode error: %s (payloadLen=%u)", opus_strerror(decoded), payloadLen);
                decodeErrors_++;
                return;
            }
            frame.frameCount = decoded;
            if (decodeMs > 2.0) {
                slowDecodes_++;
                if (slowDecodes_ <= 10 || (slowDecodes_ % 50) == 0) {
                    LOGI("[FEED] SLOW decode #%llu: %.2fms", (unsigned long long)slowDecodes_, decodeMs);
                }
            }
        }

        jitterBuffer_.push(frame);

        // Periodic feed stats (every ~5 seconds)
        const uint64_t logInterval = static_cast<uint64_t>(std::max(100.0, 5000.0 / expectedFeedMs));
        if (feedCount_ <= 5 || (logInterval > 0 && (feedCount_ % logInterval) == 0)) {
            LOGI("[FEED] #%llu (%s): seq=%u, len=%u, frames=%d, decodeMs=%.2f, gap=%.1fms, "
                 "jbufMs=%.1f, largeGaps=%llu, slowDec=%llu, decErr=%llu",
                 (unsigned long long)feedCount_, type == PACKET_AUDIO_PCM ? "PCM" : "OPUS",
                 seq, payloadLen, frame.frameCount, decodeMs, feedGapMs,
                 jitterBuffer_.queuedSampleFrames() * 1000.0 / SAMPLE_RATE,
                 (unsigned long long)largeFeedGapCount_, (unsigned long long)slowDecodes_,
                 (unsigned long long)decodeErrors_);
            jitterBuffer_.logStats();
        }
    }

private:
    bool buildUnitLocked(bool capture) {
        AudioComponentDescription description{};
        description.componentType = kAudioUnitType_Output;
        description.componentSubType = kAudioUnitSubType_RemoteIO;
        description.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent component = AudioComponentFindNext(nullptr, &description);
        if (!component) {
            LOGE("RemoteIO component not found");
            return false;
        }

        AudioComponentInstance unit = nullptr;
        OSStatus status = AudioComponentInstanceNew(component, &unit);
        if (status != noErr || !unit) {
            LOGE("AudioComponentInstanceNew failed: %d", (int)status);
            return false;
        }

        auto fail = [&](const char* step, OSStatus err) {
            LOGE("RemoteIO %s failed: %d (capture=%d)", step, (int)err, capture ? 1 : 0);
            AudioComponentInstanceDispose(unit);
            return false;
        };

        // The output element always runs (it drives timing for capture-only use too).
        UInt32 enable = 1;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                      kAudioUnitScope_Output, 0, &enable, sizeof(enable));
        if (status != noErr) return fail("enable output", status);

        UInt32 enableInput = capture ? 1 : 0;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                      kAudioUnitScope_Input, 1, &enableInput, sizeof(enableInput));
        if (status != noErr) return fail("enable input", status);

        // Client formats; RemoteIO converts to and from the hardware rate (e.g. 16/24 kHz HFP).
        AudioStreamBasicDescription outputFormat = pcm16Format(CHANNELS);
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                                      kAudioUnitScope_Input, 0, &outputFormat, sizeof(outputFormat));
        if (status != noErr) return fail("output format", status);

        UInt32 maxFrames = MAX_IO_FRAMES;
        AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice,
                             kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));

        AURenderCallbackStruct render{};
        render.inputProc = &IosAudioEngine::renderCallback;
        render.inputProcRefCon = this;
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback,
                                      kAudioUnitScope_Input, 0, &render, sizeof(render));
        if (status != noErr) return fail("render callback", status);

        if (capture) {
            AudioStreamBasicDescription inputFormat = pcm16Format(MIC_CHANNELS);
            status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                                          kAudioUnitScope_Output, 1, &inputFormat, sizeof(inputFormat));
            if (status != noErr) return fail("input format", status);

            AURenderCallbackStruct input{};
            input.inputProc = &IosAudioEngine::inputCallback;
            input.inputProcRefCon = this;
            status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_SetInputCallback,
                                          kAudioUnitScope_Global, 1, &input, sizeof(input));
            if (status != noErr) return fail("input callback", status);
        }

        status = AudioUnitInitialize(unit);
        if (status != noErr) return fail("initialize", status);

        // Reset state owned by the real-time callbacks before they can run.
        playbackFrame_.reset();
        remainingPlaybackFrames_.store(0, std::memory_order_relaxed);
        micAccumFrames_ = 0;
        receivedFrames_.store(false);
        ioUnit_.store(unit);
        playbackActive_.store(playbackWanted_.load());
        captureActive_.store(capture);

        status = AudioOutputUnitStart(unit);
        if (status != noErr) {
            playbackActive_.store(false);
            captureActive_.store(false);
            ioUnit_.store(nullptr);
            AudioUnitUninitialize(unit);
            return fail("start", status);
        }

        // Output scope of bus 0 is the hardware side of the output element.
        AudioStreamBasicDescription hardwareFormat{};
        UInt32 size = sizeof(hardwareFormat);
        AudioUnitGetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0,
                             &hardwareFormat, &size);
        LOGI("RemoteIO started: playback=%d, capture=%d, hardwareRate=%.0f",
             playbackWanted_.load() ? 1 : 0, capture ? 1 : 0, hardwareFormat.mSampleRate);
        return true;
    }

    void teardownUnitLocked() {
        AudioComponentInstance unit = ioUnit_.load();
        if (!unit) return;
        // AudioOutputUnitStop returns after the I/O thread has left the callbacks.
        AudioOutputUnitStop(unit);
        playbackActive_.store(false);
        captureActive_.store(false);
        AudioUnitUninitialize(unit);
        AudioComponentInstanceDispose(unit);
        ioUnit_.store(nullptr);
        receivedFrames_.store(false);
        playbackFrame_.reset();
        remainingPlaybackFrames_.store(0, std::memory_order_relaxed);
        micAccumFrames_ = 0;
        LOGI("RemoteIO stopped");
    }

    static OSStatus renderCallback(void* refCon, AudioUnitRenderActionFlags* flags,
                                   const AudioTimeStamp*, UInt32, UInt32 numFrames,
                                   AudioBufferList* ioData) {
        auto* self = static_cast<IosAudioEngine*>(refCon);
        if (!ioData || ioData->mNumberBuffers < 1 || !ioData->mBuffers[0].mData) return noErr;
        auto* output = static_cast<int16_t*>(ioData->mBuffers[0].mData);
        const UInt32 capacity = ioData->mBuffers[0].mDataByteSize / (CHANNELS * sizeof(int16_t));
        const int frames = static_cast<int>(std::min(numFrames, capacity));
        if (!self->playbackActive_.load(std::memory_order_relaxed)) {
            memset(ioData->mBuffers[0].mData, 0, ioData->mBuffers[0].mDataByteSize);
            if (flags) *flags |= kAudioUnitRenderAction_OutputIsSilence;
            return noErr;
        }
        self->renderPlayback(output, frames);
        return noErr;
    }

    // Same rendering as the Android Oboe callback: jitter buffer -> playback frame, click-free
    // decay on underrun, app gain only (iOS applies the system volume after this callback).
    void renderPlayback(int16_t* output, int numFrames) {
        auto callbackStart = std::chrono::steady_clock::now();
        double callbackGapMs = std::chrono::duration<double, std::milli>(callbackStart - lastCallbackTime_).count();
        lastCallbackTime_ = callbackStart;
        callbackCount_++;

        const double expectedCallbackMs = (numFrames * 1000.0) / SAMPLE_RATE;
        if (callbackGapMs > std::max(10.0, expectedCallbackMs * 2.5) && callbackCount_ > 1) {
            largeCallbackGapCount_++;
            if (largeCallbackGapCount_ <= 20 || (largeCallbackGapCount_ % 50) == 0) {
                LOGI("[IO] LARGE CALLBACK GAP #%llu: %.1fms (numFrames=%d, jbufFrames=%d)",
                     (unsigned long long)largeCallbackGapCount_, callbackGapMs, numFrames,
                     jitterBuffer_.queuedSampleFrames());
            }
        }

        if (muted_.load(std::memory_order_relaxed)) {
            // Still drain the jitter buffer so it doesn't overflow while muted
            int drained = 0;
            while (drained < numFrames) {
                if (playbackFrame_.empty()) {
                    playbackFrame_.reset();
                    if (!jitterBuffer_.pop(playbackFrame_.frame)) break;
                }
                drained += playbackFrame_.copyTo(output + drained * CHANNELS, numFrames - drained);
            }
            remainingPlaybackFrames_.store(playbackFrame_.remaining(), std::memory_order_relaxed);
            memset(output, 0, static_cast<size_t>(numFrames) * CHANNELS * sizeof(int16_t));
            lastSampleL_ = 0;
            lastSampleR_ = 0;
            return;
        }

        int framesWritten = 0;
        int underrunsThisCallback = 0;
        while (framesWritten < numFrames) {
            if (playbackFrame_.empty()) {
                playbackFrame_.reset();
                jitterBuffer_.pop(playbackFrame_.frame);
            }
            if (!playbackFrame_.empty()) {
                int copied = playbackFrame_.copyTo(output + framesWritten * CHANNELS, numFrames - framesWritten);
                for (int i = 0; i < copied * CHANNELS; i++) {
                    int16_t s = output[framesWritten * CHANNELS + i];
                    int16_t absS = s < 0 ? static_cast<int16_t>(-s) : s;
                    if (absS > outputPeak_) outputPeak_ = absS;
                }
                if (copied > 0) {
                    int lastIdx = (framesWritten + copied - 1) * CHANNELS;
                    lastSampleL_ = output[lastIdx];
                    lastSampleR_ = output[lastIdx + 1];
                }
                framesWritten += copied;
            } else {
                // Jitter buffer empty/re-priming: smoothly decay the last stereo sample to zero.
                int missingFrames = numFrames - framesWritten;
                underrunsThisCallback++;
                totalPlaybackUnderruns_++;
                totalSilenceFrames_ += missingFrames;
                int16_t* dst = output + framesWritten * CHANNELS;
                for (int i = 0; i < missingFrames; i++) {
                    lastSampleL_ = static_cast<int16_t>((static_cast<int32_t>(lastSampleL_) * 248) / 256);
                    lastSampleR_ = static_cast<int16_t>((static_cast<int32_t>(lastSampleR_) * 248) / 256);
                    dst[i * 2] = lastSampleL_;
                    dst[i * 2 + 1] = lastSampleR_;
                }
                framesWritten += missingFrames;
            }
        }
        remainingPlaybackFrames_.store(playbackFrame_.remaining(), std::memory_order_relaxed);

        if (underrunsThisCallback > 0 &&
            (totalPlaybackUnderruns_ <= 30 || (totalPlaybackUnderruns_ % 50) == 0)) {
            LOGI("[IO] *** UNDERRUN #%llu in callback #%llu: jbufFrames=%d, gap=%.1fms",
                 (unsigned long long)totalPlaybackUnderruns_, (unsigned long long)callbackCount_,
                 jitterBuffer_.queuedSampleFrames(), callbackGapMs);
        }

        const float vol = volume_.load(std::memory_order_relaxed);
        if (vol <= 0.0001f) {
            memset(output, 0, static_cast<size_t>(numFrames) * CHANNELS * sizeof(int16_t));
        } else if (vol < 0.999f) {
            for (int i = 0; i < numFrames * CHANNELS; i++) {
                output[i] = static_cast<int16_t>(output[i] * vol);
            }
        }
        for (int i = 0; i < numFrames * CHANNELS; ++i) {
            renderedPeak_ = std::max(renderedPeak_, std::abs(static_cast<int32_t>(output[i])));
        }

        // Periodic callback stats (every ~3 seconds regardless of callback size)
        framesSinceLog_ += numFrames;
        if (callbackCount_ <= 3 || framesSinceLog_ >= SAMPLE_RATE * 3) {
            framesSinceLog_ = 0;
            double callbackDurationMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - callbackStart).count();
            LOGI("[IO] Callback #%llu: numFrames=%d, gap=%.1fms, dur=%.2fms, jbufMs=%.1f, rem=%d, "
                 "peak=%d, renderedPeak=%d, appGain=%.4f, underruns=%llu, fadeFrames=%llu",
                 (unsigned long long)callbackCount_, numFrames, callbackGapMs, callbackDurationMs,
                 jitterBuffer_.queuedSampleFrames() * 1000.0 / SAMPLE_RATE,
                 playbackFrame_.remaining(), (int)outputPeak_, renderedPeak_, vol,
                 (unsigned long long)totalPlaybackUnderruns_, (unsigned long long)totalSilenceFrames_);
            outputPeak_ = 0;
            renderedPeak_ = 0;
        }
    }

    static OSStatus inputCallback(void* refCon, AudioUnitRenderActionFlags* flags,
                                  const AudioTimeStamp* timeStamp, UInt32 bus, UInt32 numFrames,
                                  AudioBufferList*) {
        auto* self = static_cast<IosAudioEngine*>(refCon);
        AudioUnit unit = self->ioUnit_.load(std::memory_order_acquire);
        if (!unit || numFrames == 0 || numFrames > MAX_IO_FRAMES) return noErr;

        AudioBufferList buffers{};
        buffers.mNumberBuffers = 1;
        buffers.mBuffers[0].mNumberChannels = MIC_CHANNELS;
        buffers.mBuffers[0].mDataByteSize = numFrames * MIC_CHANNELS * static_cast<UInt32>(sizeof(int16_t));
        buffers.mBuffers[0].mData = self->micInput_;
        OSStatus status = AudioUnitRender(unit, flags, timeStamp, bus, numFrames, &buffers);
        if (status != noErr) {
            if (++self->micRenderErrors_ <= 10) LOGE("Microphone AudioUnitRender failed: %d", (int)status);
            return status;
        }
        self->captureFrames(self->micInput_, static_cast<int>(numFrames));
        return noErr;
    }

    // Same packetization as the Android recorder: Opus frames of the server's frame size.
    void captureFrames(const int16_t* input, int numFrames) {
        if (!encoder_ || !captureActive_.load(std::memory_order_relaxed)) return;
        if (numFrames > 0) receivedFrames_.store(true, std::memory_order_relaxed);
        const bool isMuted = micMuted_.load(std::memory_order_relaxed);
        int fms = g_frameSizeMs.load(std::memory_order_relaxed);
        if (fms != 5 && fms != 10 && fms != 20) fms = 10;
        const int encodeFrames = fms * (SAMPLE_RATE / 1000); // 240 (5ms), 480 (10ms), or 960 (20ms)

        int framesRead = 0;
        while (framesRead < numFrames) {
            int space = MIC_ACCUM_CAPACITY - micAccumFrames_;
            if (space <= 0) {
                micAccumFrames_ = 0;
                space = MIC_ACCUM_CAPACITY;
            }
            int toCopy = std::min(numFrames - framesRead, space);
            if (isMuted) {
                memset(micAccum_ + micAccumFrames_, 0, static_cast<size_t>(toCopy) * sizeof(int16_t));
            } else {
                memcpy(micAccum_ + micAccumFrames_, input + framesRead, static_cast<size_t>(toCopy) * sizeof(int16_t));
            }
            micAccumFrames_ += toCopy;
            framesRead += toCopy;

            while (micAccumFrames_ >= encodeFrames) {
                uint8_t packet[1500];
                int opusLen = opus_encode(encoder_, micAccum_, encodeFrames, packet + HEADER_SIZE, 1200);
                if (opusLen > 0) {
                    uint64_t timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - micStreamStart_).count();
                    packet[0] = 0x01;             // Version
                    packet[1] = PACKET_MIC_AUDIO; // Type = Mic Audio (0x04)
                    uint32_t seq = micSequence_++;
                    uint16_t payloadLen = static_cast<uint16_t>(opusLen);
                    memcpy(packet + 2, &seq, 4);
                    memcpy(packet + 6, &timestamp, 8);
                    memcpy(packet + 14, &payloadLen, 2);
                    sendEncryptedMic(packet, HEADER_SIZE + opusLen);
                }
                int leftover = micAccumFrames_ - encodeFrames;
                if (leftover > 0) {
                    memmove(micAccum_, micAccum_ + encodeFrames, static_cast<size_t>(leftover) * sizeof(int16_t));
                }
                micAccumFrames_ = leftover;
            }
        }
    }

    std::recursive_mutex lifecycleMutex_;
    std::atomic<AudioComponentInstance> ioUnit_{nullptr};
    std::atomic<bool> playbackWanted_{false};
    std::atomic<bool> captureWanted_{false};
    std::atomic<bool> playbackActive_{false};
    std::atomic<bool> captureActive_{false};

    // Playback
    OpusDecoder* decoder_ = nullptr;
    JitterBuffer jitterBuffer_;
    PlaybackFrame playbackFrame_;              // render callback only
    std::atomic<int> remainingPlaybackFrames_{0};
    std::atomic<bool> muted_{false};
    std::atomic<float> volume_{1.0f};
    int16_t lastSampleL_ = 0;
    int16_t lastSampleR_ = 0;
    std::chrono::steady_clock::time_point lastFeedTime_ = std::chrono::steady_clock::now();
    uint64_t feedCount_ = 0;
    uint64_t largeFeedGapCount_ = 0;
    uint64_t slowDecodes_ = 0;
    uint64_t decodeErrors_ = 0;
    std::chrono::steady_clock::time_point lastCallbackTime_ = std::chrono::steady_clock::now();
    uint64_t callbackCount_ = 0;
    int32_t framesSinceLog_ = 0;
    uint64_t largeCallbackGapCount_ = 0;
    uint64_t totalPlaybackUnderruns_ = 0;
    uint64_t totalSilenceFrames_ = 0;
    int16_t outputPeak_ = 0;
    int32_t renderedPeak_ = 0;

    // Microphone
    static constexpr int MIC_ACCUM_CAPACITY = AudioFrame::maxFrames * 2;
    OpusEncoder* encoder_ = nullptr;
    std::atomic<bool> micMuted_{false};
    std::atomic<bool> receivedFrames_{false};
    std::chrono::steady_clock::time_point micStreamStart_ = std::chrono::steady_clock::now();
    uint32_t micSequence_ = 0;                 // input callback only
    int16_t micInput_[MAX_IO_FRAMES * MIC_CHANNELS]{};
    int16_t micAccum_[MIC_ACCUM_CAPACITY]{};
    int micAccumFrames_ = 0;
    uint32_t micRenderErrors_ = 0;
};

static IosAudioEngine g_engine;

// --- ConnectionManager (DTLS + connection protocol), same as the Android client ---

static constexpr uint8_t PACKET_KEEPALIVE = 0x02;
static constexpr uint8_t PACKET_CONTROL = 0x03;
static constexpr uint8_t PACKET_MEDIA_INFO = 0x05;
static constexpr uint8_t PACKET_PING = 0x06;
static constexpr uint8_t PACKET_PONG = 0x07;
static constexpr uint8_t PACKET_SETTINGS = 0x08;
static constexpr uint8_t CTRL_DISCONNECT = 0x03;

class ConnectionManager {
public:
    ~ConnectionManager() { disconnect(); }

    // Blocking connect runs on a Swift background queue, with bounded network deadlines.
    std::string connect(const char* serverIp, int serverPort, const char* deviceName,
                        const char* deviceId, const char* pskHex) {
        cancelled_ = true;
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        disconnect();
        cancelled_ = false;
        const std::string name(deviceName), id(deviceId);
        if (!SecurePairing::validField(name, 128) || !SecurePairing::validField(id, 128))
            return "error|Invalid device identity";
        SecurePairing exchange;
        if (!exchange.generate()) return "error|Key generation failed";
        socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (socket_ < 0) return "error|socket_failed";
        auto fail = [&](const std::string& reason) {
            dtlsSession_.reset();
            dtlsActive_ = false;
            close(socket_);
            socket_ = -1;
            return reason;
        };
        serverAddr_ = {};
        serverAddr_.sin_family = AF_INET;
        serverAddr_.sin_port = htons(serverPort);
        if (inet_pton(AF_INET, serverIp, &serverAddr_.sin_addr) != 1) return fail("error|invalid_ip");
        int sockBufBytes = 262144, tos = 0xB8;
        setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, &sockBufBytes, sizeof(sockBufBytes));
        setsockopt(socket_, SOL_SOCKET, SO_SNDBUF, &sockBufBytes, sizeof(sockBufBytes));
        setsockopt(socket_, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
        timeval tv{0, 100000};
        setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        int lastSendErrno = 0;
        auto sendText = [&](const std::string& msg) {
            if (sendto(socket_, msg.data(), msg.size(), 0, (sockaddr*)&serverAddr_, sizeof(serverAddr_)) < 0)
                lastSendErrno = errno;
        };
        auto receive = [&](uint8_t* data, size_t size) {
            sockaddr_in from{};
            socklen_t fromLen = sizeof(from);
            ssize_t n = recvfrom(socket_, data, size, 0, (sockaddr*)&from, &fromLen);
            return n > 0 && from.sin_addr.s_addr == serverAddr_.sin_addr.s_addr &&
                from.sin_port == serverAddr_.sin_port ? static_cast<int>(n) : 0;
        };
        std::string key = SecurePairing::validStoredKey(pskHex) ? pskHex : "";
        const std::string hello = "AB_CONNECT2|" + name + "|" + id + "|" +
            SecurePairing::commitment(name, id, exchange.publicKey()) + "|" + (key.empty() ? "pair" : "resume");
        sendText(hello);
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        auto retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        std::string serverPublic, newKey;
        bool accepted = false;
        bool heardFromServer = false;
        uint8_t packet[4096];
        while (!cancelled_ && std::chrono::steady_clock::now() < deadline) {
            int n = receive(packet, sizeof(packet));
            if (n > 0) {
                heardFromServer = true;
                const std::string msg(reinterpret_cast<char*>(packet), n);
                if (msg.rfind("AB_REJECT|", 0) == 0) return fail("rejected|" + msg.substr(10));
                if (msg.rfind("AB_KEY2|", 0) == 0) {
                    const auto pub = msg.substr(8);
                    // Never allow a challenge to change after the public key reveal.
                    if (!serverPublic.empty() && serverPublic != pub) return fail("error|Pairing key changed");
                    if (serverPublic.empty()) {
                        std::string code;
                        if (!exchange.derive(pub, name, id, false, newKey, code)) return fail("error|Invalid pairing key");
                        serverPublic = pub;
                        key = newKey;
                        notifyDart("onPairPending", code.c_str());
                        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(35);
                    }
                    sendText("AB_KEY2|" + exchange.publicKey());
                } else if (msg == "AB_ACCEPT2") {
                    if (!SecurePairing::validStoredKey(key)) return fail("error|Pairing required");
                    accepted = true;
                    break;
                }
            }
            if (serverPublic.empty() && std::chrono::steady_clock::now() >= retry) {
                sendText(hello);
                retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            }
        }
        if (!accepted) {
            // iOS blocks LAN traffic until the user allows Local Network access.
            if (!cancelled_ && !heardFromServer &&
                (lastSendErrno == EHOSTUNREACH || lastSendErrno == ENETUNREACH || lastSendErrno == EPERM)) {
                LOGE("[CONN] sendto failed: errno=%d", lastSendErrno);
                return fail("error|Could not reach the PC. Check that Local Network access is on for "
                            "AudioBridge (Settings > Privacy & Security > Local Network) and that both "
                            "devices are on the same network.");
            }
            return fail("timeout");
        }
        dtlsSession_ = std::make_unique<DtlsSession>();
        if (!dtlsSession_->initClient(socket_, serverAddr_, id, DtlsSession::hexToBytes(key.substr(3))))
            return fail("dtls_failed");
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool ready = false;
        retry = std::chrono::steady_clock::now();
        while (!cancelled_ && std::chrono::steady_clock::now() < deadline) {
            if (!dtlsSession_->isEstablished()) {
                int ret = dtlsSession_->continueHandshake();
                if (ret != 0 && ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE)
                    return fail("dtls_failed");
            } else {
                if (std::chrono::steady_clock::now() >= retry) {
                    if (dtlsSession_->send(reinterpret_cast<const uint8_t*>("AB_READY2"), 9) != 9) return fail("dtls_failed");
                    retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
                }
                uint8_t plain[4096];
                int n = dtlsSession_->recv(plain, sizeof(plain));
                if (n == 9 && memcmp(plain, "AB_READY2", 9) == 0) { ready = true; break; }
                if (n < 0) return fail("dtls_failed");
            }
            int n = receive(packet, sizeof(packet));
            if (n > 0 && packet[0] >= 20 && packet[0] <= 25) dtlsSession_->pushReceivedData(packet, n);
        }
        if (!ready || cancelled_) return fail("dtls_failed");
        dtlsActive_ = true;
        streamStart_ = std::chrono::steady_clock::now();
        lastServerPacket_ = streamStart_;
        sequence_ = 0;
        connected_ = true;
        micThread_ = std::thread(&ConnectionManager::micSendLoop, this);
        recvThread_ = std::thread(&ConnectionManager::recvLoop, this);
        return newKey.empty() ? "accepted" : "accepted|" + newKey;
    }

    void enqueueMic(const uint8_t* data, size_t len) {
        if (!connected_ || len > 1500) return;
        // The real-time callback must never wait for encryption or a network send.
        std::unique_lock<std::mutex> lock(micMutex_, std::try_to_lock);
        if (!lock || !connected_ || micCount_ == 8) return;
        auto& packet = micPackets_[(micHead_ + micCount_) % 8];
        memcpy(packet.data, data, len);
        packet.len = len;
        ++micCount_;
        micCv_.notify_one();
    }

    void disconnect() {
        // Cancel an in-flight handshake before waiting for its owner. Receive
        // deadlines are 100 ms, so teardown never frees a live TLS context.
        cancelled_ = true;
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        const bool wasConnected = connected_.exchange(false);
        const bool hasResources = wasConnected || recvThread_.joinable() || (socket_ >= 0) || (dtlsSession_ != nullptr);
        if (!hasResources) return;

        LOGI("[CONN] Disconnecting (wasConnected=%d)...", wasConnected ? 1 : 0);
        if (wasConnected && socket_ >= 0) {
            uint8_t packet[17];
            writeHeader(packet, PACKET_CONTROL, 1);
            packet[16] = CTRL_DISCONNECT;
            sendPacket(packet, 17);
        }

        micCv_.notify_all();
        if (micThread_.joinable()) micThread_.join();
        {
            std::lock_guard<std::mutex> lock(micMutex_);
            micCount_ = 0;
            micHead_ = 0;
        }

        if (recvThread_.joinable()) {
            if (recvThread_.get_id() == std::this_thread::get_id()) {
                recvThread_.detach();
            } else {
                recvThread_.join();
            }
        }

        {
            std::lock_guard<std::mutex> lock(dtlsMutex_);
            dtlsActive_ = false;
            dtlsSession_.reset();
        }

        if (socket_ >= 0) {
            close(socket_);
            socket_ = -1;
        }
        LOGI("[CONN] Disconnected");
    }

    void sendControl(uint8_t cmd) {
        if (!connected_) return;
        uint8_t packet[17];
        writeHeader(packet, PACKET_CONTROL, 1);
        packet[16] = cmd;
        sendPacket(packet, 17);
    }

    bool sendDesktopControl(uint32_t request, uint32_t revision, uint32_t command, int32_t value) {
        if (!connected_) return false;
        uint8_t packet[32]{};
        writeHeader(packet, 0x0b, 16);
        const uint32_t fields[] = {request, revision, command, static_cast<uint32_t>(value)};
        for (size_t field = 0; field < 4; ++field)
            for (size_t byte = 0; byte < 4; ++byte)
                packet[16 + field * 4 + byte] = uint8_t(fields[field] >> (byte * 8));
        sendPacket(packet, sizeof(packet));
        return true;
    }

    void sendKeepalive() {
        if (!connected_) return;
        uint8_t packet[16];
        writeHeader(packet, PACKET_KEEPALIVE, 0);
        sendPacket(packet, 16);
    }

    void sendPing() {
        if (!connected_) return;
        uint8_t packet[16];
        writeHeader(packet, PACKET_PING, 0);
        lastPingSent_ = std::chrono::steady_clock::now();
        pingPending_ = true;
        sendPacket(packet, 16);
    }

    double getRtt() const { return rttMs_.load(); }
    bool isConnected() const { return connected_.load(); }
    bool isDtlsActive() const { return dtlsActive_.load(); }

private:
    void writeHeader(uint8_t* buf, uint8_t type, uint16_t payloadLen) {
        uint64_t timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - streamStart_).count();
        buf[0] = 0x01;
        buf[1] = type;
        uint32_t seq = sequence_++;
        memcpy(buf + 2, &seq, 4);
        memcpy(buf + 6, &timestamp, 8);
        memcpy(buf + 14, &payloadLen, 2);
    }

    void sendPacket(const uint8_t* data, size_t len) {
        std::lock_guard<std::mutex> lock(dtlsMutex_);
        if (dtlsActive_ && dtlsSession_) dtlsSession_->send(data, len);
    }

    void micSendLoop() {
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        while (connected_) {
            MicPacket packet;
            {
                std::unique_lock<std::mutex> lock(micMutex_);
                micCv_.wait_for(lock, std::chrono::milliseconds(100), [this] { return !connected_ || micCount_ > 0; });
                if (!connected_) break;
                if (micCount_ == 0) continue;
                packet = micPackets_[micHead_];
                micHead_ = (micHead_ + 1) % 8;
                --micCount_;
            }
            sendPacket(packet.data, packet.len);
        }
    }

    void recvLoop() {
        LOGI("[RECV] Thread started");
        // Highest non-realtime QoS so UI work doesn't delay packets into the jitter buffer.
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        char buf[4096];
        sockaddr_in fromAddr{};
        socklen_t fromLen;

        while (connected_) {
            // Unauthenticated traffic must not keep a dead session alive.
            if (std::chrono::steady_clock::now() - lastServerPacket_ > std::chrono::seconds(5)) {
                LOGI("[RECV] Server timeout");
                connected_ = false;
                notifyDart("onDisconnected", "timeout");
                break;
            }
            fromLen = sizeof(fromAddr);
            ssize_t received = recvfrom(socket_, buf, sizeof(buf), 0, (sockaddr*)&fromAddr, &fromLen);
            if (received <= 0) continue;
            if (fromAddr.sin_addr.s_addr != serverAddr_.sin_addr.s_addr ||
                fromAddr.sin_port != serverAddr_.sin_port) continue;
            uint8_t firstByte = (uint8_t)buf[0];

            // DTLS record
            if (dtlsActive_ && dtlsSession_ && firstByte >= 20 && firstByte <= 25) {
                uint8_t plainBuf[2048];
                int n;
                {
                    std::lock_guard<std::mutex> lock(dtlsMutex_);
                    dtlsSession_->pushReceivedData((const uint8_t*)buf, static_cast<size_t>(received));
                    n = dtlsSession_->recv(plainBuf, sizeof(plainBuf));
                }
                if (n > 0) {
                    lastServerPacket_ = std::chrono::steady_clock::now();
                    processPacket(plainBuf, n);
                } else if (n < 0 && n != MBEDTLS_ERR_SSL_WANT_READ) {
                    LOGE("[RECV] DTLS recv error: -0x%04x", -n);
                    connected_ = false;
                    notifyDart("onDisconnected", "dtls_error");
                    break;
                }
            }
        }
        LOGI("[RECV] Thread exiting");
    }

    void processPacket(const uint8_t* data, int len) {
        if (len < 16 || data[0] != 1) return;
        uint16_t declaredLen;
        memcpy(&declaredLen, data + 14, 2);
        if (len != 16 + declaredLen) return;

        switch (data[1]) {
            case PACKET_AUDIO:
            case PACKET_AUDIO_PCM:
                g_engine.feedPacket(data, len);
                break;

            case PACKET_KEEPALIVE:
                break;

            case PACKET_CONTROL:
                if (len >= 17 && data[16] == CTRL_DISCONNECT) {
                    LOGI("[RECV] Server sent disconnect");
                    connected_ = false;
                    notifyDart("onDisconnected", "server_disconnect");
                }
                break;

            case 0x0a: // Encrypted multi-stream status: mic ownership, phone count.
                if (len == 18) {
                    const std::string status = std::string("{\"micAllowed\":") +
                        (data[16] ? "true" : "false") + ",\"clients\":" + std::to_string(data[17]) + "}";
                    notifyDart("onSessionInfo", status.c_str());
                }
                break;

            case 0x0b:
            case 0x0c: {
                uint16_t payloadLen;
                memcpy(&payloadLen, data + 14, 2);
                if (payloadLen > 0 && payloadLen <= 2032 && len == 16 + payloadLen) {
                    const std::string json(reinterpret_cast<const char*>(data + 16), payloadLen);
                    if (json.find('\0') == std::string::npos)
                        notifyDart(data[1] == 0x0b ? "onDesktopState" : "onDesktopResult", json.c_str());
                }
                break;
            }

            case PACKET_MEDIA_INFO: {
                uint16_t payloadLen;
                memcpy(&payloadLen, data + 14, 2);
                if (len >= 16 + payloadLen) {
                    std::string json((const char*)data + 16, payloadLen);
                    notifyDart("onMediaInfo", json.c_str());
                }
                break;
            }

            case PACKET_PING: {
                uint8_t pong[16];
                writeHeader(pong, PACKET_PONG, 0);
                memcpy(pong + 6, data + 6, 8); // echo timestamp
                sendPacket(pong, 16);
                break;
            }

            case PACKET_PONG:
                if (pingPending_) {
                    double rtt = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - lastPingSent_).count();
                    pingPending_ = false;
                    double prev = rttMs_.load();
                    rttMs_.store(prev == 0.0 ? rtt : (prev * 0.7 + rtt * 0.3));
                }
                break;

            case PACKET_SETTINGS:
                if (len >= 18) {
                    uint16_t jitterMs = 10;
                    memcpy(&jitterMs, data + 16, 2);
                    uint16_t frameMs = 5;
                    if (len >= 20) {
                        memcpy(&frameMs, data + 18, 2);
                        if (frameMs == 2 || frameMs == 5 || frameMs == 10 || frameMs == 20) {
                            g_frameSizeMs.store((int)frameMs);
                            notifyDart("onFrameSizeUpdate", std::to_string(frameMs).c_str());
                        }
                    }
                    uint16_t frameSamples = (frameMs == 2) ? 120 : (uint16_t)(frameMs * 48);
                    bool isPcm = false;
                    if (len >= 24) {
                        uint16_t wireSamples = 0;
                        memcpy(&wireSamples, data + 20, 2);
                        if (wireSamples >= 48 && wireSamples <= 960) frameSamples = wireSamples;
                        isPcm = (data[22] != 0);
                    }
                    g_frameSamples.store((int)frameSamples);
                    g_isRawPcm.store(isPcm);
                    LOGI("[RECV] Settings: jitter=%u ms, frame=%u (%u samples = %.2f ms), codec=%s",
                         jitterMs, frameMs, frameSamples, frameSamples * 1000.0 / SAMPLE_RATE,
                         isPcm ? "PCM" : "Opus");

                    g_engine.setJitterBufferMs(jitterMs);
                    notifyDart("onSettingsUpdate", std::to_string(jitterMs).c_str());

                    char cfgJson[128];
                    snprintf(cfgJson, sizeof(cfgJson), "{\"jitter\":%u,\"samples\":%u,\"pcm\":%s}",
                             (unsigned)jitterMs, (unsigned)frameSamples, isPcm ? "true" : "false");
                    notifyDart("onStreamConfig", cfgJson);
                }
                break;
        }
    }

    std::recursive_mutex lifecycleMutex_;
    std::atomic<bool> cancelled_{false};
    struct MicPacket { uint8_t data[1500]; size_t len = 0; };
    MicPacket micPackets_[8];
    size_t micHead_ = 0, micCount_ = 0;
    std::mutex micMutex_;
    std::condition_variable micCv_;
    std::thread micThread_;
    int socket_ = -1;
    sockaddr_in serverAddr_{};
    std::unique_ptr<DtlsSession> dtlsSession_;
    std::mutex dtlsMutex_;
    std::atomic<bool> dtlsActive_{false};
    std::atomic<bool> connected_{false};
    std::thread recvThread_;
    std::chrono::steady_clock::time_point streamStart_;
    std::chrono::steady_clock::time_point lastServerPacket_;
    std::chrono::steady_clock::time_point lastPingSent_;
    std::atomic<bool> pingPending_{false};
    std::atomic<double> rttMs_{0.0};
    std::atomic<uint32_t> sequence_{0};
};

static ConnectionManager g_connection;

static void sendEncryptedMic(const uint8_t* data, size_t len) {
    g_connection.enqueueMic(data, len);
}

// --- C API ---

extern "C" {

void ab_set_event_handler(ab_event_handler handler) { g_eventHandler.store(handler); }

void ab_audio_halt(void) { g_engine.halt(); }
bool ab_audio_apply(bool playback, bool capture) { return g_engine.apply(playback, capture); }
ab_audio_state ab_get_audio_state(void) { return g_engine.state(); }

void ab_player_feed(const uint8_t* data, int32_t length) {
    if (data && length > 0) g_engine.feedPacket(data, length);
}
void ab_player_set_muted(bool muted) { g_engine.setMuted(muted); }
void ab_player_set_volume(float volume) { g_engine.setVolume(volume); }
double ab_player_latency_ms(void) { return g_engine.getLatency(); }
float ab_player_output_peak(void) { return g_engine.getOutputPeakLevel(); }
void ab_mic_set_muted(bool muted) { g_engine.setMicMuted(muted); }

char* ab_connect(const char* server_ip, int32_t server_port, const char* device_name,
                 const char* device_id, const char* psk_hex) {
    const std::string result = g_connection.connect(server_ip ? server_ip : "", server_port,
                                                    device_name ? device_name : "",
                                                    device_id ? device_id : "",
                                                    psk_hex ? psk_hex : "");
    return strdup(result.c_str());
}
void ab_free_string(char* value) { free(value); }
void ab_disconnect(void) { g_connection.disconnect(); }
void ab_send_control(int32_t command) { g_connection.sendControl(static_cast<uint8_t>(command)); }
bool ab_send_desktop_control(int32_t request, int32_t revision, int32_t command, int32_t value) {
    return g_connection.sendDesktopControl(static_cast<uint32_t>(request), static_cast<uint32_t>(revision),
                                           static_cast<uint32_t>(command), value);
}
void ab_send_keepalive(void) { g_connection.sendKeepalive(); }
void ab_send_ping(void) { g_connection.sendPing(); }
double ab_get_rtt(void) { return g_connection.getRtt(); }
bool ab_is_connected(void) { return g_connection.isConnected(); }
bool ab_is_dtls_active(void) { return g_connection.isDtlsActive(); }

} // extern "C"
