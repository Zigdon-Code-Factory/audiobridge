#pragma once
// Decodes AudioBridge window video on Linux using Cisco OpenH264 (pure C++, zero
// external runtime codec dependencies). Fragments arrive on the connection's receive
// thread; a dedicated worker thread owns the decoder and converts decoded YUV420p
// (BT.709 limited range) into tightly-packed RGBA8888 for Flutter's FlPixelBufferTexture,
// so video decoding never delays audio packets.
#include <codec_api.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "video_protocol.h"

class LinuxVideoDecoder {
public:
    using Clock = std::chrono::steady_clock;

    struct Callbacks {
        std::function<void(uint32_t stream)> requestKeyframe;
        // Fragments of this stream still arrive although nothing is being watched.
        std::function<void(uint32_t stream)> stopStream;
        // The picture's dimensions or source aspect ratio changed.
        std::function<void(const std::string& json)> formatChanged;
        // A new RGBA frame is ready for FlPixelBufferTexture.
        std::function<void()> frameReady;
    };

    explicit LinuxVideoDecoder(Callbacks callbacks) : callbacks_(std::move(callbacks)) {}

    ~LinuxVideoDecoder() { shutdown(); }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            quit_ = true;
            active_ = false;
            queue_.clear();
        }
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();
        {
            std::lock_guard<std::mutex> lock(frameMutex_);
            latestWidth_ = 0;
            latestHeight_ = 0;
        }
    }

    struct Stats {
        uint64_t rendered = 0, bytes = 0;
        uint32_t recoveries = 0;  // keyframes requested after loss or a stall
        double hostMs = 0;        // PC: capture to send
        double decodeMs = 0;      // client: first fragment to RGBA frame ready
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
        if (quit_) return;
        if (active_ && stream == stream_) return;
        if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
        active_ = true;
        running_ = false;
        resetDecoder_ = true;
        stats_ = {};
        lastFragment_ = {};
        stream_ = stream;
        assembler_.reset(stream);
        queue_.clear();
        format_ = {};
        lastKeyRequest_ = Clock::now(); // A new stream starts with a keyframe by itself.
        {
            std::lock_guard<std::mutex> frameLock(frameMutex_);
            latestWidth_ = 0;
            latestHeight_ = 0;
        }
        wake_.notify_one();
    }

    // Returns the stream that was being watched, or 0.
    uint32_t end() {
        std::lock_guard<std::mutex> lock(mutex_);
        const uint32_t stream = active_ ? stream_ : 0;
        active_ = false;
        running_ = false;
        resetDecoder_ = true;
        queue_.clear();
        lastStop_ = Clock::now();
        {
            std::lock_guard<std::mutex> frameLock(frameMutex_);
            latestWidth_ = 0;
            latestHeight_ = 0;
        }
        wake_.notify_one();
        return stream;
    }

    void feed(const uint8_t* data, size_t length) {
        if (!data || length < VideoProtocol::fragmentHeader) return;
        std::string format;
        uint32_t keyStream = 0;
        uint32_t stop = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (quit_) return;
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
                        format = "{\"stream\":" + std::to_string(i.stream) +
                            ",\"width\":" + std::to_string(i.width) +
                            ",\"height\":" + std::to_string(i.height) +
                            ",\"sourceWidth\":" + std::to_string(i.sourceWidth) +
                            ",\"sourceHeight\":" + std::to_string(i.sourceHeight) + "}";
                    }
                    // Pictures of the previous size can no longer be shown.
                    if (!queue_.empty() &&
                        (queue_.back().info.width != i.width || queue_.back().info.height != i.height))
                        queue_.clear();
                    const size_t limit = running_ ? 5u : 24u;
                    if (queue_.size() >= limit) {
                        queue_.clear();
                        assembler_.requireKey();
                        break;
                    }
                    queue_.push_back(std::move(frame));
                    wake_.notify_one();
                }
                if (assembler_.waitingForKey() && now - lastKeyRequest_ > std::chrono::milliseconds(300)) {
                    lastKeyRequest_ = now;
                    ++stats_.recoveries;
                    keyStream = stream_;
                }
            }
        }
        if (!format.empty() && callbacks_.formatChanged) callbacks_.formatChanged(format);
        if (keyStream && callbacks_.requestKeyframe) callbacks_.requestKeyframe(keyStream);
        if (stop && callbacks_.stopStream) callbacks_.stopStream(stop);
    }

    // Swaps the latest decoded RGBA frame into a stable present buffer owned by this
    // decoder. The returned pointer remains valid until the next copyLatestFrame() call.
    bool copyLatestFrame(const uint8_t** buffer, uint32_t* width, uint32_t* height) {
        if (!buffer || !width || !height) return false;
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (latestWidth_ == 0 || latestHeight_ == 0) return false;
        if (presentSeq_ != latestSeq_) {
            const size_t expected = static_cast<size_t>(latestWidth_) * latestHeight_ * 4u;
            if (latestBuf_.size() != expected) return false;
            std::swap(presentBuf_, latestBuf_);
            presentWidth_ = latestWidth_;
            presentHeight_ = latestHeight_;
            presentSeq_ = latestSeq_;
        }
        if (presentWidth_ == 0 || presentHeight_ == 0 || presentBuf_.empty()) return false;
        *buffer = presentBuf_.data();
        *width = presentWidth_;
        *height = presentHeight_;
        return true;
    }

    // Converts BT.709 limited-range YUV420p (I420) to tightly-packed RGBA8888.
    static void yuv420pToRgba(const uint8_t* yPlane, const uint8_t* uPlane, const uint8_t* vPlane,
                              int width, int height, int yStride, int uvStride, uint8_t* dst) {
        // Large pictures are split, each part done by its own thread.
        const int parts = width * height < 640 * 360 ? 1
            : std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 4);
        const int part = height / parts + 1;
        std::vector<std::future<void>> others;
        for (int from = part; from < height; from += part)
            others.push_back(std::async(std::launch::async, [=] {
                convertRows(yPlane, uPlane, vPlane, width, yStride, uvStride, dst, from, std::min(from + part, height));
            }));
        convertRows(yPlane, uPlane, vPlane, width, yStride, uvStride, dst, 0, std::min(part, height));
        for (auto& other : others) other.get();
    }

