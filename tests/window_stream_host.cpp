// Manual device-test server: the production transport and window streaming on its own ports,
// without audio devices or the desktop UI, so it can run beside an installed AudioBridge.
//   window_stream_host <port> <device name> [seconds] [drawn frames per second, default 60]
//                      [1 to allow remote control]
// Approves and grants Admin to the first device with exactly that name, and to no other.
// Shows two animated windows; each draws the time in milliseconds as 16 black/white cells.
#include "network.h"
#include "window_stream.h"
#include "remote_input.h"
#include <timeapi.h>
#include <atomic>
#include <thread>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <vector>

static unsigned painted = 0;

static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_ERASEBKGND) return 1;
    static const std::map<UINT, const char*> names{{WM_LBUTTONDOWN, "left down"}, {WM_LBUTTONUP, "left up"},
        {WM_RBUTTONDOWN, "right down"}, {WM_RBUTTONUP, "right up"}, {WM_MBUTTONDOWN, "middle down"},
        {WM_MOUSEWHEEL, "wheel"}, {WM_MOUSEHWHEEL, "sideways wheel"}, {WM_MOUSEMOVE, "move"}};
    if (const auto name = names.find(message); name != names.end()) {
        std::printf("mouse %s %d %d", name->second, int(short(LOWORD(l))), int(short(HIWORD(l))));
        if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) std::printf(" by %d", GET_WHEEL_DELTA_WPARAM(w));
        std::printf(" at %u\n", timeGetTime());
    }
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        HDC screen = BeginPaint(window, &paint);
        RECT area;
        GetClientRect(window, &area);
        HDC dc = CreateCompatibleDC(screen);
        HBITMAP bitmap = CreateCompatibleBitmap(screen, area.right, area.bottom);
        HGDIOBJ old = SelectObject(dc, bitmap);
        HBRUSH back = CreateSolidBrush(COLORREF(GetWindowLongPtrW(window, GWLP_USERDATA)));
        FillRect(dc, &area, back);
        DeleteObject(back);
        const auto now = timeGetTime();
        for (int bit = 0; bit < 16; ++bit) {
            RECT cell{area.right * bit / 16, 0, area.right * (bit + 1) / 16, area.bottom / 5};
            FillRect(dc, &cell, HBRUSH(GetStockObject((now >> (15 - bit)) & 1 ? WHITE_BRUSH : BLACK_BRUSH)));
        }
        wchar_t text[64];
        wsprintfW(text, L"%u", now);
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkMode(dc, TRANSPARENT);
        HFONT font = CreateFontW(area.bottom / 5, 0, 0, 0, FW_BOLD, 0, 0, 0, 0, 0, 0, 0, 0, L"Consolas");
        HGDIOBJ oldFont = SelectObject(dc, font);
        DrawTextW(dc, text, -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, oldFont);
        DeleteObject(font);
        const int x = int((std::sin(now / 700.0) + 1) / 2 * (area.right - 60));
        RECT block{x, area.bottom * 3 / 4, x + 60, area.bottom * 3 / 4 + 60};
        FillRect(dc, &block, HBRUSH(GetStockObject(WHITE_BRUSH)));
        BitBlt(screen, 0, 0, area.right, area.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        EndPaint(window, &paint);
        ++painted;
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 3) return std::puts("window_stream_host <port> <device name> [seconds] [fps]"), 2;
    const std::string device = argv[2];
    const DWORD seconds = argc > 3 ? DWORD(atoi(argv[3])) : 600;
    const double drawFps = argc > 4 ? atof(argv[4]) : 60;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);
    // As in the PC app: keeps that request while the windows here are covered or minimized.
    PROCESS_POWER_THROTTLING_STATE throttling{PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
    WNDCLASSW type{};
    type.lpfnWndProc = procedure;
    type.lpszClassName = L"AudioBridgeStreamHost";
    RegisterClassW(&type);
    struct { const wchar_t* title; COLORREF color; int x, width, height; } windows[] = {
        {L"Test landscape", RGB(150, 40, 40), 60, 1280, 720}, {L"Test portrait", RGB(40, 40, 150), 1380, 500, 800}};
    std::vector<HWND> shown;
    for (const auto& w : windows) {
        HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_APPWINDOW, type.lpszClassName, w.title,
            WS_OVERLAPPEDWINDOW, w.x, 60, w.width, w.height, nullptr, nullptr, nullptr, nullptr);
        SetWindowLongPtrW(window, GWLP_USERDATA, LONG_PTR(w.color));
        ShowWindow(window, SW_SHOWNOACTIVATE);
        shown.push_back(window);
    }

    Network network;
    std::atomic<bool> paired{false};
    std::atomic<uint64_t> bytes{0}, frames{0};
    WindowStreamHost video(
        [&](uint64_t session, uint8_t kind, const uint8_t* data, size_t length) {
            if (kind == VideoProtocol::dataType) {
                bytes += length;
                if (VideoProtocol::get16(data + 12) == 0) ++frames;
            }
            else std::printf("state %.*s\n", int((std::min)(length, size_t(160))), reinterpret_cast<const char*>(data));
            return network.sendVideo(session, kind, data, length);
        },
        [](const std::string& line) { std::printf("%s\n", line.c_str()); });
    network.setVideoCallback([&](uint64_t session, const std::string& name, const VideoProtocol::Request& request) {
        if (request.op != VideoProtocol::Op::List) std::printf("request op=%d stream=%u\n", int(request.op), request.stream);
        video.request(session, name, request);
    });
    RemoteInput input(
        [&](uint64_t session, uint32_t stream, WindowStreamHost::Target& target) {
            return video.target(session, stream, target);
        },
        [&](uint64_t session, uint32_t stream, const std::string& message) {
            const auto json = RemoteInput::noticeJson(stream, message);
            std::printf("notice %s\n", message.c_str());
            network.sendVideo(session, VideoProtocol::controlType, reinterpret_cast<const uint8_t*>(json.data()), json.size());
        },
        [](const std::string& line) { std::printf("%s\n", line.c_str()); });
    const bool control = argc > 5 && atoi(argv[5]);
    input.allow(control);
    network.setInputCallback([&](uint64_t session, const std::string& name, const InputProtocol::State& state) {
        input.receive(session, name, state);
    });
    network.setCallbacks([](const std::string& name) { std::printf("connected %s\n", name.c_str()); },
        [] { std::puts("disconnected"); }, [](bool) {}, {},
        [&](const std::string& token, const std::string& name, const std::string&) {
            if (token.empty()) return;
            if (name == device && !paired.exchange(true)) network.approvePeer(token);
            else network.rejectPeer(token);
        });
    if (!network.initialize("AudioBridge video test", 0, uint16_t(atoi(argv[1])))) return 1;

    // A quiet tone paced like the PC app's audio, to see on the client whether video harms it.
    std::atomic<bool> quit{false};
    network.sendSettings(10, 5, 240, true);
    std::thread audio([&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        int16_t pcm[480];
        uint64_t sample = 0;
        auto due = std::chrono::steady_clock::now();
        while (!quit) {
            for (int i = 0; i < 240; ++i, ++sample)
                pcm[i * 2] = pcm[i * 2 + 1] = int16_t(300 * std::sin(double(sample % 48000) * 6.283185307 * 440 / 48000));
            network.sendAudioPcm(pcm, 240);
            std::this_thread::sleep_until(due += std::chrono::milliseconds(5));
        }
    });

    const DWORD end = timeGetTime() + seconds * 1000;
    DWORD next = 0;
    uint64_t lastBytes = 0, lastFrames = 0;
    const auto start = std::chrono::steady_clock::now();
    uint64_t drawn = 0;
    while (int32_t(timeGetTime() - end) < 0) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        const auto due = uint64_t(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() * drawFps);
        if (due > drawn) {
            drawn = due;
            for (HWND window : shown) InvalidateRect(window, nullptr, FALSE);
        }
        if (int32_t(timeGetTime() - next) >= 0) {
            next = timeGetTime() + 500;
            for (const auto& peer : network.getApprovedPeers())
                if (peer.second.clientName == device && !peer.second.admin) network.setPeerAdmin(peer.first, true);
            network.sendControlState(std::string("{\"revision\":1,\"jitter\":10,\"windowVideo\":true,\"windowInput\":") +
                (control ? "true}" : "false}"));
            if (bytes != lastBytes) {
                std::printf("video %.2f Mbit/s rtt %.1f ms sent %u fps drawn %u fps\n", (bytes - lastBytes) * 16 / 1e6,
                    network.getClientRtt(), unsigned(frames - lastFrames) * 2, painted * 2 / unsigned(shown.size()));
                lastBytes = bytes;
                lastFrames = frames;
            }
            painted = 0;
            network.sendPing();
        }
        Sleep(1);
    }
    quit = true;
    audio.join();
    input.stop();
    video.stop();
    network.shutdown();
}
