#include "remote_input.h"
#include "x11_util.h"

#include <X11/extensions/XTest.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstring>
#include <vector>

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

namespace {

// The client repeats held input every 100 ms, so this much silence means it is gone.
constexpr auto silence = milliseconds(600);
// Games treat a vanished controller as an event, so a short interruption only centers it.
constexpr auto unplugAfter = std::chrono::seconds(6);

// XINPUT_GAMEPAD button masks (matching Windows XInput / ViGEm wire format).
constexpr uint16_t kXInputDpadUp        = 0x0001;
constexpr uint16_t kXInputDpadDown      = 0x0002;
constexpr uint16_t kXInputDpadLeft      = 0x0004;
constexpr uint16_t kXInputDpadRight     = 0x0008;
constexpr uint16_t kXInputStart         = 0x0010;
constexpr uint16_t kXInputBack          = 0x0020;
constexpr uint16_t kXInputLeftThumb     = 0x0040;
constexpr uint16_t kXInputRightThumb    = 0x0080;
constexpr uint16_t kXInputLeftShoulder  = 0x0100;
constexpr uint16_t kXInputRightShoulder = 0x0200;
constexpr uint16_t kXInputGuide         = 0x0400;
constexpr uint16_t kXInputA             = 0x1000;
constexpr uint16_t kXInputB             = 0x2000;
constexpr uint16_t kXInputX             = 0x4000;
constexpr uint16_t kXInputY             = 0x8000;

int invertStickY(int16_t v) {
    // XInput Y: +32767 is up, -32768 is down. Linux evdev xpad Y: -32768 is up, +32767 is down.
    if (v == -32768) return 32767;
    return -int(v);
}

struct Rect {
    int left = 0, top = 0, right = 0, bottom = 0;
    bool contains(int x, int y) const {
        return x >= left && x < right && y >= top && y < bottom;
    }
};

// The child of the root window that contains this one: usually the window manager's frame.
Window topLevel(Display* dpy, Window window) {
    for (int depth = 0; depth < 16; ++depth) {
        Window root = None, parent = None, *children = nullptr;
        unsigned count = 0;
        if (!XQueryTree(dpy, window, &root, &parent, &children, &count)) return None;
        if (children) XFree(children);
        if (parent == root || parent == None) return window;
        window = parent;
    }
    return None;
}

// The program's own window inside a window manager's frame, or None.
Window clientInside(Display* dpy, Window window, int depth = 0) {
    Atom type = None;
    int format = 0;
    unsigned long items = 0, after = 0;
    unsigned char* data = nullptr;
    const Atom state = XInternAtom(dpy, "WM_STATE", False);
    if (XGetWindowProperty(dpy, window, state, 0, 0, False, AnyPropertyType, &type, &format, &items, &after,
                           &data) == Success) {
        if (data) XFree(data);
        if (type != None) return window;
    }
    if (depth >= 3) return None;
    Window root = None, parent = None, *children = nullptr, found = None;
    unsigned count = 0;
    if (!XQueryTree(dpy, window, &root, &parent, &children, &count)) return None;
    for (unsigned i = 0; i < count && !found; ++i) found = clientInside(dpy, children[i], depth + 1);
    if (children) XFree(children);
    return found;
}

// Whether the pointer is over the window itself or something it opened, such as a menu. Asks
// the X server, which also knows menus, frames and screen lockers that no window list has.
bool pointerOn(Display* dpy, Window target, const Rect& area) {
    XSync(dpy, False);
    Window root = None, hit = None;
    int x = 0, y = 0, wx = 0, wy = 0;
    unsigned mask = 0;
    if (!XQueryPointer(dpy, DefaultRootWindow(dpy), &root, &hit, &x, &y, &wx, &wy, &mask) || !hit) return false;
    // The X server keeps the pointer on the screen, whatever part of the window is outside.
    if (!area.contains(x, y)) return false;
    if (hit == topLevel(dpy, target)) return true;

    XWindowAttributes attributes{};
    if (!XGetWindowAttributes(dpy, hit, &attributes)) return false;
    unsigned long ours = 0, theirs = 0;
    if (attributes.override_redirect && x11util::getWindowPid(dpy, target, ours) &&
        x11util::getWindowPid(dpy, hit, theirs) && ours == theirs)
        return true;
    // Dialogs, and dialogs of dialogs.
    Window window = attributes.override_redirect ? None : clientInside(dpy, hit);
    if (!window) window = hit;
    for (int depth = 0; window && depth < 8; ++depth) {
        Window owner = None;
        if (!XGetTransientForHint(dpy, window, &owner)) return false;
        if (owner == target) return true;
        window = owner;
    }
    return false;
}

unsigned x11ButtonFor(unsigned button) {
    switch (button) {
    case 0: return 1; // Left
    case 1: return 3; // Right
    case 2: return 2; // Middle
    default: return 1;
    }
}

class UInputGamepad {
public:
    ~UInputGamepad() { destroy(); }

