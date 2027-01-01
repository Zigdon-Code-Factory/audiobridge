#include "h264_encoder.h"
#include "window_stream.h"
#include "codec_api.h"
#include "video_protocol.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

uint32_t findNalTypes(const std::vector<uint8_t>& bytes) {
    uint32_t types = 0;
    for (size_t i = 0; i + 3 < bytes.size(); ++i) {
        if (!bytes[i] && !bytes[i + 1] && bytes[i + 2] == 1) {
            types |= 1u << (bytes[i + 3] & 31);
            i += 3;
        }
    }
    return types;
}

void testEncoder() {
    H264Encoder enc;
    std::string err;
    assert(!enc.open(15, 16, 30, 2000000, err));
    assert(!enc.open(321, 240, 30, 2000000, err));

    assert(enc.open(320, 240, 30, 2000000, err));
    assert(enc.isOpen());
    assert(!enc.isHardware());
    assert(enc.name() == "OpenH264");

    // Source larger than target to exercise bilinear scaling + BGRA -> I420 BT.709.
    const int srcW = 480, srcH = 360;
    std::vector<uint8_t> bgra(size_t(srcW) * size_t(srcH) * 4, 0);
    auto fillPattern = [&](int shift) {
        for (int y = 0; y < srcH; ++y) {
            for (int x = 0; x < srcW; ++x) {
                uint8_t* p = &bgra[(size_t(y) * srcW + size_t(x)) * 4];
                p[0] = uint8_t((x + shift) & 0xff);
                p[1] = uint8_t((y + shift * 2) & 0xff);
                p[2] = uint8_t(((x ^ y) + shift * 3) & 0xff);
                p[3] = 255;
            }
        }
    };

    std::vector<H264Encoder::Output> out;
    fillPattern(0);
    assert(enc.encodeBgra(bgra.data(), srcW, srcH, srcW * 4, true, 0, out));
    assert(out.size() == 1);
    assert(out[0].key);
    uint32_t types = findNalTypes(out[0].bytes);
    assert((types & (1u << 7)) != 0); // SPS
    assert((types & (1u << 8)) != 0); // PPS
    assert((types & (1u << 5)) != 0); // IDR

    // Delta frame (slight change from frame 1 -> P-frame).
    out.clear();
    fillPattern(2);
    assert(enc.encodeBgra(bgra.data(), srcW, srcH, srcW * 4, false, 33, out));
    assert(out.size() == 1);
    assert(!out[0].key);
    types = findNalTypes(out[0].bytes);
    assert((types & (1u << 1)) != 0); // non-IDR slice

    // Direct 1:1 RGBA path also encodes cleanly.
    out.clear();
    std::vector<uint8_t> rgba(320u * 240u * 4u, 128);
    assert(enc.encodeBgra(rgba.data(), 320, 240, 320 * 4, false, 50, out, true));
    assert(out.size() == 1);
    assert(!out[0].bytes.empty());

    // Dynamic bitrate update + forced keyframe.
    enc.setBitrate(4000000);
    out.clear();
    fillPattern(42);
    assert(enc.encodeBgra(bgra.data(), srcW, srcH, srcW * 4, true, 66, out));
    assert(out.size() == 1);
    assert(out[0].key);
    types = findNalTypes(out[0].bytes);
    assert((types & (1u << 7)) != 0);
    assert((types & (1u << 8)) != 0);
    assert((types & (1u << 5)) != 0);

    enc.close();
    assert(!enc.isOpen());
    std::puts("  H264Encoder passed");
}

void testListJson() {
    std::vector<WindowStreamHost::Source> srcs;
    srcs.push_back({VideoProtocol::SourceKind::Window, 42, L"Term\"App", L"Title \\ \u00e9 \U0001F600", true, 800, 600});
    for (int i = 0; i < 20; ++i) {
        srcs.push_back({VideoProtocol::SourceKind::Window, uint32_t(100 + i), L"Browser",
                        L"Long Window Title Number " + std::to_wstring(i) + L" - AudioBridge Streaming Test",
                        false, 1280, 720});
    }
    srcs.push_back({VideoProtocol::SourceKind::Monitor, 0, L"Display", L"Display 1 (main)", false, 1920, 1080});

    const auto pages = WindowStreamHost::listJson(srcs, 7);
    assert(pages.size() >= 2);
    for (size_t i = 0; i < pages.size(); ++i) {
        // Must be strictly ASCII.
        for (unsigned char c : pages[i]) assert(c >= 0x20 && c < 0x7f);
        assert(pages[i].find("\"type\":\"windows\"") != std::string::npos);
        assert(pages[i].find("\"list\":7") != std::string::npos);
        assert(pages[i].find("\"page\":" + std::to_string(i)) != std::string::npos);
        assert(pages[i].find("\"pages\":" + std::to_string(pages.size())) != std::string::npos);
    }
    assert(pages[0].find("Term\\\"App") != std::string::npos);
    assert(pages[0].find("\\u00e9") != std::string::npos);
    assert(pages[0].find("\\ud83d\\ude00") != std::string::npos);
    assert(pages[0].find("\"minimized\":true") != std::string::npos);
    std::puts("  listJson passed");
}

