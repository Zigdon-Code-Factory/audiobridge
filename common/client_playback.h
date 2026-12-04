#pragma once
// PC audio playback on the phones, minus the audio device: decodes received packets
// (Opus or raw PCM) into the jitter buffer and renders 48 kHz stereo int16 for the
// device callback. The app layer (Oboe on Android, RemoteIO on iOS) owns the stream.
//
// Threading contract:
//   open(), close(), resetCursor(): only while the render callback cannot run.
//   decode(): the receive thread; the app serializes it with open()/close().
//   render(): the real-time callback only. It takes no lock except the jitter
//             buffer's short mutex and never touches the decoder.
//   Everything else is safe from any thread.
#include <opus.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "client_jitter_buffer.h"
#include "client_log.h"
#include "client_protocol.h"
#include "playback_frame.h"

namespace abclient {

class PlaybackPipeline {
public:
    // deviceTag prefixes callback diagnostics, e.g. "OBOE" or "IO".
    explicit PlaybackPipeline(const char* deviceTag) : deviceTag_(deviceTag) {}
    ~PlaybackPipeline() { close(); }
    PlaybackPipeline(const PlaybackPipeline&) = delete;
    PlaybackPipeline& operator=(const PlaybackPipeline&) = delete;

    // Starts a playback session: creates the decoder and clears queued audio and diagnostics.
    bool open() {
        close();
        int error = OPUS_OK;
        decoder_ = opus_decoder_create(SAMPLE_RATE, PLAYBACK_CHANNELS, &error);
        if (error != OPUS_OK || !decoder_) {
            AB_LOGE("Failed to create Opus decoder: %s", opus_strerror(error));
            decoder_ = nullptr;
            return false;
        }
        jitterBuffer_.reset();
        resetCursor();
        lastSampleL_ = 0;
        lastSampleR_ = 0;
        framesSinceLog_ = 0;
        callbackCount_ = 0;
        renderedPeak_ = 0;
        return true;
    }

    void close() {
        if (decoder_) {
            opus_decoder_destroy(decoder_);
            decoder_ = nullptr;
        }
        jitterBuffer_.reset();
        resetCursor();
    }

    bool isOpen() const { return decoder_ != nullptr; }

    // Drops the partially played packet held by the render callback.
    void resetCursor() {
        playbackFrame_.reset();
        remainingPlaybackFrames_.store(0, std::memory_order_relaxed);
    }

    // Discard stale packets queued while the audio device was opening.
    void trimPreStartBacklog() { jitterBuffer_.trimPreStartBacklog(); }

    void setMuted(bool muted) { muted_.store(muted); }
    bool isMuted() const { return muted_.load(); }
    void setVolume(float volume) { volume_.store(volume < 0.0f ? 0.0f : (volume > 1.0f ? 1.0f : volume)); }
    float volume() const { return volume_.load(); }

    // From the PC's stream settings.
    void setJitterTargetMs(int jitterMs) { jitterBuffer_.setTargetMs(jitterMs); }
    void setPacketFrames(int frames) { packetFrames_.store(frames, std::memory_order_relaxed); }

    // Jitter buffer plus the unplayed part of the current packet.
    double latencyMs() const {
        const int totalFrames = jitterBuffer_.queuedSampleFrames() +
                                remainingPlaybackFrames_.load(std::memory_order_relaxed);
        return (totalFrames * 1000.0) / SAMPLE_RATE;
    }

    // Peak since the last periodic callback log, 0..1.
    float outputPeakLevel() const {
        return outputPeak_.load(std::memory_order_relaxed) / 32768.0f;
    }

    const JitterBuffer& jitterBuffer() const { return jitterBuffer_; }