    bool open(std::string& error) {
        destroy();
        fd_ = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0) {
            if (errno == EACCES || errno == EPERM) {
                error = "Controllers need permission to access /dev/uinput on this PC. Add your user to the input group or configure a udev rule.";
            } else {
                error = "Controllers need the Linux uinput device (/dev/uinput).";
            }
            return false;
        }

        auto fail = [&](const char* msg) {
            error = msg;
            close(fd_);
            fd_ = -1;
            return false;
        };

        if (ioctl(fd_, UI_SET_EVBIT, EV_KEY) < 0 ||
            ioctl(fd_, UI_SET_EVBIT, EV_ABS) < 0 ||
            ioctl(fd_, UI_SET_EVBIT, EV_SYN) < 0)
            return fail("Failed to configure virtual controller event types.");

        static constexpr int kButtons[] = {
            BTN_SOUTH, BTN_EAST, BTN_X, BTN_Y,
            BTN_TL, BTN_TR, BTN_SELECT, BTN_START, BTN_MODE,
            BTN_THUMBL, BTN_THUMBR,
        };
        for (int btn : kButtons) {
            if (ioctl(fd_, UI_SET_KEYBIT, btn) < 0)
                return fail("Failed to configure virtual controller buttons.");
        }

        auto setupAxis = [&](uint16_t code, int32_t minVal, int32_t maxVal, int32_t fuzz, int32_t flat) {
            if (ioctl(fd_, UI_SET_ABSBIT, code) < 0) return false;
            uinput_abs_setup abs{};
            abs.code = code;
            abs.absinfo.value = 0;
            abs.absinfo.minimum = minVal;
            abs.absinfo.maximum = maxVal;
            abs.absinfo.fuzz = fuzz;
            abs.absinfo.flat = flat;
            return ioctl(fd_, UI_ABS_SETUP, &abs) >= 0;
        };

        if (!setupAxis(ABS_X, -32768, 32767, 16, 128) ||
            !setupAxis(ABS_Y, -32768, 32767, 16, 128) ||
            !setupAxis(ABS_RX, -32768, 32767, 16, 128) ||
            !setupAxis(ABS_RY, -32768, 32767, 16, 128) ||
            !setupAxis(ABS_Z, 0, 255, 0, 0) ||
            !setupAxis(ABS_RZ, 0, 255, 0, 0) ||
            !setupAxis(ABS_HAT0X, -1, 1, 0, 0) ||
            !setupAxis(ABS_HAT0Y, -1, 1, 0, 0))
            return fail("Failed to configure virtual controller axes.");

        uinput_setup setup{};
        setup.id.bustype = BUS_USB;
        setup.id.vendor = 0x045e;  // Microsoft
        setup.id.product = 0x028e; // Xbox 360 Controller
        setup.id.version = 0x0110;
        std::strncpy(setup.name, "Microsoft X-Box 360 pad", sizeof(setup.name) - 1);

        if (ioctl(fd_, UI_DEV_SETUP, &setup) < 0 || ioctl(fd_, UI_DEV_CREATE) < 0)
            return fail("Failed to create virtual Xbox 360 controller via uinput.");

