#pragma once
#include <CoreVideo/CoreVideo.h>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Low-latency hardware H.264 encoder powered by Apple VideoToolbox.
// Accepts CVPixelBufferRef directly (zero-copy from ScreenCaptureKit), disables B-frames,
// and emits Annex B access units with SPS/PPS prepended on every keyframe.
class H264Encoder {
public:
    struct Output {
        std::vector<uint8_t> bytes;
        bool key = false;
    };

    H264Encoder();
    ~H264Encoder();
    H264Encoder(const H264Encoder&) = delete;
    H264Encoder& operator=(const H264Encoder&) = delete;

    // Dimensions should be multiples of 16 so decoders need no cropping.
    bool open(unsigned width, unsigned height, unsigned fps, unsigned bitrate, std::string& error);
    // Encodes `pixelBuffer` and appends resulting Annex B frame(s) to `out`.
    bool encode(CVPixelBufferRef pixelBuffer, bool forceKey, int64_t ptsUs, std::vector<Output>& out);
    void close();

    bool isOpen() const { return session_ != nullptr; }
    bool idle() const;
    void setBitrate(unsigned bitrate);
    bool isHardware() const { return hardware_; }
    const std::string& name() const { return name_; }
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }

    // Internal callback entry point used by the VideoToolbox C callback.
    void onEncodedSample(int32_t status, void* sampleBufferPtr);

private:
    void* session_ = nullptr; // VTCompressionSessionRef (opaque for pure C++ headers)
    mutable std::mutex mutex_;
    std::vector<Output> pending_;
    std::string name_;
    unsigned width_ = 0, height_ = 0, fps_ = 60, bitrate_ = 0;
    bool hardware_ = false;
    bool callbackError_ = false;
};