    // A complete PACKET_AUDIO or PACKET_AUDIO_PCM packet, header included.
    void decode(const uint8_t* data, int length) {
        PacketHeader header;
        if (length < HEADER_SIZE || !readHeader(data, static_cast<size_t>(length), header)) return;
        if (header.version != PROTOCOL_VERSION ||
            (header.type != PACKET_AUDIO && header.type != PACKET_AUDIO_PCM)) return;
        const uint16_t payloadLen = header.payloadLength;
        if (payloadLen == 0 || length < HEADER_SIZE + payloadLen) return;
        const uint8_t* payload = data + HEADER_SIZE;

        // Track feed timing
        auto now = std::chrono::steady_clock::now();
        double feedGapMs = std::chrono::duration<double, std::milli>(now - lastFeedTime_).count();
        lastFeedTime_ = now;
        feedCount_++;

        const int cfgSamples = std::max(48, packetFrames_.load(std::memory_order_relaxed));
        const double expectedFeedMs = (cfgSamples * 1000.0) / SAMPLE_RATE;
        if (feedGapMs > std::max(15.0, expectedFeedMs * 2.5) && feedCount_ > 1) {
            largeFeedGapCount_++;
            if (largeFeedGapCount_ <= 20 || (largeFeedGapCount_ % 50) == 0) {
                AB_LOGI("[FEED] LARGE GAP #%llu: %.1fms between feeds (seq=%u, jbufMs=%.1f)",
                        (unsigned long long)largeFeedGapCount_, feedGapMs, header.sequence,
                        jitterBuffer_.queuedSampleFrames() * 1000.0 / SAMPLE_RATE);
            }
        }

        AudioFrame frame;
        frame.sequence = header.sequence;
        frame.timestamp = header.timestamp;
        double decodeMs = 0.0;

        if (header.type == PACKET_AUDIO_PCM) {
            // Zero-lookahead Raw 16-bit Stereo PCM fast path (4 bytes per stereo frame)
            if ((payloadLen % 4) != 0) return;
            int pcmFrames = payloadLen / 4;
            if (pcmFrames <= 0 || pcmFrames > AudioFrame::maxFrames) return;
            std::memcpy(frame.samples, payload, static_cast<size_t>(pcmFrames) * 4);
            frame.frameCount = pcmFrames;
        } else {
            // Opus decode path (receive thread only — never the render callback)
            if (!decoder_) return;
            auto beforeDecode = std::chrono::steady_clock::now();
            int decoded = opus_decode(decoder_, payload, payloadLen,
                                      frame.samples, AudioFrame::maxFrames, 0);
            decodeMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - beforeDecode).count();
            if (decoded <= 0) {
                AB_LOGE("Opus decode error: %s (payloadLen=%u)", opus_strerror(decoded), payloadLen);
                decodeErrors_++;
                return;
            }
            frame.frameCount = decoded;
            if (decodeMs > 2.0) {
                slowDecodes_++;
                if (slowDecodes_ <= 10 || (slowDecodes_ % 50) == 0) {
                    AB_LOGI("[FEED] SLOW decode #%llu: %.2fms", (unsigned long long)slowDecodes_, decodeMs);
                }
            }
        }

        jitterBuffer_.push(frame);

        // Periodic feed stats (every ~5 seconds)
        const uint64_t logInterval = static_cast<uint64_t>(std::max(100.0, 5000.0 / expectedFeedMs));
        if (feedCount_ <= 5 || (logInterval > 0 && (feedCount_ % logInterval) == 0)) {
            AB_LOGI("[FEED] #%llu (%s): seq=%u, len=%u, frames=%d, decodeMs=%.2f, gap=%.1fms, "
                    "jbufMs=%.1f, largeGaps=%llu, slowDec=%llu, decErr=%llu",
                    (unsigned long long)feedCount_, header.type == PACKET_AUDIO_PCM ? "PCM" : "OPUS",
                    header.sequence, payloadLen, frame.frameCount, decodeMs, feedGapMs,
                    jitterBuffer_.queuedSampleFrames() * 1000.0 / SAMPLE_RATE,
                    (unsigned long long)largeFeedGapCount_, (unsigned long long)slowDecodes_,
                    (unsigned long long)decodeErrors_);
            jitterBuffer_.logStats();
        }
    }

