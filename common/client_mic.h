#pragma once
// Phone microphone to PC, minus the audio device: accumulates captured samples and
// encodes mono Opus packets (PACKET_MIC_AUDIO) of the PC's frame duration.
//
// Threading contract:
//   open(), close(), resetAccumulator(): only while the input callback cannot run.
//   push(): the real-time input callback only. The sink must not block (it queues
//           the packet for the connection's sender thread).
#include <opus.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "client_log.h"
#include "client_protocol.h"
#include "playback_frame.h"

namespace abclient {

class MicEncoder {
public:
    using PacketSink = void (*)(const uint8_t* packet, size_t length, void* context);

    MicEncoder(PacketSink sink, void* context) : sink_(sink), context_(context) {}
    ~MicEncoder() { close(); }
    MicEncoder(const MicEncoder&) = delete;
    MicEncoder& operator=(const MicEncoder&) = delete;

    // Starts a microphone session: new encoder, sequence numbers and timestamps from zero.
    bool open() {
        close();
        int error = OPUS_OK;
        // Restricted low-delay for minimum latency; mono, matching the PC's mic decoder.
        encoder_ = opus_encoder_create(SAMPLE_RATE, MIC_CHANNELS, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error);
        if (error != OPUS_OK || !encoder_) {
            AB_LOGE("Failed to create Opus encoder: %s", opus_strerror(error));
            encoder_ = nullptr;
            return false;
        }
        streamStart_ = std::chrono::steady_clock::now();
        sequence_ = 0;
        accumFrames_ = 0;
        return true;
    }

    void close() {
        if (encoder_) {
            opus_encoder_destroy(encoder_);
            encoder_ = nullptr;
        }
        accumFrames_ = 0;
    }

    bool isOpen() const { return encoder_ != nullptr; }

    // Drops samples that have not filled a packet yet.
    void resetAccumulator() { accumFrames_ = 0; }

    // From the PC's stream settings; see micEncodeFrames().
    void setFrameSizeMs(int frameSizeMs) { frameSizeMs_.store(frameSizeMs, std::memory_order_relaxed); }

    // input holds numFrames interleaved frames of `channels` channels, downmixed to mono.
    // While muted, silence is encoded so the PC keeps a continuous stream.
    void push(const int16_t* input, int numFrames, int channels, bool muted) {
        if (!encoder_ || numFrames <= 0) return;
        if (channels < 1) channels = 1;
        const int encodeFrames = micEncodeFrames(frameSizeMs_.load(std::memory_order_relaxed));

        int framesRead = 0;
        while (framesRead < numFrames) {
            int space = ACCUM_CAPACITY - accumFrames_;
            if (space <= 0) {
                accumFrames_ = 0;
                space = ACCUM_CAPACITY;
            }
            const int toCopy = std::min(numFrames - framesRead, space);

            if (muted) {
                std::memset(accum_ + accumFrames_, 0, static_cast<size_t>(toCopy) * sizeof(int16_t));
            } else if (channels > MIC_CHANNELS) {
                for (int i = 0; i < toCopy; i++) {
                    int32_t sum = 0;
                    for (int ch = 0; ch < channels; ch++) {
                        sum += input[(framesRead + i) * channels + ch];
                    }
                    accum_[accumFrames_ + i] = static_cast<int16_t>(sum / channels);
                }
            } else {
                std::memcpy(accum_ + accumFrames_, input + framesRead, static_cast<size_t>(toCopy) * sizeof(int16_t));
            }
            accumFrames_ += toCopy;
            framesRead += toCopy;

            while (accumFrames_ >= encodeFrames) {
                uint8_t packet[1500];
                const int opusLen = opus_encode(encoder_, accum_, encodeFrames, packet + HEADER_SIZE, 1200);
                if (opusLen > 0) {
                    const uint64_t timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - streamStart_).count();
                    writeHeader(packet, PACKET_MIC_AUDIO, sequence_++, timestamp, static_cast<uint16_t>(opusLen));
                    sink_(packet, static_cast<size_t>(HEADER_SIZE + opusLen), context_);
                }
                const int leftover = accumFrames_ - encodeFrames;
                if (leftover > 0) {
                    std::memmove(accum_, accum_ + encodeFrames, static_cast<size_t>(leftover) * sizeof(int16_t));
                }
                accumFrames_ = leftover;
            }
        }
    }

private:
    static constexpr int ACCUM_CAPACITY = AudioFrame::maxFrames * 2;

    PacketSink sink_;
    void* context_;
    OpusEncoder* encoder_ = nullptr;
    std::atomic<int> frameSizeMs_{2};
    std::chrono::steady_clock::time_point streamStart_ = std::chrono::steady_clock::now();
    uint32_t sequence_ = 0; // input callback only
    int16_t accum_[ACCUM_CAPACITY]{};
    int accumFrames_ = 0;
};

} // namespace abclient