private:
    static void convertRows(const uint8_t* yPlane, const uint8_t* uPlane, const uint8_t* vPlane,
                            int width, int yStride, int uvStride, uint8_t* dst, int from, int to) {
        auto clampByte = [](int v) -> uint8_t {
            return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
        };
        for (int y = from; y < to; ++y) {
            const uint8_t* yRow = yPlane + y * yStride;
            const uint8_t* uRow = uPlane + (y >> 1) * uvStride;
            const uint8_t* vRow = vPlane + (y >> 1) * uvStride;
            uint8_t* out = dst + static_cast<size_t>(y) * width * 4u;
            for (int x = 0; x < width; ++x) {
                const int c = static_cast<int>(yRow[x]) - 16;
                const int d = static_cast<int>(uRow[x >> 1]) - 128;
                const int e = static_cast<int>(vRow[x >> 1]) - 128;
                const int yTerm = 76309 * c + 32768;
                const int r = (yTerm + 117489 * e) >> 16;
                const int g = (yTerm - 13975 * d - 34925 * e) >> 16;
                const int b = (yTerm + 138438 * d) >> 16;
                out[0] = clampByte(r);
                out[1] = clampByte(g);
                out[2] = clampByte(b);
                out[3] = 255;
                out += 4;
            }
        }
    }

    template <class Duration>
    static double ms(Duration value) {
        return std::chrono::duration<double, std::milli>(value).count();
    }

    bool openCodec() {
        closeCodec();
        if (WelsCreateDecoder(&decoder_) != 0 || !decoder_) {
            decoder_ = nullptr;
            return false;
        }
        int logLevel = WELS_LOG_QUIET;
        decoder_->SetOption(DECODER_OPTION_TRACE_LEVEL, &logLevel);
        SDecodingParam param{};
        param.sVideoProperty.size = sizeof(param.sVideoProperty);
        param.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
        param.eEcActiveIdc = ERROR_CON_DISABLE;
        param.bParseOnly = false;
        if (decoder_->Initialize(&param) != 0) {
            closeCodec();
            return false;
        }
        return true;
    }

    void closeCodec() {
        if (decoder_) {
            decoder_->Uninitialize();
            WelsDestroyDecoder(decoder_);
            decoder_ = nullptr;
        }
    }

    bool decodeFrame(const VideoProtocol::Frame& frame, bool& produced) {
        produced = false;
        if (!decoder_ && (!frame.info.key || !openCodec())) return false;
        unsigned char* planes[3]{};
        SBufferInfo info{};
        const DECODING_STATE state = decoder_->DecodeFrameNoDelay(
            frame.bytes.data(), static_cast<int>(frame.bytes.size()), planes, &info);
        if (state != dsErrorFree && state != dsFramePending) return false;
        if (info.iBufferStatus != 1) return true;

        const int w = info.UsrData.sSystemBuffer.iWidth;
        const int h = info.UsrData.sSystemBuffer.iHeight;
        const int yStride = info.UsrData.sSystemBuffer.iStride[0];
        const int uvStride = info.UsrData.sSystemBuffer.iStride[1];
        const uint8_t* yPlane = planes[0] ? planes[0] : info.pDst[0];
        const uint8_t* uPlane = planes[1] ? planes[1] : info.pDst[1];
        const uint8_t* vPlane = planes[2] ? planes[2] : info.pDst[2];
        if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || yStride < w || uvStride < (w + 1) / 2 ||
            !yPlane || !uPlane || !vPlane)
            return false;

        decodeBuf_.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
        yuv420pToRgba(yPlane, uPlane, vPlane, w, h, yStride, uvStride, decodeBuf_.data());

        {
            std::lock_guard<std::mutex> lock(frameMutex_);
            std::swap(latestBuf_, decodeBuf_);
            latestWidth_ = static_cast<uint32_t>(w);
            latestHeight_ = static_cast<uint32_t>(h);
            ++latestSeq_;
        }
        produced = true;
        return true;
    }

    void run() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!quit_) {
            wake_.wait(lock, [this] { return quit_ || resetDecoder_ || !queue_.empty(); });
            if (quit_) break;
            if (resetDecoder_) {
                resetDecoder_ = false;
                lock.unlock();
                closeCodec();
                lock.lock();
                continue;
            }
            if (queue_.empty()) continue;

            const uint32_t frameStream = stream_;
            VideoProtocol::Frame frame = std::move(queue_.front());
            queue_.pop_front();
            lock.unlock();

            bool produced = false;
            const bool ok = decodeFrame(frame, produced);
            if (!ok) closeCodec();
            const double decodeMs = produced ? ms(Clock::now() - frame.arrived) : 0.0;

            bool notifyFrame = false;
            uint32_t keyStream = 0;
            lock.lock();
            const bool sameStream = active_ && stream_ == frameStream;
            if (sameStream) {
                if (produced) {
                    running_ = true;
                    ++stats_.rendered;
                    const double alpha = stats_.decodeMs == 0 ? 1.0 : 0.1;
                    stats_.decodeMs += (decodeMs - stats_.decodeMs) * alpha;
                    notifyFrame = true;
                }
                if (frame.info.age) {
                    const double alpha = stats_.hostMs == 0 ? 1.0 : 0.1;
                    stats_.hostMs += (frame.info.age / 10.0 - stats_.hostMs) * alpha;
                }
                if (!ok) {
                    running_ = false;
                    queue_.clear();
                    assembler_.requireKey();
                    const auto now = Clock::now();
                    if (now - lastKeyRequest_ > std::chrono::milliseconds(300)) {
                        lastKeyRequest_ = now;
                        ++stats_.recoveries;
                        keyStream = stream_;
                    }
                }
            } else if (produced) {
                // Stream changed or stopped while this frame was decoding; discard it.
                std::lock_guard<std::mutex> frameLock(frameMutex_);
                latestWidth_ = 0;
                latestHeight_ = 0;
            }
            lock.unlock();

            if (notifyFrame && callbacks_.frameReady) callbacks_.frameReady();
            if (keyStream && callbacks_.requestKeyframe) callbacks_.requestKeyframe(keyStream);

            lock.lock();
        }
        lock.unlock();
        closeCodec();
    }

    const Callbacks callbacks_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    bool quit_ = false;
    bool active_ = false;
    bool running_ = false;
    bool resetDecoder_ = false;
    uint32_t stream_ = 0;
    VideoProtocol::Assembler assembler_;
    std::deque<VideoProtocol::Frame> queue_;
    std::vector<VideoProtocol::Frame> completed_;
    VideoProtocol::FrameInfo format_;
    Stats stats_;
    Clock::time_point lastKeyRequest_{}, lastStop_{}, lastFragment_{};

    // Decoder thread only.
    ISVCDecoder* decoder_ = nullptr;
    std::vector<uint8_t> decodeBuf_;

    // Shared between decoder thread and FlPixelBufferTexture::copy_pixels render thread.
    std::mutex frameMutex_;
    std::vector<uint8_t> latestBuf_;
    std::vector<uint8_t> presentBuf_;
    uint32_t latestWidth_ = 0, latestHeight_ = 0;
    uint32_t presentWidth_ = 0, presentHeight_ = 0;
    uint64_t latestSeq_ = 0, presentSeq_ = 0;
};