    // Fills numFrames interleaved stereo frames. Underruns fade the last sample to
    // zero instead of clicking. Only the app gain is applied: Android and iOS apply
    // the system volume after the callback. Returns true when this call wrote the
    // periodic stats line, so the caller can log device details next to it.
    bool render(int16_t* output, int numFrames) {
        auto callbackStart = std::chrono::steady_clock::now();
        double callbackGapMs = std::chrono::duration<double, std::milli>(
            callbackStart - lastCallbackTime_).count();
        lastCallbackTime_ = callbackStart;
        callbackCount_++;

        const double expectedCallbackMs = (numFrames * 1000.0) / SAMPLE_RATE;
        if (callbackGapMs > std::max(10.0, expectedCallbackMs * 2.5) && callbackCount_ > 1) {
            largeCallbackGapCount_++;
            if (largeCallbackGapCount_ <= 20 || (largeCallbackGapCount_ % 50) == 0) {
                AB_LOGI("[%s] LARGE CALLBACK GAP #%llu: %.1fms (numFrames=%d, jbufFrames=%d)",
                        deviceTag_, (unsigned long long)largeCallbackGapCount_, callbackGapMs, numFrames,
                        jitterBuffer_.queuedSampleFrames());
            }
        }

        const size_t outputBytes = static_cast<size_t>(numFrames) * PLAYBACK_CHANNELS * sizeof(int16_t);
        if (muted_.load(std::memory_order_relaxed)) {
            // Still drain the jitter buffer so it doesn't overflow while muted
            int drained = 0;
            while (drained < numFrames) {
                if (playbackFrame_.empty()) {
                    playbackFrame_.reset();
                    if (!jitterBuffer_.pop(playbackFrame_.frame)) break;
                }
                drained += playbackFrame_.copyTo(output + drained * PLAYBACK_CHANNELS, numFrames - drained);
            }
            remainingPlaybackFrames_.store(playbackFrame_.remaining(), std::memory_order_relaxed);
            std::memset(output, 0, outputBytes);
            lastSampleL_ = 0;
            lastSampleR_ = 0;
            return false;
        }

        int framesWritten = 0;
        int underrunsThisCallback = 0;
        int peak = outputPeak_.load(std::memory_order_relaxed);

        while (framesWritten < numFrames) {
            if (playbackFrame_.empty()) {
                playbackFrame_.reset();
                jitterBuffer_.pop(playbackFrame_.frame);
            }
            if (!playbackFrame_.empty()) {
                int copied = playbackFrame_.copyTo(
                    output + framesWritten * PLAYBACK_CHANNELS, numFrames - framesWritten);

                // Track peak output level and last stereo sample for click-free underrun decay
                for (int i = 0; i < copied * PLAYBACK_CHANNELS; i++) {
                    peak = std::max(peak, std::abs(static_cast<int>(output[framesWritten * PLAYBACK_CHANNELS + i])));
                }
                if (copied > 0) {
                    int lastIdx = (framesWritten + copied - 1) * PLAYBACK_CHANNELS;
                    lastSampleL_ = output[lastIdx];
                    lastSampleR_ = output[lastIdx + 1];
                }
                framesWritten += copied;
            } else {
                // Jitter buffer empty/re-priming: smoothly decay last stereo sample to zero.
                // Avoids calling opus_decode(decoder_, nullptr, ...) concurrently with decode().
                int missingFrames = numFrames - framesWritten;
                underrunsThisCallback++;
                totalPlaybackUnderruns_++;
                totalSilenceFrames_ += missingFrames;

                int16_t* dst = output + framesWritten * PLAYBACK_CHANNELS;
                for (int i = 0; i < missingFrames; i++) {
                    lastSampleL_ = static_cast<int16_t>((static_cast<int32_t>(lastSampleL_) * 248) / 256);
                    lastSampleR_ = static_cast<int16_t>((static_cast<int32_t>(lastSampleR_) * 248) / 256);
                    dst[i * 2] = lastSampleL_;
                    dst[i * 2 + 1] = lastSampleR_;
                }
                framesWritten += missingFrames;
            }
        }

        outputPeak_.store(peak, std::memory_order_relaxed);
        remainingPlaybackFrames_.store(playbackFrame_.remaining(), std::memory_order_relaxed);

        if (underrunsThisCallback > 0 &&
            (totalPlaybackUnderruns_ <= 30 || (totalPlaybackUnderruns_ % 50) == 0)) {
            AB_LOGI("[%s] *** UNDERRUN #%llu in callback #%llu: %d empty, jbufFrames=%d, gap=%.1fms",
                    deviceTag_, (unsigned long long)totalPlaybackUnderruns_,
                    (unsigned long long)callbackCount_, underrunsThisCallback,
                    jitterBuffer_.queuedSampleFrames(), callbackGapMs);
        }

        const float vol = volume_.load(std::memory_order_relaxed);
        if (vol <= 0.0001f) {
            std::memset(output, 0, outputBytes);
        } else if (vol < 0.999f) {
            for (int i = 0; i < numFrames * PLAYBACK_CHANNELS; i++) {
                output[i] = static_cast<int16_t>(output[i] * vol);
            }
        }

        // Observe the actual samples handed to the device after the app gain.
        // A nonzero decoded peak alone does not establish audible output.
        for (int i = 0; i < numFrames * PLAYBACK_CHANNELS; ++i) {
            renderedPeak_ = std::max(renderedPeak_, std::abs(static_cast<int32_t>(output[i])));
        }

        // Periodic callback stats (every ~3 seconds regardless of callback size)
        framesSinceLog_ += numFrames;
        if (callbackCount_ <= 3 || framesSinceLog_ >= SAMPLE_RATE * 3) {
            framesSinceLog_ = 0;
            double callbackDurationMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - callbackStart).count();
            AB_LOGI("[%s] Callback #%llu: numFrames=%d, gap=%.1fms, dur=%.2fms, jbufMs=%.1f, rem=%d, "
                    "peak=%d, renderedPeak=%d, appGain=%.4f, underruns=%llu, fadeFrames=%llu",
                    deviceTag_, (unsigned long long)callbackCount_, numFrames, callbackGapMs,
                    callbackDurationMs, jitterBuffer_.queuedSampleFrames() * 1000.0 / SAMPLE_RATE,
                    playbackFrame_.remaining(), peak, renderedPeak_, vol,
                    (unsigned long long)totalPlaybackUnderruns_, (unsigned long long)totalSilenceFrames_);
            outputPeak_.store(0, std::memory_order_relaxed);
            renderedPeak_ = 0;
            return true;
        }
        return false;
    }

