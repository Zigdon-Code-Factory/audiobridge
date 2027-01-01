// Real macOS VideoToolbox H.264 encoder, WindowStreamHost JSON/source, and RemoteInput notice tests.
#include "h264_encoder.h"
#include "window_stream.h"
#include "remote_input.h"
#include "video_protocol.h"

#import <CoreVideo/CoreVideo.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define REQUIRE(cond)                                                                              \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

namespace {

struct NaluStats {
    int count = 0;
    bool hasSps = false;
    bool hasPps = false;
    bool hasIdr = false;
    bool hasNonIdr = false;
};

NaluStats parseAnnexB(const std::vector<uint8_t>& bytes) {
    NaluStats stats;
    REQUIRE(bytes.size() >= 5);
    REQUIRE(bytes[0] == 0x00 && bytes[1] == 0x00 && bytes[2] == 0x00 && bytes[3] == 0x01);

    for (size_t i = 0; i + 4 < bytes.size(); ++i) {
        if (bytes[i] == 0x00 && bytes[i + 1] == 0x00 && bytes[i + 2] == 0x00 && bytes[i + 3] == 0x01) {
            const uint8_t naluType = bytes[i + 4] & 0x1F;
            ++stats.count;
            if (naluType == 7) stats.hasSps = true;
            else if (naluType == 8) stats.hasPps = true;
            else if (naluType == 5) stats.hasIdr = true;
            else if (naluType == 1) stats.hasNonIdr = true;
            i += 3;
        }
    }
    return stats;
}

CVPixelBufferRef makeTestNv12(unsigned width, unsigned height, uint8_t frameIndex) {
    CVPixelBufferRef pb = nullptr;
    CVReturn rc = CVPixelBufferCreate(
        kCFAllocatorDefault, width, height,
        kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, nullptr, &pb);
    REQUIRE(rc == kCVReturnSuccess && pb != nullptr);

    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t* yPlane = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 0));
    const size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            yPlane[y * yStride + x] = uint8_t(16 + ((x + y + frameIndex * 11) % 220));
        }
    }
    uint8_t* uvPlane = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 1));
    const size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    for (unsigned y = 0; y < height / 2; ++y) {
        for (unsigned x = 0; x < width; x += 2) {
            uvPlane[y * uvStride + x] = uint8_t(64 + ((x + frameIndex * 7) % 128));
            uvPlane[y * uvStride + x + 1] = uint8_t(64 + ((y * 2 + frameIndex * 5) % 128));
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return pb;
}

} // namespace

int main() {
    // 1. VideoToolbox real H.264 encode test
    H264Encoder encoder;
    std::string error;
    const unsigned width = 640, height = 368, fps = 30, bitrate = 3000000;
    const bool opened = encoder.open(width, height, fps, bitrate, error);
    if (!opened) {
        std::fprintf(stderr, "encoder.open failed: %s\n", error.c_str());
        return 1;
    }
    REQUIRE(encoder.isOpen());
    std::printf("Encoder opened: %s (hardware=%d)\n", encoder.name().c_str(), encoder.isHardware() ? 1 : 0);

    VideoProtocol::Assembler assembler;
    assembler.reset(42);
    uint32_t frameNum = 0;

    for (int i = 0; i < 6; ++i) {
        CVPixelBufferRef pb = makeTestNv12(width, height, uint8_t(i));
        const bool forceKey = (i == 0 || i == 4);
        if (i == 2) encoder.setBitrate(2000000);

        std::vector<H264Encoder::Output> outputs;
        const bool encoded = encoder.encode(pb, forceKey, int64_t(i) * 33333, outputs);
        CVPixelBufferRelease(pb);
        REQUIRE(encoded);
        REQUIRE(outputs.size() == 1);

        const auto& out = outputs[0];
        const NaluStats stats = parseAnnexB(out.bytes);
        std::printf("  frame %d: %zu bytes, key=%d, nalus=%d (sps=%d pps=%d idr=%d nonIdr=%d)\n",
                    i, out.bytes.size(), out.key ? 1 : 0, stats.count,
                    stats.hasSps ? 1 : 0, stats.hasPps ? 1 : 0,
                    stats.hasIdr ? 1 : 0, stats.hasNonIdr ? 1 : 0);
        if (forceKey) {
            REQUIRE(out.key);
            REQUIRE(stats.hasSps && stats.hasPps && stats.hasIdr);
        } else {
            REQUIRE(stats.hasIdr || stats.hasNonIdr);
        }

        // Verify packetize -> Assembler round-trip byte-for-byte.
        VideoProtocol::FrameInfo info{42, ++frameNum, uint16_t(width), uint16_t(height),
                                      uint16_t(width), uint16_t(height), out.key, 15};
        std::vector<VideoProtocol::Frame> assembled;
        const bool packetized = VideoProtocol::packetize(info, out.bytes.data(), out.bytes.size(),
                                                         [&](const uint8_t* data, size_t len) {
            assembler.push(data, len, assembled);
            return true;
        });
        REQUIRE(packetized);
        REQUIRE(assembled.size() == 1);
        REQUIRE(assembled[0].bytes == out.bytes);
        REQUIRE(assembled[0].info.key == out.key);
    }

    encoder.close();
    REQUIRE(!encoder.isOpen());

    // 2. WindowStreamHost::supported, sources, and listJson formatting
    REQUIRE(WindowStreamHost::supported());
    const auto liveSources = WindowStreamHost::sources();
    std::printf("WindowStreamHost::sources() returned %zu source(s)\n", liveSources.size());
    std::vector<WindowStreamHost::Source> sampleSources = {
        {VideoProtocol::SourceKind::Window, 101, "Safari", "AudioBridge \"Test\" \xE2\x80\x94 Tab", false, 1200, 800},
        {VideoProtocol::SourceKind::Monitor, 0, "Display", "Display 1 (main)", false, 1512, 982},
    };
    const auto pages = WindowStreamHost::listJson(sampleSources, 7);
    REQUIRE(pages.size() == 1);
    REQUIRE(pages[0].find("\"type\":\"windows\"") != std::string::npos);
    REQUIRE(pages[0].find("\"list\":7") != std::string::npos);
    REQUIRE(pages[0].find("\"kind\":1") != std::string::npos);
    REQUIRE(pages[0].find("\\u2014") != std::string::npos);

    for (unsigned char c : pages[0]) {
        REQUIRE(c >= 0x20 && c < 0x7f);
    }

    // 3. RemoteInput::noticeJson formatting
    const std::string notice = RemoteInput::noticeJson(9, "Grant \"Accessibility\" permission.");
    REQUIRE(notice == "{\"type\":\"input\",\"stream\":9,\"message\":\"Grant \\\"Accessibility\\\" permission.\"}");

    std::puts("h264_encoder_test passed");
    return 0;
}