// The color in the middle of the first picture, as Y, U and V.
std::array<int, 3> decodedColor(const std::vector<uint8_t>& bytes) {
    ISVCDecoder* decoder = nullptr;
    assert(WelsCreateDecoder(&decoder) == 0 && decoder);
    SDecodingParam param{};
    param.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    assert(decoder->Initialize(&param) == 0);
    unsigned char* planes[3]{};
    SBufferInfo info{};
    assert(decoder->DecodeFrameNoDelay(bytes.data(), int(bytes.size()), planes, &info) == 0);
    assert(info.iBufferStatus == 1);
    const auto& size = info.UsrData.sSystemBuffer;
    const int x = size.iWidth / 2, y = size.iHeight / 2;
    const std::array<int, 3> color{planes[0][y * size.iStride[0] + x], planes[1][y / 2 * size.iStride[1] + x / 2],
                                   planes[2][y / 2 * size.iStride[1] + x / 2]};
    decoder->Uninitialize();
    WelsDestroyDecoder(decoder);
    return color;
}

void testLiveX11Streaming() {
    if (!WindowStreamHost::supported()) {
        std::puts("  No X11 display; skipping live X11 capture checks");
        return;
    }

    Display* dpy = XOpenDisplay(nullptr);
    assert(dpy != nullptr);
    const int screen = DefaultScreen(dpy);
    const Window root = RootWindow(dpy, screen);
    Window win = XCreateSimpleWindow(dpy, root, 40, 40, 320, 240, 0,
                                     BlackPixel(dpy, screen), 0xff8000); // orange
    const Atom netWmName = XInternAtom(dpy, "_NET_WM_NAME", False);
    const Atom utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    const char* title = "AudioBridge Test Window";
    XChangeProperty(dpy, win, netWmName, utf8, 8, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(title), int(std::strlen(title)));
    XStoreName(dpy, win, title);
    XClassHint hint{};
    char resName[] = "abtest";
    char resClass[] = "AudioBridgeTest";
    hint.res_name = resName;
    hint.res_class = resClass;
    XSetClassHint(dpy, win, &hint);
    XMapRaised(dpy, win);
    XSync(dpy, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Sources must list both our test window and at least one display.
    const auto srcs = WindowStreamHost::sources();
    bool foundWin = false, foundMon = false;
    for (const auto& s : srcs) {
        if (s.kind == VideoProtocol::SourceKind::Window && s.id == uint32_t(win)) {
            foundWin = true;
            assert(s.app == L"AudioBridgeTest");
            assert(s.title == L"AudioBridge Test Window");
            assert(s.width == 320 && s.height == 240);
            assert(!s.minimized);
        }
        if (s.kind == VideoProtocol::SourceKind::Monitor && s.id == 0) {
            foundMon = true;
            assert(s.width > 0 && s.height > 0);
        }
    }
    assert(foundWin);
    assert(foundMon);

    // Stream the window and verify packets reassemble into a valid H.264 keyframe.
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::string> controls;
    VideoProtocol::Assembler assembler;
    assembler.reset(1);
    std::vector<VideoProtocol::Frame> frames;
    bool gotStreaming = false;
    bool gotEnded = false;
    bool gotTooMany = false;

    WindowStreamHost host(
        [&](uint64_t session, uint8_t type, const uint8_t* data, size_t len) -> bool {
            std::lock_guard<std::mutex> lock(mu);
            if (type == VideoProtocol::controlType) {
                std::string json(reinterpret_cast<const char*>(data), len);
                controls.push_back(json);
                if (session == 1 && json.find("\"state\":\"streaming\"") != std::string::npos) gotStreaming = true;
                if (session == 1 && json.find("\"state\":\"ended\"") != std::string::npos) gotEnded = true;
                if (session == 3 && json.find("Two devices") != std::string::npos) gotTooMany = true;
            } else if (type == VideoProtocol::dataType && session == 1) {
                assembler.push(data, len, frames);
            }
            cv.notify_all();
            return true;
        },
        [](const std::string&) {});

    // Op::List
    host.request(1, "TestClient", {VideoProtocol::Op::List, VideoProtocol::Quality::Balanced,
                                   VideoProtocol::SourceKind::Window, 0, 0, 0, 0});
    {
        std::unique_lock<std::mutex> lock(mu);
        assert(cv.wait_for(lock, std::chrono::seconds(3), [&] { return !controls.empty(); }));
        assert(controls.front().find("\"type\":\"windows\"") != std::string::npos);
    }

    // Op::Start on our window with keep=1
    host.request(1, "TestClient", {VideoProtocol::Op::Start, VideoProtocol::Quality::DataSaver,
                                   VideoProtocol::SourceKind::Window, uint32_t(win), 1, 30, 1});
    {
        std::unique_lock<std::mutex> lock(mu);
        assert(cv.wait_for(lock, std::chrono::seconds(5), [&] { return gotStreaming && !frames.empty(); }));
        assert(frames[0].info.key);
        assert(frames[0].info.stream == 1);
        assert(frames[0].info.sourceWidth == 320 && frames[0].info.sourceHeight == 240);
        const uint32_t types = findNalTypes(frames[0].bytes);
        assert((types & (1u << 7)) != 0 && (types & (1u << 8)) != 0 && (types & (1u << 5)) != 0);
        // The picture itself, not just any picture: orange in limited-range BT.709.
        const auto color = decodedColor(frames[0].bytes);
        std::printf("  decoded color %d %d %d\n", color[0], color[1], color[2]);
        assert(std::abs(color[0] - 141) < 8 && std::abs(color[1] - 59) < 8 && std::abs(color[2] - 189) < 8);
    }

    WindowStreamHost::Target tgt;
    assert(host.target(1, 1, tgt));
    assert(tgt.window == uint32_t(win));
    assert(!host.target(1, 99, tgt));

    // A window the list does not offer cannot be watched, whatever its number.
    host.request(4, "Client4", {VideoProtocol::Op::Start, VideoProtocol::Quality::DataSaver,
                                VideoProtocol::SourceKind::Window, uint32_t(root), 1, 30, 0});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    assert(!host.target(4, 1, tgt));

    // Request a keyframe and raise.
    const size_t beforeKey = [&] { std::lock_guard<std::mutex> l(mu); return frames.size(); }();
    host.request(1, "TestClient", {VideoProtocol::Op::Keyframe, VideoProtocol::Quality::DataSaver,
                                   VideoProtocol::SourceKind::Window, 0, 1, 0, 0});
    host.request(1, "TestClient", {VideoProtocol::Op::Raise, VideoProtocol::Quality::DataSaver,
                                   VideoProtocol::SourceKind::Window, 0, 1, 0, 0});
    {
        std::unique_lock<std::mutex> lock(mu);
        assert(cv.wait_for(lock, std::chrono::seconds(4), [&] {
            for (size_t i = beforeKey; i < frames.size(); ++i)
                if (frames[i].info.key) return true;
            return false;
        }));
    }

    // Second concurrent viewer (monitor 0) succeeds; third viewer gets rejected.
    host.request(2, "Client2", {VideoProtocol::Op::Start, VideoProtocol::Quality::DataSaver,
                                VideoProtocol::SourceKind::Monitor, 0, 1, 15, 0});
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    host.request(3, "Client3", {VideoProtocol::Op::Start, VideoProtocol::Quality::DataSaver,
                                VideoProtocol::SourceKind::Monitor, 0, 1, 15, 0});
    {
        std::unique_lock<std::mutex> lock(mu);
        assert(cv.wait_for(lock, std::chrono::seconds(3), [&] { return gotTooMany; }));
    }

    // Destroying the watched window reports "ended".
    XDestroyWindow(dpy, win);
    XSync(dpy, False);
    {
        std::unique_lock<std::mutex> lock(mu);
        assert(cv.wait_for(lock, std::chrono::seconds(3), [&] { return gotEnded; }));
    }

    host.request(2, "Client2", {VideoProtocol::Op::Stop, VideoProtocol::Quality::DataSaver,
                                VideoProtocol::SourceKind::Monitor, 0, 1, 0, 0});
    host.stop();
    XCloseDisplay(dpy);
    std::puts("  Live X11 WindowStreamHost passed");
}

} // namespace

int main() {
    testEncoder();
    testListJson();
    testLiveX11Streaming();
    std::puts("linux_window_stream_test passed");
    return 0;
}
