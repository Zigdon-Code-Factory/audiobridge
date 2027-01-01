// End to end on this PC's real GPU: captures two windows owned by this test, encodes them,
// and checks the stream through switching, resizing, loss recovery, closing and denial.
// Pass a file name to also save the first stream's H.264 for manual viewing.
#include "window_stream.h"
#include <windows.h>
#include <timeapi.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <fstream>

using Clock = std::chrono::steady_clock;
using namespace VideoProtocol;

static std::atomic<int> tick{0};
static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_TIMER) { ++tick; InvalidateRect(window, nullptr, FALSE); return 0; }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(window, &paint);
        RECT area;
        GetClientRect(window, &area);
        HBRUSH back = CreateSolidBrush(COLORREF(GetWindowLongPtrW(window, GWLP_USERDATA)));
        FillRect(dc, &area, back);
        DeleteObject(back);
        const int x = tick * 4 % (std::max)(1L, area.right);
        RECT bar{x, 0, x + 40, area.bottom};
        FillRect(dc, &bar, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

static HWND create(const wchar_t* title, COLORREF color, int x, int width, int height) {
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_APPWINDOW, L"AudioBridgeStreamTest", title,
                                  WS_OVERLAPPEDWINDOW, x, 80, width, height, nullptr, nullptr, nullptr, nullptr);
    assert(window);
    SetWindowLongPtrW(window, GWLP_USERDATA, LONG_PTR(color));
    ShowWindow(window, SW_SHOWNOACTIVATE);
    SetTimer(window, 1, 15, nullptr);
    return window;
}

