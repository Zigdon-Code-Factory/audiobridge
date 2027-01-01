#pragma once
#include <cstdint>
#include <string>
#include <vector>

class ISVCEncoder;

// Low-latency H.264 Baseline software encoder powered by Cisco OpenH264.
// Produces Annex B access units with SPS/PPS prepended on every keyframe and no B-frames.
// Not thread-safe; used by one viewer thread at a time.
class H264Encoder {
public:
    struct Output {
        std::vector<uint8_t> bytes;
        bool key = false;
    };

    H264Encoder() = default;
    ~H264Encoder() { close(); }

    H264Encoder(const H264Encoder&) = delete;
    H264Encoder& operator=(const H264Encoder&) = delete;

    // Dimensions are rounded/validated to even >= 16.
    bool open(unsigned width, unsigned height, unsigned fps, unsigned bitrate, std::string& error);

    // Scales BGRA (or RGBA when isRgba=true) to the configured dimensions, converts to
    // BT.709 limited-range I420, and encodes one H.264 access unit.
    bool encodeBgra(const uint8_t* pixels, int srcWidth, int srcHeight, int srcStride,
                    bool requestKey, int64_t timestampMs, std::vector<Output>& out,
                    bool isRgba = false);

    // Directly encodes an I420 buffer matching the configured width/height.
    bool encodeI420(const uint8_t* y, int yStride, const uint8_t* u, int uStride,
                    const uint8_t* v, int vStride, bool requestKey, int64_t timestampMs,
                    std::vector<Output>& out);

    void setBitrate(unsigned bitrate);
    void close();

    bool isOpen() const { return encoder_ != nullptr; }
    bool idle() const { return true; }
    bool isHardware() const { return false; }
    const std::string& name() const { return name_; }
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }

private:
    void convertAndScaleToI420(const uint8_t* pixels, int srcWidth, int srcHeight,
                               int srcStride, bool isRgba);
    void convertRows(const uint8_t* pixels, int srcWidth, int srcHeight, int srcStride, bool isRgba,
                     int from, int to);
    int encoderBitrate(unsigned bitrate) const;

    ISVCEncoder* encoder_ = nullptr;
    std::string name_ = "OpenH264";
    unsigned width_ = 0;
    unsigned height_ = 0;
    unsigned fps_ = 60;
    int threads_ = 1; // for converting and encoding, one part of the picture each
    unsigned bitrate_ = 0;
    std::vector<uint8_t> yPlane_;
    std::vector<uint8_t> uPlane_;
    std::vector<uint8_t> vPlane_;
    std::vector<uint8_t> parameterSets_;
    std::vector<int> xMap_;
    std::vector<int> xFrac_;
    int cachedSrcWidth_ = 0;
};