        created_ = true;
        return true;
    }

    bool send(const InputProtocol::Pad& pad) {
        if (fd_ < 0 || !created_) return false;
        const auto s = RemoteInput::translatePad(pad);
        std::vector<input_event> events;
        events.reserve(24);
        auto push = [&](uint16_t type, uint16_t code, int32_t value) {
            input_event ev{};
            ev.type = type;
            ev.code = code;
            ev.value = value;
            events.push_back(ev);
        };

        push(EV_KEY, BTN_SOUTH,  s.btnA ? 1 : 0);
        push(EV_KEY, BTN_EAST,   s.btnB ? 1 : 0);
        // BTN_X and BTN_Y as the real pad's driver sends them; the kernel's compass names differ.
        push(EV_KEY, BTN_X,      s.btnX ? 1 : 0);
        push(EV_KEY, BTN_Y,      s.btnY ? 1 : 0);
        push(EV_KEY, BTN_TL,     s.btnLB ? 1 : 0);
        push(EV_KEY, BTN_TR,     s.btnRB ? 1 : 0);
        push(EV_KEY, BTN_SELECT, s.btnBack ? 1 : 0);
        push(EV_KEY, BTN_START,  s.btnStart ? 1 : 0);
        push(EV_KEY, BTN_MODE,   s.btnGuide ? 1 : 0);
        push(EV_KEY, BTN_THUMBL, s.btnThumbL ? 1 : 0);
        push(EV_KEY, BTN_THUMBR, s.btnThumbR ? 1 : 0);

        push(EV_ABS, ABS_HAT0X, s.hatX);
        push(EV_ABS, ABS_HAT0Y, s.hatY);
        push(EV_ABS, ABS_X,     s.leftX);
        push(EV_ABS, ABS_Y,     s.leftY);
        push(EV_ABS, ABS_RX,    s.rightX);
        push(EV_ABS, ABS_RY,    s.rightY);
        push(EV_ABS, ABS_Z,     s.leftTrigger);
        push(EV_ABS, ABS_RZ,    s.rightTrigger);

        push(EV_SYN, SYN_REPORT, 0);

        const size_t total = events.size() * sizeof(input_event);
        const ssize_t written = ::write(fd_, events.data(), total);
        return written == ssize_t(total);
    }

    void destroy() {
        if (fd_ >= 0) {
            if (created_) {
                ioctl(fd_, UI_DEV_DESTROY);
                created_ = false;
            }
            close(fd_);
            fd_ = -1;
        }
    }

    bool isOpen() const { return fd_ >= 0 && created_; }

private:
    int fd_ = -1;
    bool created_ = false;
};

} // namespace

RemoteInput::EvdevPadState RemoteInput::translatePad(const InputProtocol::Pad& pad) {
    EvdevPadState s;
    const uint16_t b = pad.buttons;
    s.btnA      = (b & kXInputA) != 0;
    s.btnB      = (b & kXInputB) != 0;
    s.btnX      = (b & kXInputX) != 0;
    s.btnY      = (b & kXInputY) != 0;
    s.btnLB     = (b & kXInputLeftShoulder) != 0;
    s.btnRB     = (b & kXInputRightShoulder) != 0;
    s.btnBack   = (b & kXInputBack) != 0;
    s.btnStart  = (b & kXInputStart) != 0;
    s.btnGuide  = (b & kXInputGuide) != 0;
    s.btnThumbL = (b & kXInputLeftThumb) != 0;
    s.btnThumbR = (b & kXInputRightThumb) != 0;
    s.hatX = ((b & kXInputDpadRight) ? 1 : 0) - ((b & kXInputDpadLeft) ? 1 : 0);
    s.hatY = ((b & kXInputDpadDown) ? 1 : 0) - ((b & kXInputDpadUp) ? 1 : 0);
    s.leftX = int(pad.leftX);
    s.leftY = invertStickY(pad.leftY);
    s.rightX = int(pad.rightX);
    s.rightY = invertStickY(pad.rightY);
    s.leftTrigger = int(pad.leftTrigger);
    s.rightTrigger = int(pad.rightTrigger);
    return s;
}

