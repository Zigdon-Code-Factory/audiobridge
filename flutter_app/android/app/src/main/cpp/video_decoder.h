#pragma once
// Decodes AudioBridge window video straight onto a Flutter texture's surface with
// MediaCodec. Fragments arrive on the connection's receive thread; one worker thread owns
// the codec, so decoding never delays audio packets.
#include <android/log.h>
#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <sys/resource.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "video_protocol.h"

class VideoDecoder {
public:
    using Clock = std::chrono::steady_clock;
    struct Callbacks {
        std::function<void(uint32_t stream)> requestKeyframe;
        // Fragments of this stream still arrive although nothing is being watched.
        std::function<void(uint32_t stream)> stopStream;
        // The picture's shape changed; the app answers with setSurface() of the encoded size.
        std::function<void(const std::string& json)> formatChanged;
    };
    explicit VideoDecoder(Callbacks callbacks) : callbacks_(std::move(callbacks)) {}
    ~VideoDecoder() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            quit_ = true;
        }
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    struct Stats {
        uint64_t rendered = 0, bytes = 0;
        uint32_t recoveries = 0;  // keyframes requested after loss or a stall
        double hostMs = 0;        // PC: capture to send
        double decodeMs = 0;      // phone: first fragment to picture handed to the display
        double idleMs = -1;       // since anything arrived; negative: nothing yet
    };
    Stats stats() {
        std::lock_guard<std::mutex> lock(mutex_);
        Stats result = stats_;
        if (lastFragment_ != Clock::time_point{}) result.idleMs = ms(Clock::now() - lastFragment_);
        return result;
    }

    // Repeating the current stream's request keeps what already arrived.
    void begin(uint32_t stream) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (active_ && stream == stream_) return;
        active_ = true;
        stats_ = {};
        lastFragment_ = {};
        stream_ = stream;
        assembler_.reset(stream);
        queue_.clear();
        format_ = {};
        lastKeyRequest_ = Clock::now(); // A new stream starts with a keyframe by itself.
    }
    // Returns the stream that was being watched, or 0.
    uint32_t end() {
        std::lock_guard<std::mutex> lock(mutex_);
        const uint32_t stream = active_ ? stream_ : 0;
        active_ = false;
        queue_.clear();
        lastStop_ = Clock::now();
        return stream;
    }

    // Takes ownership of `window` (null detaches). Returns once the previous surface is no
    // longer in use, so its owner may destroy it.
    void setSurface(ANativeWindow* window, int width, int height) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!worker_.joinable()) {
            if (!window) return;
            worker_ = std::thread([this] { run(); });
        }
        if (surfaceChanged_ && nextWindow_) ANativeWindow_release(nextWindow_);
        nextWindow_ = window;
        nextWidth_ = width;
        nextHeight_ = height;
        surfaceChanged_ = true;
        wake_.notify_all();
        adopted_.wait(lock, [this] { return !surfaceChanged_ || quit_; });
    }

    void feed(const uint8_t* data, size_t length) {
        std::string format;
        uint32_t keyStream = 0;
        uint32_t stop = 0;
        if (length < VideoProtocol::fragmentHeader) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto now = Clock::now();
            if (!active_) {
                if (now - lastStop_ > std::chrono::seconds(1)) {
                    lastStop_ = now;
                    stop = VideoProtocol::get32(data);
                }
            } else {
                lastFragment_ = now;
                stats_.bytes += length;
                completed_.clear();
                assembler_.push(data, length, completed_);
                for (auto& frame : completed_) {
                    const auto& i = frame.info;
                    if (i.width != format_.width || i.height != format_.height ||
                        i.sourceWidth != format_.sourceWidth || i.sourceHeight != format_.sourceHeight) {
                        format_ = i;
                        format = "{\"stream\":" + std::to_string(i.stream) + ",\"width\":" + std::to_string(i.width) +
                            ",\"height\":" + std::to_string(i.height) + ",\"sourceWidth\":" +
                            std::to_string(i.sourceWidth) + ",\"sourceHeight\":" + std::to_string(i.sourceHeight) + "}";
                    }
                    // Pictures of the previous size can no longer be shown.
                    if (!queue_.empty() && (queue_.back().info.width != i.width || queue_.back().info.height != i.height))
                        queue_.clear();
                    // While a surface is being made or the decoder starts, the queue covers that
                    // wait. Otherwise a stalled decoder resumes from a fresh picture instead of
                    // working through a backlog.
                    const bool waiting = !running_ || !window_ || width_ != i.width || height_ != i.height;
                    if (queue_.size() >= (waiting ? 24u : 5u)) {
                        queue_.clear();
                        assembler_.requireKey();
                        break;
                    } else {
                        queue_.push_back(std::move(frame));
                        wake_.notify_one();
                    }
                }
                if (assembler_.waitingForKey() && now - lastKeyRequest_ > std::chrono::milliseconds(300)) {
                    lastKeyRequest_ = now;
                    ++stats_.recoveries;
                    keyStream = stream_;
                }
            }
        }
        if (!format.empty()) callbacks_.formatChanged(format);
        if (keyStream) callbacks_.requestKeyframe(keyStream);
        if (stop) callbacks_.stopStream(stop);
    }