template <class Predicate> static bool pumpUntil(Predicate done, int milliseconds) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(milliseconds);
    while (!done() && Clock::now() < deadline) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        Sleep(1);
    }
    return done();
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    timeBeginPeriod(1);
    PROCESS_POWER_THROTTLING_STATE throttling{PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                              PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
    WNDCLASSW type{};
    type.lpfnWndProc = procedure;
    type.lpszClassName = L"AudioBridgeStreamTest";
    RegisterClassW(&type);
    HWND red = create(L"Stream test red \u00e9\U0001F3AE\"", RGB(200, 30, 30), 80, 800, 600);
    HWND blue = create(L"Stream test blue", RGB(30, 30, 200), 900, 500, 700);

    std::mutex mutex;
    Assembler assembler;
    std::vector<Frame> frames;
    std::vector<std::string> messages;
    std::atomic<bool> allowed{true};
    size_t bytes = 0, packets = 0;
    WindowStreamHost host(
        [&](uint64_t session, uint8_t kind, const uint8_t* data, size_t length) {
            assert(session == 41 || session == 42);
            if (!allowed) return false;
            std::lock_guard<std::mutex> lock(mutex);
            if (kind == controlType) messages.emplace_back(reinterpret_cast<const char*>(data), length);
            else {
                bytes += length;
                ++packets;
                assembler.push(data, length, frames);
            }
            return true;
        },
        [](const std::string& line) { std::printf("  %s\n", line.c_str()); });
    const auto has = [&](const std::string& part) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& m : messages) if (m.find(part) != std::string::npos) return true;
        return false;
    };
    const auto count = [&] { std::lock_guard<std::mutex> lock(mutex); return frames.size(); };
    const auto start = [&](HWND window, uint32_t stream, Quality quality = Quality::Balanced) {
        { std::lock_guard<std::mutex> lock(mutex); frames.clear(); assembler.reset(stream); bytes = packets = 0; }
        host.request(42, "Test", {Op::Start, quality, SourceKind::Window, uint32_t(uintptr_t(window)), stream});
    };

    // First of all, before anything here touches WinRT and keeps COM alive by accident: a
    // second viewer once crashed after the first had ended and COM had shut down with it.
    for (uint32_t stream = 1; stream <= 2; ++stream) {
        { std::lock_guard<std::mutex> lock(mutex); frames.clear(); assembler.reset(stream); }
        host.request(41, "Test", {Op::Start, Quality::Balanced, SourceKind::Window, uint32_t(uintptr_t(red)), stream});
        assert(pumpUntil([&] { return count() >= 3; }, 5000));
        host.request(41, "Test", {Op::Stop, Quality::Balanced, SourceKind::Window, 0, stream});
        pumpUntil([] { return false; }, 1000);
    }
    { std::lock_guard<std::mutex> lock(mutex); messages.clear(); }

    assert(WindowStreamHost::supported());
    host.request(42, "Test", {Op::List});
    assert(pumpUntil([&] { return has("Stream test blue") && has("\"app\":\"Display\""); }, 3000));
    assert(has("Stream test red \\u00e9\\ud83c\\udfae\\\""));
    for (const auto& m : messages)
        for (const char c : m) assert(c >= 0x20 && c < 0x7f);

    auto began = Clock::now();
    const auto since = [&] { return std::chrono::duration<double, std::milli>(Clock::now() - began).count(); };
    start(red, 1);
    assert(pumpUntil([&] { return count() >= 1; }, 5000));
    std::printf("first picture after %.0f ms\n", since());
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto& first = frames.front();
        assert(first.info.key && first.info.stream == 1);
        assert(first.info.width % 16 == 0 && first.info.height % 16 == 0);
        bool sps = false;
        for (size_t i = 0; i + 3 < first.bytes.size(); ++i)
            sps |= !first.bytes[i] && !first.bytes[i + 1] && first.bytes[i + 2] == 1 && (first.bytes[i + 3] & 31) == 7;
        assert(sps);
    }
    began = Clock::now();
    const size_t before = count();
    pumpUntil([] { return false; }, 3000);
    const double fps = (count() - before) * 1000.0 / since();
    std::printf("moving window: %.1f fps, %.2f Mbit/s\n", fps, bytes * 8 / since() / 1000);
    assert(fps > 40);
    {
        // Capture-to-send delay and frame sizes, the PC's share of latency.
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<int> ages, sizes;
        for (const auto& f : frames) {
            if (f.info.age) ages.push_back(f.info.age);
            if (!f.info.key) sizes.push_back(int(f.bytes.size()));
        }
        std::sort(ages.begin(), ages.end());
        std::sort(sizes.begin(), sizes.end());
        assert(!ages.empty() && !sizes.empty());
        std::printf("capture to send: median %.1f ms, p95 %.1f ms; keyframe %zu bytes, largest other %d\n",
                    ages[ages.size() / 2] / 10.0, ages[ages.size() * 95 / 100] / 10.0, frames.front().bytes.size(), sizes.back());
        assert(ages[ages.size() / 2] < 150);
    }
    if (argc > 1) {
        std::ofstream file(argv[1], std::ios::binary);
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& f : frames) file.write(reinterpret_cast<const char*>(f.bytes.data()), f.bytes.size());
    }

    // A keyframe request is answered without waiting for the periodic one.
    { std::lock_guard<std::mutex> lock(mutex); assembler.requireKey(); frames.clear(); }
    began = Clock::now();
    host.request(42, "Test", {Op::Keyframe, Quality::Balanced, SourceKind::Window, 0, 1});
    assert(pumpUntil([&] { return count() >= 1; }, 1000));
    std::printf("keyframe after %.0f ms\n", since());

    // Switching windows reuses the running session.
    for (uint32_t stream = 2; stream < 8; ++stream) {
        began = Clock::now();
        start(stream % 2 ? red : blue, stream);
        assert(pumpUntil([&] { return count() >= 1; }, 3000));
        std::printf("switched in %.0f ms\n", since());
        std::lock_guard<std::mutex> lock(mutex);
        const auto& info = frames.front().info;
        assert(info.stream == stream && (info.sourceWidth > info.sourceHeight) == (stream % 2 == 1));
    }

    // A chosen frame rate holds, also when it does not divide the window's own.
    {
        { std::lock_guard<std::mutex> lock(mutex); frames.clear(); assembler.reset(8); }
        host.request(42, "Test", {Op::Start, Quality::Balanced, SourceKind::Window, uint32_t(uintptr_t(red)), 8, 25});
        assert(pumpUntil([&] { return count() >= 1; }, 3000));
        pumpUntil([] { return false; }, 500);
        const size_t from = count();
        began = Clock::now();
        pumpUntil([] { return false; }, 2000);
        const double limited = (count() - from) * 1000.0 / since();
        std::printf("limited to 25 fps: %.1f fps\n", limited);
        assert(limited > 20 && limited < 27);
        start(red, 9);
        assert(pumpUntil([&] { return count() >= 1; }, 3000));
    }

    // Late or repeated requests never undo the newest choice.
    host.request(42, "Test", {Op::Start, Quality::Balanced, SourceKind::Window, uint32_t(uintptr_t(blue)), 8});
    host.request(42, "Test", {Op::Stop, Quality::Balanced, SourceKind::Window, 0, 8});
    host.request(42, "Test", {Op::Start, Quality::Balanced, SourceKind::Window, uint32_t(uintptr_t(red)), 9});
    pumpUntil([] { return false; }, 400);
    {
        const size_t running = count();
        assert(pumpUntil([&] { return count() > running + 5; }, 1000));
        std::lock_guard<std::mutex> lock(mutex);
        assert(frames.back().info.stream == 9);
    }

    // Resizing changes the reported shape at once and the encoded size when it settles.
    SetWindowPos(red, nullptr, 80, 80, 1000, 400, SWP_NOZORDER | SWP_NOACTIVATE);
    assert(pumpUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return !frames.empty() && frames.back().info.sourceWidth > 950 && frames.back().info.height <= 416;
    }, 3000));

    // A covered window that stops drawing is reported, and can be brought to the front.
    KillTimer(red, 1);
    SetWindowPos(blue, HWND_TOPMOST, 60, 60, 1100, 500, SWP_NOACTIVATE);
    assert(pumpUntil([&] { return has("\"state\":\"covered\""); }, 5000));
    SetWindowPos(blue, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    host.request(42, "Test", {Op::Raise, Quality::Balanced, SourceKind::Window, 0, 9});
    assert(pumpUntil([&] {
        for (HWND w = GetWindow(blue, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) if (w == red) return true;
        return false;
    }, 2000));
    assert(GetForegroundWindow() != red);
    SetTimer(red, 1, 15, nullptr);

    ShowWindow(red, SW_SHOWMINNOACTIVE);
    assert(pumpUntil([&] { return has("\"state\":\"minimized\""); }, 2000));
    host.request(42, "Test", {Op::Raise, Quality::Balanced, SourceKind::Window, 0, 9});
    assert(pumpUntil([&] { return !IsIconic(red); }, 2000));
    ShowWindow(red, SW_SHOWMINNOACTIVE);
    // Choosing a minimized window brings it back.
    start(red, 10, Quality::DataSaver);
    assert(pumpUntil([&] { return count() >= 1; }, 3000));
    assert(!IsIconic(red));

    // Keep in view: undoes covering and minimizing, survives a quality change without moving
    // again, and afterwards leaves the window as it was.
    {
        const auto topmost = [&] { return (GetWindowLongPtrW(red, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; };
        const auto place = [&] { RECT r{}; GetWindowRect(red, &r); return r; };
        const auto same = [](const RECT& a, const RECT& b) { return EqualRect(&a, &b) != 0; };
        const auto keep = [&](uint32_t stream, uint8_t mode, Quality quality) {
            { std::lock_guard<std::mutex> lock(mutex); frames.clear(); assembler.reset(stream); }
            host.request(42, "Test", {Op::Start, quality, SourceKind::Window, uint32_t(uintptr_t(red)), stream, 0, mode});
            assert(pumpUntil([&] { return count() >= 3; }, 3000));
        };
        const RECT original = place();
        const HWND active = GetForegroundWindow();
        keep(20, 1, Quality::Balanced);
        assert(pumpUntil([&] { return topmost(); }, 1000) && same(place(), original));
        ShowWindow(red, SW_SHOWMINNOACTIVE);
        assert(pumpUntil([&] { return !IsIconic(red); }, 2000));
        SetWindowPos(red, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        assert(pumpUntil([&] { return topmost(); }, 2000));

        int others = 0;
        for (int i = 0; i < GetSystemMetrics(SM_CMONITORS) && i < 16; ++i) {
            keep(21 + i * 2, uint8_t(2 + i), Quality::Balanced);
            pumpUntil([] { return false; }, 300);
            const RECT moved = place();
            others += !same(moved, original);
            keep(22 + i * 2, uint8_t(2 + i), Quality::DataSaver);
            pumpUntil([] { return false; }, 300);
            assert(same(place(), moved) && topmost());
        }
        assert(others == GetSystemMetrics(SM_CMONITORS) - 1);
        host.request(42, "Test", {Op::Stop, Quality::Balanced, SourceKind::Window, 0, 60});
        assert(pumpUntil([&] { return !topmost() && same(place(), original); }, 3000));
        assert(GetForegroundWindow() != red || active == red);
        std::printf("kept in view, also on %d other displays, and put back\n", others);
        start(red, 61, Quality::DataSaver);
        assert(pumpUntil([&] { return count() >= 1; }, 3000));
    }

    DestroyWindow(red);
    assert(pumpUntil([&] { return has("\"stream\":61,\"state\":\"ended\""); }, 3000));
    start(red, 62);
    assert(pumpUntil([&] { return has("\"stream\":62,\"state\":\"ended\""); }, 3000));

    // Losing Admin ends the stream; a new grant starts cleanly.
    start(blue, 63, Quality::High);
    assert(pumpUntil([&] { return count() >= 5; }, 3000));
    allowed = false;
    pumpUntil([] { return false; }, 300);
    allowed = true;
    start(blue, 64);
    assert(pumpUntil([&] { return count() >= 5; }, 3000));

    // Switching video sharing off stops active streams at once, denies new requests, and resumes cleanly.
    {
        { std::lock_guard<std::mutex> lock(mutex); messages.clear(); }
        host.allow(false);
        assert(!host.allowed());
        assert(pumpUntil([&] { return has("\"stream\":64,\"state\":\"denied\""); }, 2000));
        WindowStreamHost::Target activeTarget{};
        assert(!host.target(42, 64, activeTarget));
        const size_t afterDisable = count();
        pumpUntil([] { return false; }, 400);
        assert(count() == afterDisable);
        { std::lock_guard<std::mutex> lock(mutex); messages.clear(); }
        host.request(42, "Test", {Op::List});
        assert(pumpUntil([&] { return has("\"state\":\"denied\""); }, 2000));
        assert(!has("Stream test blue"));
        { std::lock_guard<std::mutex> lock(mutex); messages.clear(); }
        start(blue, 65);
        assert(pumpUntil([&] { return has("\"stream\":65,\"state\":\"denied\""); }, 2000));
        assert(count() == 0);
        host.allow(true);
        assert(host.allowed());
        start(blue, 66);
        assert(pumpUntil([&] { return count() >= 5; }, 3000));
        host.request(42, "Test", {Op::Stop, Quality::Balanced, SourceKind::Window, 0, 66});
    }
    pumpUntil([] { return false; }, 300);
    const size_t stopped = count();
    pumpUntil([] { return false; }, 700);
    assert(count() == stopped);
    host.stop();
    DestroyWindow(blue);
    std::puts("window_stream_test passed");
}