class RemoteInput::Session {
public:
    Session(RemoteInput& owner, uint64_t id, std::string client, Display* dpy, bool hasXTest)
        : owner_(owner), id_(id), client_(std::move(client)), dpy_(dpy), hasXTest_(hasXTest),
          wayland_(x11util::isXWayland(dpy)) {}

    ~Session() {
        releaseButtons();
        unplug();
    }

    void apply(const InputProtocol::State& state) {
        InputProtocol::Receiver::Update update;
        if (!receiver_.accept(state, update)) return;
        heard_ = Clock::now();
        if (update.restarted) {
            releaseButtons();
            told_.clear();
            uinputNoticed_ = false;
            wheel_[0] = wheel_[1] = 0;
        }
        stream_ = state.stream;
        // Between two windows there is nothing to point at, but the controller stays plugged in.
        WindowStreamHost::Target target;
        const bool watching = owner_.find_(id_, state.stream, target);
        applyPad(state, watching);
        if (watching) applyMouse(update, target);
        else releaseButtons();
    }

    // False once there is nothing left to look after.
    bool check(Clock::time_point now) {
        if (now - heard_ < silence) return true;
        releaseButtons();
        if (pad_.isOpen() && sent_ != InputProtocol::Pad{}) sendPad({});
        if (now - heard_ >= unplugAfter) unplug();
        return now - heard_ < std::chrono::minutes(10);
    }

    // Remote control was switched off.
    void suspend() {
        releaseButtons();
        unplug();
        receiver_.rebase();
    }

private:
    void tell(const std::string& message) {
        if (message == told_ && Clock::now() - toldAt_ < std::chrono::seconds(5)) return;
        told_ = message;
        toldAt_ = Clock::now();
        owner_.notice_(id_, stream_, message);
    }