private:
    const char* deviceTag_;
    OpusDecoder* decoder_ = nullptr;
    JitterBuffer jitterBuffer_;
    PlaybackFrame playbackFrame_; // render callback only
    std::atomic<int> remainingPlaybackFrames_{0};
    std::atomic<int> packetFrames_{120};
    std::atomic<bool> muted_{false};
    std::atomic<float> volume_{1.0f};
    int16_t lastSampleL_ = 0;
    int16_t lastSampleR_ = 0;

    // Feed path diagnostics (receive thread)
    std::chrono::steady_clock::time_point lastFeedTime_ = std::chrono::steady_clock::now();
    uint64_t feedCount_ = 0;
    uint64_t largeFeedGapCount_ = 0;
    uint64_t slowDecodes_ = 0;
    uint64_t decodeErrors_ = 0;

    // Render callback diagnostics
    std::chrono::steady_clock::time_point lastCallbackTime_ = std::chrono::steady_clock::now();
    uint64_t callbackCount_ = 0;
    int32_t framesSinceLog_ = 0;
    uint64_t largeCallbackGapCount_ = 0;
    uint64_t totalPlaybackUnderruns_ = 0;
    uint64_t totalSilenceFrames_ = 0;
    std::atomic<int> outputPeak_{0};
    int32_t renderedPeak_ = 0;
};

} // namespace abclient