private:
    template <class Duration> static double ms(Duration value) {
        return std::chrono::duration<double, std::milli>(value).count();
    }
    bool decodable() const {
        // Frames of a new size wait here until the app supplies a surface of that size.
        return !queue_.empty() && window_ && queue_.front().info.width == width_ &&
               queue_.front().info.height == height_;
    }

    void run() {
        setpriority(PRIO_PROCESS, 0, -10); // display-pipeline priority, below audio
        std::unique_lock<std::mutex> lock(mutex_);
        while (!quit_) {
            const auto ready = [this] { return quit_ || surfaceChanged_ || decodable(); };
            // Poll only while a picture is due; decoders that hold one back must not spin us.
            if (pending_ > 0 && Clock::now() - lastSubmit_ < std::chrono::milliseconds(100))
                wake_.wait_for(lock, std::chrono::milliseconds(1), ready);
            else
                wake_.wait(lock, ready);
            if (quit_) break;
            if (surfaceChanged_) {
                // Stopping a codec is slow. Audio arrives on the thread that calls feed(), so it
                // must not wait for this.
                lock.unlock();
                closeCodec();
                lock.lock();
                if (window_) ANativeWindow_release(window_);
                window_ = nextWindow_;
                width_ = nextWidth_;
                height_ = nextHeight_;
                nextWindow_ = nullptr;
                surfaceChanged_ = false;
                running_ = false;
                adopted_.notify_all();
            }
            VideoProtocol::Frame frame;
            const bool have = decodable();
            if (have) {
                frame = std::move(queue_.front());
                queue_.pop_front();
            }
            lock.unlock();
            const bool ok = (!have || submit(frame)) && drain();
            if (!ok) closeCodec();
            lock.lock();
            if (shown_) {
                running_ = true;
                stats_.rendered += shown_;
                shown_ = 0;
                const double alpha = stats_.decodeMs == 0 ? 1.0 : 0.1;
                stats_.decodeMs += (lastDecodeMs_ - stats_.decodeMs) * alpha;
            }
            if (have && frame.info.age)
                stats_.hostMs += (frame.info.age / 10.0 - stats_.hostMs) * (stats_.hostMs == 0 ? 1.0 : 0.1);
            if (!ok) {
                running_ = false;
                queue_.clear();
                assembler_.requireKey();
                const auto now = Clock::now();
                if (active_ && now - lastKeyRequest_ > std::chrono::milliseconds(300)) {
                    lastKeyRequest_ = now;
                    ++stats_.recoveries;
                    const uint32_t stream = stream_;
                    lock.unlock();
                    callbacks_.requestKeyframe(stream);
                    lock.lock();
                }
            }
        }
        closeCodec();
        if (window_) ANativeWindow_release(window_);
        if (nextWindow_) ANativeWindow_release(nextWindow_);
        window_ = nextWindow_ = nullptr;
        adopted_.notify_all();
    }

    bool openCodec() {
        codec_ = AMediaCodec_createDecoderByType("video/avc");
        if (!codec_) return false;
        AMediaFormat* format = AMediaFormat_new();
        AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, "video/avc");
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, width_);
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, height_);
        AMediaFormat_setInt32(format, "max-input-size", 2 * 1024 * 1024);
        AMediaFormat_setInt32(format, "low-latency", 1); // Android 11+; ignored elsewhere
        AMediaFormat_setInt32(format, "priority", 0);
        // Keeps the decoder clocked up between small pictures.
        AMediaFormat_setInt32(format, "operating-rate", 2 * VideoProtocol::maxFps);
        AMediaFormat_setInt32(format, "color-standard", 1); // BT.709
        AMediaFormat_setInt32(format, "color-range", 2);    // limited
        AMediaFormat_setInt32(format, "color-transfer", 3); // SDR
        const bool ok = AMediaCodec_configure(codec_, format, window_, nullptr, 0) == AMEDIA_OK &&
                        AMediaCodec_start(codec_) == AMEDIA_OK;
        AMediaFormat_delete(format);
        __android_log_print(ok ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "AudioBridge",
                            "[VIDEO] Decoder %dx%d %s", width_, height_, ok ? "started" : "failed to start");
        if (!ok) closeCodec();
        return ok;
    }
    void closeCodec() {
        if (codec_) {
            AMediaCodec_stop(codec_);
            AMediaCodec_delete(codec_);
        }
        codec_ = nullptr;
        pending_ = 0;
    }

    bool submit(const VideoProtocol::Frame& frame) {
        if (!codec_ && (!frame.info.key || !openCodec())) return false;
        const auto deadline = Clock::now() + std::chrono::milliseconds(200);
        ssize_t index;
        while ((index = AMediaCodec_dequeueInputBuffer(codec_, 5000)) < 0) {
            if (index != AMEDIACODEC_INFO_TRY_AGAIN_LATER || Clock::now() > deadline || !drain()) return false;
        }
        size_t capacity = 0;
        uint8_t* buffer = AMediaCodec_getInputBuffer(codec_, size_t(index), &capacity);
        if (!buffer || capacity < frame.bytes.size()) return false;
        std::memcpy(buffer, frame.bytes.data(), frame.bytes.size());
        lastSubmit_ = Clock::now();
        // The timestamp comes back with the picture, giving its delay on this phone.
        const auto time = std::chrono::duration_cast<std::chrono::microseconds>(frame.arrived.time_since_epoch()).count();
        if (AMediaCodec_queueInputBuffer(codec_, size_t(index), 0, frame.bytes.size(), uint64_t(time), 0) != AMEDIA_OK)
            return false;
        ++pending_;
        return true;
    }

    // Shows the newest finished picture and skips any older ones that finished with it.
    bool drain() {
        if (!codec_) return true;
        ssize_t newest = -1;
        int64_t newestTime = 0;
        for (;;) {
            AMediaCodecBufferInfo info{};
            const ssize_t index = AMediaCodec_dequeueOutputBuffer(codec_, &info, 0);
            if (index >= 0) {
                if (newest >= 0) AMediaCodec_releaseOutputBuffer(codec_, size_t(newest), false);
                newest = index;
                newestTime = info.presentationTimeUs;
                pending_ = (std::max)(0, pending_ - 1);
            } else if (index != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED &&
                       index != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                if (newest >= 0) {
                    AMediaCodec_releaseOutputBuffer(codec_, size_t(newest), true);
                    ++shown_;
                    lastDecodeMs_ = ms(Clock::now().time_since_epoch() - std::chrono::microseconds(newestTime));
                }
                return index == AMEDIACODEC_INFO_TRY_AGAIN_LATER;
            }
        }
    }

    const Callbacks callbacks_;
    std::mutex mutex_;
    std::condition_variable wake_, adopted_;
    std::thread worker_;
    bool quit_ = false, active_ = false, surfaceChanged_ = false;
    bool running_ = false; // the current decoder has shown a picture
    uint32_t stream_ = 0;
    VideoProtocol::Assembler assembler_;
    std::deque<VideoProtocol::Frame> queue_;
    std::vector<VideoProtocol::Frame> completed_;
    VideoProtocol::FrameInfo format_;
    Stats stats_;
    Clock::time_point lastKeyRequest_{}, lastStop_{}, lastFragment_{};
    ANativeWindow* nextWindow_ = nullptr;
    int nextWidth_ = 0, nextHeight_ = 0;
    // Written by the worker only (window and size under mutex_).
    ANativeWindow* window_ = nullptr;
    int width_ = 0, height_ = 0;
    AMediaCodec* codec_ = nullptr;
    int pending_ = 0;
    unsigned shown_ = 0;
    double lastDecodeMs_ = 0;
    Clock::time_point lastSubmit_{};
};