    void applyMouse(const InputProtocol::Receiver::Update& update, const WindowStreamHost::Target& target) {
        const bool moved = update.dx || update.dy;
        const bool scrolled = update.wheelX || update.wheelY;
        // Something held must be let go of once the window is gone, even without other news.
        const bool news = moved || scrolled || update.count;
        if (!news && !held_) return;
        if (!dpy_ || !hasXTest_) {
            tell("Mouse input requires an X11 session with the XTest extension.");
            return;
        }
        if (wayland_) {
            tell("Mouse control needs an X11 session on the PC. This one uses Wayland.");
            return;
        }

        const Window window = Window(target.window);
        Rect area{};
        if (window) {
            int wx = 0, wy = 0, ww = 0, wh = 0;
            bool viewable = false;
            if (x11util::isWindowMinimized(dpy_, window) ||
                !x11util::getWindowRootRect(dpy_, window, wx, wy, ww, wh, &viewable) || !viewable)
                return releaseButtons();
            area = {wx, wy, wx + ww, wy + wh};
        } else {
            const auto monitors = x11util::listMonitors(dpy_);
            if (target.monitor >= 0 && size_t(target.monitor) < monitors.size()) {
                const auto& m = monitors[size_t(target.monitor)];
                area = {m.x, m.y, m.x + m.width, m.y + m.height};
            } else if (target.width > 0 && target.height > 0) {
                area = {target.x, target.y, target.x + target.width, target.y + target.height};
            } else {
                return releaseButtons();
            }
        }
        if (area.right <= area.left || area.bottom <= area.top) return releaseButtons();
        if (!news) return;

        if (!announced_) {
            announced_ = true;
            owner_.log_("Remote control: " + client_ + " is using the mouse");
        }

        Window retRoot = None, retChild = None;
        int atX = 0, atY = 0, winX = 0, winY = 0;
        unsigned int mask = 0;
        if (!XQueryPointer(dpy_, DefaultRootWindow(dpy_), &retRoot, &retChild,
                           &atX, &atY, &winX, &winY, &mask))
            return;

        if (!area.contains(atX, atY)) {
            if (area.contains(leftX_, leftY_)) {
                atX = leftX_;
                atY = leftY_;
            } else {
                atX = (area.left + area.right) / 2;
                atY = (area.top + area.bottom) / 2;
            }
            XTestFakeMotionEvent(dpy_, -1, atX, atY, CurrentTime);
        }
        if (moved) {
            atX = std::clamp(atX + update.dx, area.left, area.right - 1);
            atY = std::clamp(atY + update.dy, area.top, area.bottom - 1);
            XTestFakeMotionEvent(dpy_, -1, atX, atY, CurrentTime);
        }
        leftX_ = atX;
        leftY_ = atY;

        for (size_t i = 0; i < update.count; ++i) {
            const unsigned button = update.changes[i] >> 1;
            const bool down = (update.changes[i] & 1) != 0;
            if (button >= InputProtocol::buttonCount) continue;
            const unsigned bit = 1u << button;
            if (down == ((held_ & bit) != 0)) continue;
            if (down && window && !uncover(window, area)) {
                tell("Another window covers that spot on the PC.");
                continue;
            }
            XTestFakeButtonEvent(dpy_, x11ButtonFor(button), down ? True : False, CurrentTime);
            held_ ^= bit;
        }

        if (scrolled && (!window || uncover(window, area))) {
            wheel_[0] += update.wheelY;
            wheel_[1] += update.wheelX;
            // Vertical scroll: positive = up (button 4), negative = down (button 5).
            while (wheel_[0] >= 120) {
                XTestFakeButtonEvent(dpy_, 4, True, CurrentTime);
                XTestFakeButtonEvent(dpy_, 4, False, CurrentTime);
                wheel_[0] -= 120;
            }
            while (wheel_[0] <= -120) {
                XTestFakeButtonEvent(dpy_, 5, True, CurrentTime);
                XTestFakeButtonEvent(dpy_, 5, False, CurrentTime);
                wheel_[0] += 120;
            }
            // Horizontal scroll: positive = right (button 7), negative = left (button 6).
            while (wheel_[1] >= 120) {
                XTestFakeButtonEvent(dpy_, 7, True, CurrentTime);
                XTestFakeButtonEvent(dpy_, 7, False, CurrentTime);
                wheel_[1] -= 120;
            }
            while (wheel_[1] <= -120) {
                XTestFakeButtonEvent(dpy_, 6, True, CurrentTime);
                XTestFakeButtonEvent(dpy_, 6, False, CurrentTime);
                wheel_[1] += 120;
            }
        }
        XFlush(dpy_);
    }

    // Brings the window to the front if something else covers the pointer.
    bool uncover(Window window, const Rect& area) {
        if (pointerOn(dpy_, window, area)) return true;
        // Trying holds up all other input, so what just failed is not repeated for every packet.
        if (Clock::now() - uncoverFailed_ < std::chrono::seconds(1)) return false;
        x11util::raiseWindowToTop(dpy_, window);
        for (int i = 0; i < 15; ++i) {
            std::this_thread::sleep_for(milliseconds(10));
            if (pointerOn(dpy_, window, area)) return true;
        }
        uncoverFailed_ = Clock::now();
        return false;
    }

    void releaseButtons() {
        if (!held_) return;
        for (unsigned button = 0; held_; ++button, held_ >>= 1) {
            if ((held_ & 1) && dpy_ && hasXTest_)
                XTestFakeButtonEvent(dpy_, x11ButtonFor(button), False, CurrentTime);
        }
        if (dpy_ && hasXTest_) XFlush(dpy_);
    }

    void applyPad(const InputProtocol::State& state, bool watching) {
        if (!state.hasPad) return unplug();
        if (!pad_.isOpen() && (!watching || !plug())) return;
        const InputProtocol::Pad wanted = watching ? state.pad : InputProtocol::Pad{};
        if (wanted != sent_) sendPad(wanted);
    }

