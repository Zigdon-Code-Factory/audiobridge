// Drives the real mouse pointer inside this test's own window, and a virtual controller.
#include "remote_input.h"
#include <Windows.h>
#include <Xinput.h>
#include <cassert>
#include <cstdio>

using InputProtocol::Button;

static int downs = 0, ups = 0, rights = 0, scrolled = 0, sideways = 0, coverHits = 0;
static HWND cover = nullptr;
static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (window == cover && (message == WM_LBUTTONDOWN || message == WM_MOUSEWHEEL)) ++coverHits;
    else if (message == WM_LBUTTONDOWN) ++downs;
    else if (message == WM_LBUTTONUP) ++ups;
    else if (message == WM_RBUTTONUP) ++rights;
    else if (message == WM_MOUSEWHEEL) scrolled += GET_WHEEL_DELTA_WPARAM(w);
    else if (message == WM_MOUSEHWHEEL) sideways += GET_WHEEL_DELTA_WPARAM(w);
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(window, message, w, l);
}
static void pump(DWORD ms) {
    const auto end = GetTickCount64() + ms;
    do {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        Sleep(1);
    } while (GetTickCount64() < end);
}
template <class Done> static bool eventually(Done done, DWORD ms = 1500) {
    const auto end = GetTickCount64() + ms;
    while (!done() && GetTickCount64() < end) pump(5);
    return done();
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    LASTINPUTINFO idle{sizeof(idle)};
    if (GetLastInputInfo(&idle) && GetTickCount() - idle.dwTime < 30000)
        return std::puts("Someone is using this PC; run it again with hands off."), 2;
    POINT original{};
    GetCursorPos(&original);

    WNDCLASSW type{};
    type.lpfnWndProc = procedure;
    type.lpszClassName = L"AudioBridgeInputTest";
    type.hbrBackground = HBRUSH(COLOR_WINDOW + 1);
    RegisterClassW(&type);
    const auto create = [&](const wchar_t* title, DWORD extra, DWORD style) {
        HWND window = CreateWindowExW(WS_EX_NOACTIVATE | extra, type.lpszClassName, title, style, 300, 300, 500, 400,
                                      nullptr, nullptr, nullptr, nullptr);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        return window;
    };
    const HWND window = create(L"AudioBridge input test", WS_EX_TOPMOST, WS_POPUP | WS_BORDER);
    pump(200);
    RECT area{};
    GetWindowRect(window, &area);
    const int middleX = (area.left + area.right) / 2, middleY = (area.top + area.bottom) / 2;

    std::string notice;
    std::mutex noticeMutex;
    RemoteInput input(
        [&](uint64_t, uint32_t stream, WindowStreamHost::Target& target) {
            target = {stream, window, nullptr};
            return stream == 5 || stream == 6;
        },
        [&](uint64_t, uint32_t, const std::string& text) {
            std::lock_guard<std::mutex> lock(noticeMutex);
            notice = text;
            std::printf("notice: %s\n", text.c_str());
        },
        [](const std::string& line) { std::printf("%s\n", line.c_str()); });
    InputProtocol::Sender sender;
    const auto send = [&] {
        uint8_t wire[InputProtocol::packetSize];
        sender.take(wire);
        InputProtocol::State state;
        assert(InputProtocol::decode(wire, sizeof(wire), state));
        input.receive(1, "Test", state);
    };
    const auto cursorIs = [](int x, int y) {
        POINT at{};
        GetCursorPos(&at);
        return at.x == x && at.y == y;
    };

    // Nothing happens before it is allowed, or for a stream that is not being watched.
    sender.begin(5);
    sender.move(10, 10);
    send();
    pump(100);
    assert(cursorIs(original.x, original.y));
    input.allow(true);
    sender.begin(4);
    sender.move(10, 10);
    send();
    pump(100);
    assert(cursorIs(original.x, original.y));

    // The first movement starts at the window's center and is exact to the pixel.
    sender.begin(5);
    sender.move(37, -21);
    send();
    assert(eventually([&] { return cursorIs(middleX + 37, middleY - 21); }));
    sender.button(Button::Left, true);
    sender.button(Button::Left, false);
    sender.button(Button::Right, true);
    sender.button(Button::Right, false);
    send();
    const bool clicked = eventually([&] { return downs == 1 && ups == 1 && rights == 1; });
    if (!clicked) std::printf("left %d/%d, right %d\n", downs, ups, rights);
    assert(clicked);
    sender.scroll(-120, 125);
    send();
    assert(eventually([&] { return scrolled == 120 && sideways == -120; }));
    sender.scroll(0, 15); // completes the next small step
    send();
    assert(eventually([&] { return scrolled == 140; }));

    // It cannot leave the window.
    sender.move(-10000, -10000);
    send();
    assert(eventually([&] { return cursorIs(area.left, area.top); }));
    sender.move(10000, 10000);
    send();
    assert(eventually([&] { return cursorIs(area.right - 1, area.bottom - 1); }));
    sender.move(-200, -150);
    send();
    assert(eventually([&] { return cursorIs(area.right - 201, area.bottom - 151); }));
    // Moved away on the PC meanwhile: it continues where the client left it.
    SetCursorPos(area.right + 40, area.bottom + 40);
    sender.move(1, 0);
    send();
    assert(eventually([&] { return cursorIs(area.right - 200, area.bottom - 151); }));

    // A click on a covered spot brings the window forward instead of reaching the other program.
    cover = create(L"AudioBridge cover test", WS_EX_TOPMOST, WS_POPUP | WS_BORDER);
    pump(200);
    sender.button(Button::Left, true);
    send();
    assert(eventually([&] { return downs == 2; }) && !coverHits);
    DestroyWindow(cover);
    cover = nullptr;

    // Held buttons end when the client falls silent, changes its window, or is no longer allowed.
    assert(ups == 1);
    pump(300);
    assert(ups == 1);
    assert(eventually([&] { return ups == 2; }));
    sender.button(Button::Left, false);
    sender.button(Button::Left, true);
    send();
    assert(eventually([&] { return downs == 3; }));
    sender.begin(6);
    sender.move(0, 0);
    send();
    assert(eventually([&] { return ups == 3; }, 300));
    sender.button(Button::Left, true);
    send();
    assert(eventually([&] { return downs == 4; }));
    input.allow(false);
    assert(eventually([&] { return ups == 4; }, 300));
    // Switched on again in the middle of a stream: nothing from before is repeated.
    sender.button(Button::Left, false);
    sender.move(50, 0);
    for (int i = 0; i < 10; ++i) send();
    SetCursorPos(original.x, original.y);
    input.allow(true);
    send();
    pump(150);
    assert(cursorIs(original.x, original.y) && downs == 4 && ups == 4);

    // A controller appears with the state it was sent, centers on silence, and goes away.
    const auto find = [](WORD buttons, SHORT x, SHORT y = 0) {
        for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) {
            XINPUT_STATE state{};
            if (XInputGetState(i, &state) == ERROR_SUCCESS && state.Gamepad.wButtons == buttons && state.Gamepad.sThumbLX == x &&
                state.Gamepad.sThumbLY == y && !state.Gamepad.sThumbRX && !state.Gamepad.sThumbRY)
                return true;
        }
        return false;
    };
    const InputProtocol::Pad pad{XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_DPAD_UP, 0, 200, 12345, 0, 0, 0};
    const auto count = [] {
        DWORD n = 0;
        XINPUT_STATE state{};
        for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) n += XInputGetState(i, &state) == ERROR_SUCCESS;
        return n;
    };
    const DWORD others = count();
    const auto repeatUntil = [&](auto done, DWORD ms) {
        const auto end = GetTickCount64() + ms;
        while (!done() && GetTickCount64() < end) {
            send();
            pump(50);
        }
        return done();
    };
    sender.pad(true, {}); // must be centered before anyone touches it
    if (!others) assert(repeatUntil([&] {
        std::lock_guard<std::mutex> lock(noticeMutex);
        return !notice.empty() || find(0, 0);
    }, 5000));
    sender.pad(true, pad);
    const bool present = repeatUntil([&] {
        std::lock_guard<std::mutex> lock(noticeMutex);
        return !notice.empty() || find(pad.buttons, pad.leftX);
    }, 5000);
    assert(present);
    const char* controller = "controller passed";
    if (!notice.empty()) controller = notice.c_str();
    else {
        assert(eventually([&] { return !find(pad.buttons, pad.leftX); }, 1500)); // silence
        assert(repeatUntil([&] { return find(pad.buttons, pad.leftX); }, 1000));
        DWORD before = 0, after = 0;
        before = count();
        sender.pad(false, {});
        send();
        assert(eventually([&] { return (after = count()) == before - 1; }, 3000));
    }
    input.stop();
    DestroyWindow(window);
    std::printf("remote input passed; %s\n", controller);
}
