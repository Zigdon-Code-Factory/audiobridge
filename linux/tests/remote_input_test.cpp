#include "remote_input.h"
#include "input_protocol.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

void testNoticeJson() {
    const auto json = RemoteInput::noticeJson(42, "Test notice");
    assert(json == "{\"type\":\"input\",\"stream\":42,\"message\":\"Test notice\"}");
    std::puts("  noticeJson passed");
}

void testPadTranslation() {
    // Neutral state.
    {
        const auto s = RemoteInput::translatePad({});
        assert(!s.btnA && !s.btnB && !s.btnX && !s.btnY);
        assert(!s.btnLB && !s.btnRB && !s.btnBack && !s.btnStart && !s.btnGuide);
        assert(!s.btnThumbL && !s.btnThumbR);
        assert(s.hatX == 0 && s.hatY == 0);
        assert(s.leftX == 0 && s.leftY == 0 && s.rightX == 0 && s.rightY == 0);
        assert(s.leftTrigger == 0 && s.rightTrigger == 0);
    }

    // All face/shoulder/system/thumb buttons + D-pad up-left + sticks + triggers.
    {
        InputProtocol::Pad pad;
        pad.buttons = 0x0001 | 0x0004 | 0x0010 | 0x0020 | 0x0040 | 0x0080 |
                      0x0100 | 0x0200 | 0x0400 | 0x1000 | 0x2000 | 0x4000 | 0x8000;
        pad.leftTrigger = 123;
        pad.rightTrigger = 255;
        pad.leftX = -15000;
        pad.leftY = 32767;   // XInput up -> evdev -32767 (up)
        pad.rightX = 20000;
        pad.rightY = -32768; // XInput down -> evdev +32767 (down)

        const auto s = RemoteInput::translatePad(pad);
        assert(s.btnA && s.btnB && s.btnX && s.btnY);
        assert(s.btnLB && s.btnRB && s.btnBack && s.btnStart && s.btnGuide);
        assert(s.btnThumbL && s.btnThumbR);
        assert(s.hatX == -1 && s.hatY == -1);
        assert(s.leftTrigger == 123 && s.rightTrigger == 255);
        assert(s.leftX == -15000 && s.leftY == -32767);
        assert(s.rightX == 20000 && s.rightY == 32767);
    }

    // D-pad down-right.
    {
        InputProtocol::Pad pad;
        pad.buttons = 0x0002 | 0x0008;
        const auto s = RemoteInput::translatePad(pad);
        assert(s.hatX == 1 && s.hatY == 1);
    }
    std::puts("  translatePad passed");
}