    bool plug() {
        const auto now = Clock::now();
        if (now - tried_ < std::chrono::seconds(3)) return false;
        tried_ = now;
        std::string error;
        if (!pad_.open(error)) {
            if (!uinputFailedLogged_) {
                uinputFailedLogged_ = true;
                owner_.log_("Remote control: " + error);
            }
            if (!uinputNoticed_) {
                uinputNoticed_ = true;
                tell(error);
            }
            return false;
        }
        sent_ = {};
        pad_.send(sent_);
        owner_.log_("Remote control: " + client_ + " connected a controller");
        return true;
    }

    void sendPad(const InputProtocol::Pad& pad) {
        if (pad_.send(pad)) {
            sent_ = pad;
        } else {
            unplug();
        }
    }

    void unplug() {
        if (!pad_.isOpen()) return;
        pad_.send({});
        pad_.destroy();
        sent_ = {};
        owner_.log_("Remote control: the controller of " + client_ + " is disconnected");
    }

    RemoteInput& owner_;
    const uint64_t id_;
    const std::string client_;
    Display* const dpy_;
    const bool hasXTest_;
    const bool wayland_;
    InputProtocol::Receiver receiver_;
    uint32_t stream_ = 0;
    unsigned held_ = 0;
    bool announced_ = false;
    bool uinputFailedLogged_ = false;
    bool uinputNoticed_ = false;
    int wheel_[2]{};
    int leftX_ = INT_MIN, leftY_ = INT_MIN;
    UInputGamepad pad_;
    InputProtocol::Pad sent_;
    std::string told_;
    Clock::time_point heard_ = Clock::now(), toldAt_{}, tried_{}, uncoverFailed_{};
};

RemoteInput::RemoteInput(Find find, Notice notice, Log log)
    : find_(std::move(find)), notice_(std::move(notice)), log_(std::move(log)),
      worker_([this] { work(); }) {}

RemoteInput::~RemoteInput() { stop(); }

std::string RemoteInput::noticeJson(uint32_t stream, const std::string& message) {
    return "{\"type\":\"input\",\"stream\":" + std::to_string(stream) + ",\"message\":\"" + message + "\"}";
}

void RemoteInput::allow(bool allowed) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        allowed_ = allowed;
        if (!allowed) {
            queue_.clear();
            revoked_ = true;
        }
    }
    wake_.notify_one();
}

void RemoteInput::receive(uint64_t session, const std::string& client, const InputProtocol::State& state) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !allowed_ || queue_.size() >= 256) return;
        queue_.push_back({session, client, state});
    }
    wake_.notify_one();
}

void RemoteInput::end(uint64_t session) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                    [&](const Item& item) { return item.session == session; }), queue_.end());
        ended_.push_back(session);
    }
    wake_.notify_one();
}

void RemoteInput::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void RemoteInput::work() {
    x11util::ScopedDisplay display;
    Display* dpy = display.get();
    int evBase = 0, errBase = 0, major = 0, minor = 0;
    const bool hasXTest = dpy && XTestQueryExtension(dpy, &evBase, &errBase, &major, &minor);

    for (;;) {
        std::deque<Item> items;
        std::vector<uint64_t> ended;
        bool revoked = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            const auto ready = [this] { return stopping_ || revoked_ || !queue_.empty() || !ended_.empty(); };
            if (sessions_.empty()) wake_.wait(lock, ready);
            else wake_.wait_for(lock, milliseconds(100), ready);
            if (stopping_) break;
            items.swap(queue_);
            ended.swap(ended_);
            std::swap(revoked, revoked_);
        }
        if (revoked)
            for (auto& session : sessions_) session.second->suspend();
        for (const uint64_t id : ended) sessions_.erase(id);
        for (const auto& item : items) {
            if (!allowed_ || stopping_) break;
            auto& session = sessions_[item.session];
            if (!session) session = std::make_unique<Session>(*this, item.session, item.client, dpy, hasXTest);
            session->apply(item.state);
        }
        const auto now = Clock::now();
        for (auto it = sessions_.begin(); it != sessions_.end();)
            it = !it->second->check(now) ? sessions_.erase(it) : std::next(it);
    }
    sessions_.clear();
}
