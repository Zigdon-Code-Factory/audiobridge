#include "audiobridge_linux.h"
#include "input_protocol.h"
#include "secure_server.h"
#include "video_protocol.h"
#include "../../runner/gamepad_linux.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std::chrono_literals;

namespace {

// Real H.264 Annex B IDR frames encoded from solid BT.709 limited-range colors:
// - kRedIdr64x64:  64x64 red  (Y=63,  U=102, V=240)
// - kBlueIdr96x64: 96x64 blue (Y=32,  U=240, V=118)
static const uint8_t kRedIdr64x64[] = {
    0x00,0x00,0x00,0x01,0x67,0x42,0xc0,0x0d,0x8c,0x68,0x42,0x48,0x07,0x84,0x42,0x35,
    0x00,0x00,0x00,0x01,0x68,0xce,0x3c,0x80,0x00,0x00,0x00,0x01,0x65,0xb8,0x00,0x04,
    0x7f,0xff,0xfe,0x08,0xa2,0x80,0x00,0x80,0x3f,0x8e,0x00,0x07,0xe3,0x80,0x00,0x83,
    0x44,0x9c,0x9c,0x9d,0x75,0xd7,0x5d,0x75,0xd7,0x5d,0x49,0x5d,0x75,0xe0,
};
static const uint8_t kBlueIdr96x64[] = {
    0x00,0x00,0x00,0x01,0x67,0x42,0xc0,0x0d,0x8c,0x68,0x62,0x48,0x07,0x84,0x42,0x35,
    0x00,0x00,0x00,0x01,0x68,0xce,0x3c,0x80,0x00,0x00,0x00,0x01,0x65,0xb8,0x00,0x04,
    0x7f,0xff,0xfe,0x08,0xa2,0x80,0x00,0x80,0xcf,0x8e,0x00,0x02,0x0d,0x11,0xc0,0x19,
    0x31,0x59,0x39,0x39,0x39,0x3a,0xc5,0x6b,0xae,0xba,0xeb,0xae,0xba,0xeb,0xae,0xba,
    0x92,0xba,0xeb,0xae,0xbc,
};

std::mutex eventMutex;
std::map<std::string, std::string> events;
std::atomic<int> frameReadyCount{0};

void onEvent(const char* method, const char* data) {
    std::lock_guard<std::mutex> lock(eventMutex);
    events[method] = data;
}
std::string lastEvent(const std::string& name) {
    std::lock_guard<std::mutex> lock(eventMutex);
    auto it = events.find(name);
    return it == events.end() ? "" : it->second;
}
void clearEvents() {
    std::lock_guard<std::mutex> lock(eventMutex);
    events.clear();
}
void onFrameReady() { ++frameReadyCount; }

template <typename Predicate>
void eventually(Predicate predicate, std::chrono::milliseconds timeout = 3000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(10ms);
    assert(predicate());
}

class VideoTestServer {
public:
    VideoTestServer()
        : socket_(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0)),
          protocol(socket_, [this](const std::string& id) {
              auto it = keys_.find(id);
              return it == keys_.end() ? "" : it->second;
          }) {
        assert(socket_ >= 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        socklen_t length = sizeof(address);
        assert(getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        port = ntohs(address.sin_port);
        timeval timeout{0, 10000};
        setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        protocol.enableControls([](const std::string&, const std::string&) { return true; });
        protocol.enableVideo();
        worker_ = std::thread([this] { run(); });
    }

    ~VideoTestServer() {
        running_ = false;
        worker_.join();
        protocol.close();
        close(socket_);
    }

    int port = 0;
private:
    int socket_;
    std::map<std::string, std::string> keys_;
public:
    SecureServer protocol;
    std::atomic<uint64_t> activeSession{0};

    std::mutex dataMutex;
    std::vector<VideoProtocol::Request> videoRequests;
    InputProtocol::Receiver inputReceiver;
    int totalDx = 0, totalDy = 0, totalWheelY = 0;
    std::vector<uint8_t> buttonChanges;
    InputProtocol::State lastInput{};
    int inputPackets = 0;

private:
    std::atomic<bool> running_{true};
    std::thread worker_;

    void run() {
        while (running_) {
            uint8_t data[4096]{};
            sockaddr_in address{};
            socklen_t size = sizeof(address);
            int n = recvfrom(socket_, data, sizeof(data), 0,
                             reinterpret_cast<sockaddr*>(&address), &size);
            auto received = protocol.poll(n > 0 ? &address : nullptr, data, n > 0 ? n : 0);
            for (const auto& e : received) {
                switch (e.kind) {
                    case SecureServer::Kind::Pair:
                        if (!e.id.empty()) protocol.approve(e.id, true);
                        break;
                    case SecureServer::Kind::Connected:
                        protocol.publish(e, [&] { keys_[e.id] = e.key; });
                        break;
                    case SecureServer::Kind::Video: {
                        activeSession = e.session;
                        VideoProtocol::Request req{};
                        if (VideoProtocol::decode(e.data.data(), e.data.size(), req)) {
                            std::lock_guard<std::mutex> lock(dataMutex);
                            videoRequests.push_back(req);
                        }
                        break;
                    }
                    case SecureServer::Kind::Input: {
                        InputProtocol::State s{};
                        if (InputProtocol::decode(e.data.data(), e.data.size(), s)) {
                            std::lock_guard<std::mutex> lock(dataMutex);
                            InputProtocol::Receiver::Update upd{};
                            if (inputReceiver.accept(s, upd)) {
                                totalDx += upd.dx;
                                totalDy += upd.dy;
                                totalWheelY += upd.wheelY;
                                for (size_t i = 0; i < upd.count; ++i)
                                    buttonChanges.push_back(upd.changes[i]);
                                lastInput = s;
                                ++inputPackets;
                            }
                        }
                        break;
                    }
                    default:
                        break;
                }
            }
        }
    }
};

void testGamepadMapper() {
    LinuxGamepad::Mapper m;
    m.axes[ABS_X] = {-32768, 32767, 128, true};
    m.axes[ABS_Y] = {-32768, 32767, 128, true};
    m.axes[ABS_RX] = {0, 255, 4, true};
    m.axes[ABS_RY] = {0, 255, 4, true};
    m.axes[ABS_Z] = {0, 1023, 0, true};
    m.axes[ABS_RZ] = {-32768, 32767, 0, true};

    auto ev = [](uint16_t type, uint16_t code, int32_t value) {
        input_event e{};
        e.type = type;
        e.code = code;
        e.value = value;
        return e;
    };

    // Face and shoulder buttons -> exact XINPUT_GAMEPAD bits.
    assert(m.apply(ev(EV_KEY, BTN_SOUTH, 1)));
    assert(m.apply(ev(EV_KEY, BTN_EAST, 1)));
    assert(m.apply(ev(EV_KEY, BTN_X, 1)));
    assert(m.apply(ev(EV_KEY, BTN_Y, 1)));
    assert(m.apply(ev(EV_KEY, BTN_TL, 1)));
    assert(m.apply(ev(EV_KEY, BTN_TR, 1)));
    assert(m.apply(ev(EV_KEY, BTN_START, 1)));
    assert(m.apply(ev(EV_KEY, BTN_SELECT, 1)));
    assert(m.apply(ev(EV_KEY, BTN_MODE, 1)));
    assert(m.apply(ev(EV_KEY, BTN_THUMBL, 1)));
    assert(m.apply(ev(EV_KEY, BTN_THUMBR, 1)));
    assert(m.buttons() == (0x1000 | 0x2000 | 0x4000 | 0x8000 | 0x0100 | 0x0200 |
                           0x0010 | 0x0020 | 0x0400 | 0x0040 | 0x0080));
    assert(m.apply(ev(EV_KEY, BTN_SOUTH, 0)));
    assert((m.buttons() & 0x1000) == 0);

    // D-pad via HAT0X/HAT0Y.
    assert(m.apply(ev(EV_ABS, ABS_HAT0Y, -1)));
    assert(m.apply(ev(EV_ABS, ABS_HAT0X, 1)));
    assert((m.buttons() & 0x000F) == (0x0001 | 0x0008));
    assert(m.apply(ev(EV_ABS, ABS_HAT0Y, 0)));
    assert(m.apply(ev(EV_ABS, ABS_HAT0X, 0)));
    assert((m.buttons() & 0x000F) == 0);

    // Sticks: deadzone respected, Y inverted for XInput (+Y up).
    assert(m.apply(ev(EV_ABS, ABS_X, 50))); // inside flat=128
    assert(m.sticks[0] == 0);
    assert(m.apply(ev(EV_ABS, ABS_X, 32767)));
    assert(m.sticks[0] == 32767);
    assert(m.apply(ev(EV_ABS, ABS_Y, -32768))); // evdev up (-Y) -> XInput +32767
    assert(m.sticks[1] == 32767);
    assert(m.apply(ev(EV_ABS, ABS_Y, 32767)));  // evdev down (+Y) -> XInput -32767
    assert(m.sticks[1] == -32767);
    // Non-centered [0, 255] stick (e.g. DualShock/DualSense).
    assert(m.apply(ev(EV_ABS, ABS_RX, 128)));
    assert(m.sticks[2] == 0);
    assert(m.apply(ev(EV_ABS, ABS_RY, 0)));     // top -> +32767
    assert(m.sticks[3] == 32767);

    // Analog triggers. Their buttons, which come already at a light pull, add nothing.
    assert(m.apply(ev(EV_ABS, ABS_Z, 512)));
    assert(m.leftTrigger() >= 127 && m.leftTrigger() <= 128);
    assert(m.apply(ev(EV_ABS, ABS_RZ, 32767)));
    assert(m.rightTrigger() == 255);
    assert(m.apply(ev(EV_KEY, BTN_TL2, 1)));
    assert(m.leftTrigger() >= 127 && m.leftTrigger() <= 128);
    assert(m.apply(ev(EV_KEY, BTN_TL2, 0)));

    // An Xbox controller over Bluetooth: the right stick is on Z and RZ.
    LinuxGamepad::Mapper bluetooth;
    for (int axis : {ABS_X, ABS_Y, ABS_Z, ABS_RZ}) bluetooth.axes[axis] = {0, 65535, 0, true};
    for (int axis : {ABS_GAS, ABS_BRAKE}) bluetooth.axes[axis] = {0, 1023, 0, true};
    bluetooth.apply(ev(EV_ABS, ABS_Z, 65535));
    bluetooth.apply(ev(EV_ABS, ABS_RZ, 0));
    bluetooth.apply(ev(EV_ABS, ABS_GAS, 1023));
    assert(bluetooth.sticks[2] == 32767 && bluetooth.sticks[3] == 32767);
    assert(bluetooth.leftTrigger() == 0 && bluetooth.rightTrigger() == 255);

    // PlayStation: north is the triangle, where Xbox controllers have Y.
    LinuxGamepad::Mapper sony;
    sony.vendor = 0x054c;
    sony.apply(ev(EV_KEY, BTN_NORTH, 1));
    assert(sony.buttons() == 0x8000);
    sony.apply(ev(EV_KEY, BTN_NORTH, 0));
    sony.apply(ev(EV_KEY, BTN_WEST, 1));
    assert(sony.buttons() == 0x4000);

    // Without analog triggers, the buttons are all there is.
    LinuxGamepad::Mapper digital;
    digital.apply(ev(EV_KEY, BTN_TL2, 1));
    assert(digital.leftTrigger() == 255 && digital.rightTrigger() == 0);

    // Lifecycle smoke test (safe even with no physical gamepad in container/WSL).
    LinuxGamepad gp(
        [](bool, uint16_t, uint8_t, uint8_t, int16_t, int16_t, int16_t, int16_t) {},
        [](const char*) {});
    gp.watch(true);
    gp.setForwarding(true);
    std::this_thread::sleep_for(30ms);
    gp.setForwarding(false);
    gp.watch(false);
}

void testVideoAndInputTransport() {
    ab_set_event_handler(onEvent);
    ab_set_video_frame_ready_handler(onFrameReady);
    clearEvents();
    frameReadyCount = 0;

    VideoTestServer server;
    ab_prepare_connect();
    char* raw = ab_connect("127.0.0.1", server.port, "Linux video test", "linux-video-client", "");
    assert(raw && std::string(raw).rfind("accepted|v2:", 0) == 0);
    ab_free_string(raw);
    assert(ab_is_connected() && ab_is_dtls_active());

    // Invalid request rejected locally.
    assert(!ab_send_video_request(-1, 0, 0, 0, 0, 0, 0));
    assert(!ab_send_video_request(1, 0, 5, 0, 0, 1, 1)); // fps < minFps (10)

    // 1. Window list request -> server receives Op::List -> server sends onVideoState JSON.
    assert(ab_send_video_request(int32_t(VideoProtocol::Op::List), 1, 60, 0, 0, 0, 0));
    eventually([&] {
        std::lock_guard<std::mutex> lock(server.dataMutex);
        return !server.videoRequests.empty() &&
               server.videoRequests.back().op == VideoProtocol::Op::List;
    });
    const uint64_t session = server.activeSession.load();
    assert(session != 0);

    const std::string listJson = "{\"type\":\"windows\",\"list\":1,\"page\":0,\"pages\":1,\"windows\":[]}";
    assert(server.protocol.sendVideo(session, VideoProtocol::controlType,
                                     reinterpret_cast<const uint8_t*>(listJson.data()), listJson.size()));
    eventually([&] { return lastEvent("onVideoState") == listJson; });

    // 2. Start stream 100 and decode a multi-fragment H.264 IDR with 1 dropped fragment
    //    (repaired by XOR parity).
    const uint8_t* frameBuf = nullptr;
    uint32_t fw = 0, fh = 0;
    assert(!ab_video_copy_frame(&frameBuf, &fw, &fh));

    assert(ab_send_video_request(int32_t(VideoProtocol::Op::Start),
                                 int32_t(VideoProtocol::Quality::Balanced),
                                 60, 0, int32_t(VideoProtocol::SourceKind::Window), 42, 100));
    eventually([&] {
        std::lock_guard<std::mutex> lock(server.dataMutex);
        return server.videoRequests.size() >= 2 &&
               server.videoRequests.back().op == VideoProtocol::Op::Start &&
               server.videoRequests.back().source == 42 &&
               server.videoRequests.back().stream == 100;
    });

    // Build a valid >3000-byte Annex B access unit using a standard H.264 filler NAL (type 12)
    // so VideoProtocol::packetize splits it across 3 data fragments + 1 XOR parity fragment.
    std::vector<uint8_t> redAu(kRedIdr64x64, kRedIdr64x64 + sizeof(kRedIdr64x64));
    redAu.insert(redAu.end(), {0x00, 0x00, 0x00, 0x01, 0x0c});
    redAu.insert(redAu.end(), 3000, 0xff);
    redAu.push_back(0x80);

    VideoProtocol::FrameInfo redInfo{100, 1, 64, 64, 640, 480, true, 45};
    int fragIdx = 0;
    bool packetized = VideoProtocol::packetize(redInfo, redAu.data(), redAu.size(),
        [&](const uint8_t* pkt, size_t len) {
            const int cur = fragIdx++;
            if (cur == 1) return true; // Drop data fragment #1 -> parity must repair it.
            return server.protocol.sendVideo(session, VideoProtocol::dataType, pkt, len);
        });
    assert(packetized && fragIdx == 4);

    eventually([&] { return frameReadyCount.load() >= 1; });
    const std::string fmt1 = lastEvent("onVideoFormat");
    assert(fmt1.find("\"stream\":100") != std::string::npos);
    assert(fmt1.find("\"width\":64") != std::string::npos);
    assert(fmt1.find("\"height\":64") != std::string::npos);
    assert(fmt1.find("\"sourceWidth\":640") != std::string::npos);
    assert(fmt1.find("\"sourceHeight\":480") != std::string::npos);

    assert(ab_video_copy_frame(&frameBuf, &fw, &fh));
    assert(frameBuf && fw == 64 && fh == 64);
    const size_t center1 = (32u * 64u + 32u) * 4u;
    assert(frameBuf[center1 + 0] >= 235); // Red
    assert(frameBuf[center1 + 1] <= 20);
    assert(frameBuf[center1 + 2] <= 20);
    assert(frameBuf[center1 + 3] == 255); // Opaque alpha

    // Second copy without a new frame still returns the same valid buffer.
    const uint8_t* frameBuf2 = nullptr;
    uint32_t fw2 = 0, fh2 = 0;
    assert(ab_video_copy_frame(&frameBuf2, &fw2, &fh2));
    assert(frameBuf2 == frameBuf && fw2 == 64 && fh2 == 64);

    const auto stats1 = ab_get_video_stats();
    assert(stats1.rendered >= 1);
    assert(stats1.bytes > 0);
    assert(stats1.host_ms > 4.0 && stats1.host_ms < 5.0);
    assert(stats1.decode_ms >= 0.0);
    assert(stats1.idle_ms >= 0.0);

    // 3. Resolution change (64x64 -> 96x64 blue) updates onVideoFormat and decoded RGBA pixels.
    const int beforeBlue = frameReadyCount.load();
    VideoProtocol::FrameInfo blueInfo{100, 2, 96, 64, 960, 640, true, 30};
    assert(VideoProtocol::packetize(blueInfo, kBlueIdr96x64, sizeof(kBlueIdr96x64),
        [&](const uint8_t* pkt, size_t len) {
            return server.protocol.sendVideo(session, VideoProtocol::dataType, pkt, len);
        }));
    eventually([&] { return frameReadyCount.load() > beforeBlue; });
    const std::string fmt2 = lastEvent("onVideoFormat");
    assert(fmt2.find("\"width\":96") != std::string::npos);
    assert(fmt2.find("\"height\":64") != std::string::npos);
    assert(fmt2.find("\"sourceWidth\":960") != std::string::npos);

    assert(ab_video_copy_frame(&frameBuf, &fw, &fh));
    assert(frameBuf && fw == 96 && fh == 64);
    const size_t center2 = (32u * 96u + 48u) * 4u;
    assert(frameBuf[center2 + 0] <= 20);
    assert(frameBuf[center2 + 1] <= 20);
    assert(frameBuf[center2 + 2] >= 235); // Blue
    assert(frameBuf[center2 + 3] == 255);

    // 4. Corrupt bitstream triggers automatic keyframe request (after 300ms throttle).
    std::this_thread::sleep_for(320ms);
    size_t reqsBeforeError = 0;
    {
        std::lock_guard<std::mutex> lock(server.dataMutex);
        reqsBeforeError = server.videoRequests.size();
    }
    const uint8_t corruptAu[] = {0x00, 0x00, 0x00, 0x01, 0x41, 0xff, 0xde, 0xad, 0xbe, 0xef};
    VideoProtocol::FrameInfo corruptInfo{100, 3, 96, 64, 960, 640, false, 10};
    assert(VideoProtocol::packetize(corruptInfo, corruptAu, sizeof(corruptAu),
        [&](const uint8_t* pkt, size_t len) {
            return server.protocol.sendVideo(session, VideoProtocol::dataType, pkt, len);
        }));
    eventually([&] {
        std::lock_guard<std::mutex> lock(server.dataMutex);
        return server.videoRequests.size() > reqsBeforeError &&
               server.videoRequests.back().op == VideoProtocol::Op::Keyframe &&
               server.videoRequests.back().stream == 100;
    });
    assert(ab_get_video_stats().recoveries >= 1);

    // 5. Remote mouse and gamepad input over encrypted DTLS.
    ab_video_mouse(0, 15, -8);
    ab_video_mouse(1, 0, 120);
    ab_video_mouse(2, 0, 1); // Left down
    ab_video_mouse(2, 0, 0); // Left up
    ab_video_gamepad(true, 0x1001, 128, 255, 16000, -16000, -32767, 32767);

    eventually([&] {
        std::lock_guard<std::mutex> lock(server.dataMutex);
        return server.totalDx == 15 && server.totalDy == -8 &&
               server.totalWheelY == 120 && server.buttonChanges.size() == 2 &&
               server.lastInput.hasPad && server.lastInput.pad.buttons == 0x1001 &&
               server.lastInput.pad.leftTrigger == 128 && server.lastInput.pad.rightTrigger == 255 &&
               server.lastInput.pad.leftX == 16000 && server.lastInput.pad.leftY == -16000 &&
               server.lastInput.pad.rightX == -32767 && server.lastInput.pad.rightY == 32767;
    });

    // Periodic tick repeats input against packet loss.
    uint32_t seqBeforeTick = 0;
    {
        std::lock_guard<std::mutex> lock(server.dataMutex);
        seqBeforeTick = server.lastInput.sequence;
    }
    std::this_thread::sleep_for(40ms);
    ab_input_tick();
    eventually([&] {
        std::lock_guard<std::mutex> lock(server.dataMutex);
        return server.lastInput.sequence > seqBeforeTick;
    });

    // 6. Stop video -> sends Op::Stop and clears active frame.
    size_t reqsBeforeStop = 0;
    {
        std::lock_guard<std::mutex> lock(server.dataMutex);
        reqsBeforeStop = server.videoRequests.size();
    }
    ab_stop_video();
    assert(!ab_video_copy_frame(&frameBuf, &fw, &fh));
    eventually([&] {
        std::lock_guard<std::mutex> lock(server.dataMutex);
        return server.videoRequests.size() > reqsBeforeStop &&
               server.videoRequests.back().op == VideoProtocol::Op::Stop &&
               server.videoRequests.back().stream == 100;
    });

    ab_disconnect();
    ab_set_video_frame_ready_handler(nullptr);
    ab_set_event_handler(nullptr);
}

} // namespace

int main() {
    testGamepadMapper();
    testVideoAndInputTransport();
    std::cout << "Linux video decode (OpenH264 + parity repair + resize + keyframe recovery), "
                 "remote mouse/gamepad input, and evdev gamepad mapper passed\n";
    return 0;
}
