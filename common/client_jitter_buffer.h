#pragma once
// Sample-exact jitter buffer for PC audio on the phones. push() runs on the receive
// thread, pop() on the real-time playback callback; both hold the mutex only briefly.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>

#include "client_log.h"
#include "client_protocol.h"
#include "playback_frame.h"

namespace abclient {

class JitterBuffer {
public:
    static constexpr int INITIAL_TARGET_SAMPLE_FRAMES = 480; // 10.0 ms default startup target
    static constexpr int MAX_TARGET_SAMPLE_FRAMES = 7200;    // 150.0 ms ceiling

    void push(const AudioFrame& frame) {
        if (frame.frameCount <= 0) return;
        std::lock_guard<std::mutex> lock(mutex_);

        // Track sequence gaps (server increments sequence only for audio packets)
        if (lastPushSeq_ > 0 && frame.sequence > lastPushSeq_ + 1) {
            uint32_t missed = frame.sequence - lastPushSeq_ - 1;
            totalMissedPackets_ += missed;
            if (totalMissedPackets_ <= 20 || (totalMissedPackets_ % 50) == 0) {
                AB_LOGI("[JITTER] SEQ GAP: expected %u, got %u (missed %u packets, total missed=%llu)",
                        lastPushSeq_ + 1, frame.sequence, missed, (unsigned long long)totalMissedPackets_);
            }
        }
        lastPushSeq_ = frame.sequence;
        totalPushes_++;

        // Insert sorted by sequence number, drop duplicates
        const int target = std::max(targetSampleFrames_, 96); // >= 2.0ms floor for windowing
        const int maxAbsoluteSamples = std::max(1200, target * 5);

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
                    totalReordered_++;
                    while (queuedSamples_ > maxAbsoluteSamples && !frames_.empty()) {
                        queuedSamples_ -= frames_.front().frameCount;
                        frames_.pop_front();
                        totalOverflows_++;
                    }
                    if (queuedSamples_ < 0) queuedSamples_ = 0;
                    queuedSamplesAtomic_.store(queuedSamples_, std::memory_order_relaxed);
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

        // Dynamic hard cap (at least 25ms = 1200 frames, or 5x target) — bounds extreme Wi-Fi
        // stall bursts immediately rather than letting hundreds of milliseconds queue up.
        while (queuedSamples_ > maxAbsoluteSamples && !frames_.empty()) {
            queuedSamples_ -= frames_.front().frameCount;
            frames_.pop_front();
            totalOverflows_++;
        }
        if (queuedSamples_ < 0) queuedSamples_ = 0;

        // Sample-exact 1.0-second (48,000 stereo frames) windowed minimum-depth latency catch-up:
        // Observes the true trough queue depth across a full 1.0s window (after pops and before pushes).
        // Because Windows WASAPI loopback delivers 480-frame (10ms) batches at once, keeping a 2.5ms
        // (120-frame) trough floor when target <= 12.5ms lets the average queue depth track target 1:1
        // instead of stacking +10ms of WASAPI burst depth on top of target.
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
                            AB_LOGI("[JITTER] Window catch-up trimmed %zu pkts / %.1fms (winMin=%.1fms, floor=%.1fms, target=%.1fms, total trimmed=%llu)",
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

    // Discard stale packets accumulated while the audio device was opening.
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

    int targetSampleFrames() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return targetSampleFrames_;
    }

    void setTargetMs(int jitterMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (jitterMs < 0) jitterMs = 0;
        int samples = (jitterMs * SAMPLE_RATE) / 1000;
        if (samples > MAX_TARGET_SAMPLE_FRAMES) samples = MAX_TARGET_SAMPLE_FRAMES;
        targetSampleFrames_ = samples;
        resetWindowLocked();
        AB_LOGI("[JITTER] Server set explicit target to %d ms (%d sample frames)", jitterMs, samples);
    }

    void logStats() {
        std::lock_guard<std::mutex> lock(mutex_);
        AB_LOGI("[JITTER] Stats: pkts=%zu (%.1fms), target=%.1fms, pushes=%llu, pops=%llu, "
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
    int targetSampleFrames_ = INITIAL_TARGET_SAMPLE_FRAMES;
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

} // namespace abclient