void testX11MouseAndUinputNotice() {
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        std::puts("  No X11 display; skipping live XTest checks");
        return;
    }

    const int screen = DefaultScreen(dpy);
    const Window root = RootWindow(dpy, screen);
    Window win = XCreateSimpleWindow(dpy, root, 100, 100, 300, 200, 0,
                                     BlackPixel(dpy, screen), WhitePixel(dpy, screen));
    XSelectInput(dpy, win, ButtonPressMask | ButtonReleaseMask | PointerMotionMask);
    XMapRaised(dpy, win);
    XSync(dpy, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::string> notices;

    RemoteInput input(
        [&](uint64_t session, uint32_t stream, WindowStreamHost::Target& target) -> bool {
            if (session != 1 || stream != 1) return false;
            target = {1, uint32_t(win), -1, 100, 100, 300, 200};
            return true;
        },
        [&](uint64_t, uint32_t, const std::string& msg) {
            std::lock_guard<std::mutex> lock(mu);
            notices.push_back(msg);
            cv.notify_all();
        },
        [](const std::string&) {});

    InputProtocol::Sender sender;
    sender.begin(1);

    auto deliver = [&]() {
        uint8_t wire[InputProtocol::packetSize];
        sender.take(wire);
        InputProtocol::State state;
        assert(InputProtocol::decode(wire, sizeof(wire), state));
        input.receive(1, "TestClient", state);
    };

    // Move pointer outside window first, verify allow(false) ignores remote input.
    XWarpPointer(dpy, None, root, 0, 0, 0, 0, 10, 10);
    XSync(dpy, False);
    assert(!input.allowed());
    sender.move(25, 15);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    {
        Window r1, r2;
        int rx = 0, ry = 0, wx = 0, wy = 0;
        unsigned int mask = 0;
        assert(XQueryPointer(dpy, root, &r1, &r2, &rx, &ry, &wx, &wy, &mask));
        assert(rx == 10 && ry == 10);
    }

    // Now allow remote control and verify cursor snaps inside window + moves + clamps.
    input.allow(true);
    assert(input.allowed());
    sender.begin(1);
    sender.move(30, -20);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    {
        Window r1, r2;
        int rx = 0, ry = 0, wx = 0, wy = 0;
        unsigned int mask = 0;
        assert(XQueryPointer(dpy, root, &r1, &r2, &rx, &ry, &wx, &wy, &mask));
        // Started outside -> centered at (250, 200), then moved (+30, -20) -> (280, 180).
        assert(rx >= 100 && rx < 400 && ry >= 100 && ry < 300);
        assert(rx == 280 && ry == 180);
    }

    // Huge movement clamps to window bounds.
    sender.move(5000, 5000);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    {
        Window r1, r2;
        int rx = 0, ry = 0, wx = 0, wy = 0;
        unsigned int mask = 0;
        assert(XQueryPointer(dpy, root, &r1, &r2, &rx, &ry, &wx, &wy, &mask));
        assert(rx == 399 && ry == 299);
    }

    // Click and scroll events reach the X11 window.
    sender.move(-100, -100);
    sender.button(InputProtocol::Button::Left, true);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    sender.button(InputProtocol::Button::Left, false);
    sender.scroll(0, 120);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    bool sawLeftPress = false, sawLeftRelease = false, sawScrollUp = false;
    while (XPending(dpy)) {
        XEvent ev{};
        XNextEvent(dpy, &ev);
        if (ev.type == ButtonPress && ev.xbutton.button == 1) sawLeftPress = true;
        if (ev.type == ButtonRelease && ev.xbutton.button == 1) sawLeftRelease = true;
        if (ev.type == ButtonPress && ev.xbutton.button == 4) sawScrollUp = true;
    }
    assert(sawLeftPress && sawLeftRelease && sawScrollUp);

    // Whatever covers the spot must not get the click: here a menu or screen locker of another
    // program, which no window list mentions and which stays on top.
    const auto presses = [&](Window window) {
        XSync(dpy, False);
        int count = 0;
        XEvent ev{};
        while (XCheckTypedWindowEvent(dpy, window, ButtonPress, &ev)) ++count;
        return count;
    };
    const auto click = [&](std::chrono::milliseconds wait) {
        sender.button(InputProtocol::Button::Left, true);
        sender.button(InputProtocol::Button::Left, false);
        deliver();
        std::this_thread::sleep_for(wait);
    };
    XSetWindowAttributes popup{};
    popup.override_redirect = True;
    Window cover = XCreateWindow(dpy, root, 0, 0, 1000, 1000, 0, CopyFromParent, InputOutput, CopyFromParent,
                                 CWOverrideRedirect, &popup);
    XSelectInput(dpy, cover, ButtonPressMask | VisibilityChangeMask);
    XMapRaised(dpy, cover);
    XSync(dpy, False);
    std::atomic<bool> stayOnTop{true};
    std::thread keeper([&] {
        Display* own = XOpenDisplay(nullptr);
        while (stayOnTop) {
            XRaiseWindow(own, cover);
            XSync(own, False);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        XCloseDisplay(own);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    click(std::chrono::milliseconds(300));
    assert(presses(cover) == 0);
    {
        std::lock_guard<std::mutex> lock(mu);
        assert(!notices.empty() && notices.back().find("covers") != std::string::npos);
        notices.clear();
    }
    // Its own menu does get it.
    const Atom pidAtom = XInternAtom(dpy, "_NET_WM_PID", False);
    const long pid = getpid();
    for (const Window window : {win, cover})
        XChangeProperty(dpy, window, pidAtom, XA_CARDINAL, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char*>(&pid), 1);
    XSync(dpy, False);
    click(std::chrono::milliseconds(100));
    assert(presses(cover) == 1);
    stayOnTop = false;
    keeper.join();
    XDestroyWindow(dpy, cover);

    // Mostly outside the screen: the X server keeps the pointer on the screen, over another window.
    Window other = XCreateSimpleWindow(dpy, root, 0, 0, 90, 90, 0, 0, 0);
    XSelectInput(dpy, other, ButtonPressMask);
    XMapRaised(dpy, other);
    XMoveWindow(dpy, win, -400, 0);
    XSync(dpy, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100)); // past the last failed attempt
    click(std::chrono::milliseconds(300));
    assert(presses(other) == 0);
    XDestroyWindow(dpy, other);
    XMoveWindow(dpy, win, 100, 100);
    XSync(dpy, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    presses(win);
    {
        std::lock_guard<std::mutex> lock(mu);
        notices.clear();
    }

    // Off and on again: nothing is repeated, and the next click works.
    input.allow(false);
    input.allow(true);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    assert(presses(win) == 0);
    click(std::chrono::milliseconds(100));
    assert(presses(win) == 1);

    // Silence auto-releases a held button after 600ms.
    sender.button(InputProtocol::Button::Right, true);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(850));
    bool sawRightPress = false, sawRightRelease = false;
    while (XPending(dpy)) {
        XEvent ev{};
        XNextEvent(dpy, &ev);
        if (ev.type == ButtonPress && ev.xbutton.button == 3) sawRightPress = true;
        if (ev.type == ButtonRelease && ev.xbutton.button == 3) sawRightRelease = true;
    }
    assert(sawRightPress && sawRightRelease);

    // A client that disconnects lets go at once.
    sender.button(InputProtocol::Button::Right, false);
    sender.button(InputProtocol::Button::Middle, true);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    input.end(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    {
        XSync(dpy, False);
        XEvent ev{};
        assert(XCheckTypedWindowEvent(dpy, win, ButtonRelease, &ev) && ev.xbutton.button == 2);
    }

    // Gamepad packet: if /dev/uinput is unavailable (as in headless/WSL), emits a clean one-time notice.
    InputProtocol::Pad pad{};
    pad.buttons = 0x1000;
    sender.pad(true, pad);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    pad.buttons = 0x2000;
    sender.pad(true, pad);
    deliver();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    {
        std::lock_guard<std::mutex> lock(mu);
        // Either /dev/uinput worked (0 notices) or emitted exactly 1 clear notice (no spam, no crash).
        assert(notices.size() <= 1);
        if (!notices.empty()) {
            assert(notices[0].find("uinput") != std::string::npos);
        }
    }

    input.allow(false);
    input.stop();
    XDestroyWindow(dpy, win);
    XSync(dpy, False);
    XCloseDisplay(dpy);
    std::puts("  Live XTest & uinput notice passed");
}

} // namespace

int main() {
    testNoticeJson();
    testPadTranslation();
    testX11MouseAndUinputNotice();
    std::puts("linux_remote_input_test passed");
    return 0;
}
