#include "remote_input.h"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

using InputProtocol::Button;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

namespace {

// The client repeats held input every 100 ms, so this much silence means it is gone.
constexpr auto kSilence = milliseconds(600);

std::string escapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out;
}

bool queryWindowBounds(CGWindowID windowId, CGRect& bounds, bool& onscreen) {
    bounds = CGRectZero;
    onscreen = false;
    @autoreleasepool {
        CFArrayRef arr = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, windowId);
        if (!arr) return false;
        bool found = false;
        if (CFArrayGetCount(arr) > 0) {
            NSDictionary* dict = (__bridge NSDictionary*)CFArrayGetValueAtIndex(arr, 0);
            if (dict) {
                NSNumber* on = dict[(__bridge NSString*)kCGWindowIsOnscreen];
                onscreen = on && on.boolValue; // absent for minimized windows
                CFDictionaryRef bd = (__bridge CFDictionaryRef)dict[(__bridge NSString*)kCGWindowBounds];
                if (bd && CGRectMakeWithDictionaryRepresentation(bd, &bounds)) found = true;
            }
        }
        CFRelease(arr);
        return found;
    }
}

// The window an accessibility element is in, or null.
AXUIElementRef copyWindowOf(AXUIElementRef element) {
    CFTypeRef window = nullptr;
    if (AXUIElementCopyAttributeValue(element, kAXWindowAttribute, &window) == kAXErrorSuccess && window) {
        if (CFGetTypeID(window) == AXUIElementGetTypeID()) return static_cast<AXUIElementRef>(window);
        CFRelease(window);
    }
    return nullptr;
}

bool hasText(AXUIElementRef element, CFStringRef attribute, CFStringRef wanted) {
    CFTypeRef value = nullptr;
    if (AXUIElementCopyAttributeValue(element, attribute, &value) != kAXErrorSuccess || !value) return false;
    const bool same = CFEqual(value, wanted);
    CFRelease(value);
    return same;
}

// Asks the system which program a click here would reach. Some overlays let clicks through, and
// only the system knows which.
bool clickReaches(CGPoint at, pid_t ownerPid) {
    AXUIElementRef system = AXUIElementCreateSystemWide(), element = nullptr;
    const AXError error = AXUIElementCopyElementAtPosition(system, float(at.x), float(at.y), &element);
    CFRelease(system);
    if (error != kAXErrorSuccess || !element) return false;
    pid_t pid = 0;
    AXUIElementGetPid(element, &pid);
    if (pid != ownerPid) {
        // Web content may belong to a helper process, but its window does not.
        if (AXUIElementRef window = copyWindowOf(element)) {
            AXUIElementGetPid(window, &pid);
            CFRelease(window);
        }
    }
    CFRelease(element);
    return pid == ownerPid;
}

// Whether the program's own window at this point is a sheet or dialog rather than another document.
bool isDialogAt(CGPoint at, pid_t ownerPid) {
    AXUIElementRef app = AXUIElementCreateApplication(ownerPid), element = nullptr;
    const AXError error = AXUIElementCopyElementAtPosition(app, float(at.x), float(at.y), &element);
    CFRelease(app);
    if (error != kAXErrorSuccess || !element) return false;
    bool dialog = false;
    for (int depth = 0; element && depth < 40; ++depth) {
        if (hasText(element, kAXRoleAttribute, kAXSheetRole)) dialog = true;
        else if (hasText(element, kAXRoleAttribute, kAXWindowRole)) {
            dialog = hasText(element, kAXSubroleAttribute, kAXDialogSubrole) ||
                     hasText(element, kAXSubroleAttribute, kAXSystemDialogSubrole);
        } else {
            CFTypeRef parent = nullptr;
            const bool found = AXUIElementCopyAttributeValue(element, kAXParentAttribute, &parent) == kAXErrorSuccess &&
                               parent && CFGetTypeID(parent) == AXUIElementGetTypeID();
            if (parent && !found) CFRelease(parent);
            CFRelease(element);
            element = found ? static_cast<AXUIElementRef>(const_cast<void*>(parent)) : nullptr;
            continue;
        }
        break;
    }
    if (element) CFRelease(element);
    return dialog;
}

// Whether a click here lands in the window, or in something it opened, such as a menu or sheet.
bool clickLandsIn(CGPoint at, CGWindowID windowId, pid_t ownerPid) {
    @autoreleasepool {
        CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
        if (!list) return false;
        NSArray* windows = CFBridgingRelease(list);
        bool checked = false;
        for (NSDictionary* dict in windows) { // front to back
            const int layer = [dict[(__bridge NSString*)kCGWindowLayer] intValue];
            if (layer >= CGWindowLevelForKey(kCGCursorWindowLevelKey)) continue; // the pointer itself
            NSNumber* alpha = dict[(__bridge NSString*)kCGWindowAlpha];
            if (alpha && alpha.doubleValue < 0.05) continue;
            CGRect r = CGRectZero;
            CFDictionaryRef bounds = (__bridge CFDictionaryRef)dict[(__bridge NSString*)kCGWindowBounds];
            if (!bounds || !CGRectMakeWithDictionaryRepresentation(bounds, &r) || !CGRectContainsPoint(r, at)) continue;
            if ([dict[(__bridge NSString*)kCGWindowNumber] unsignedIntValue] == windowId) return true;
            if ([dict[(__bridge NSString*)kCGWindowOwnerPID] intValue] == ownerPid) {
                if (layer != 0) return true; // its menu
                return isDialogAt(at, ownerPid);
            }
            // Another program's window: normal ones take the click, overlays may let it through.
            if (layer <= 0) return false;
            if (!checked && !clickReaches(at, ownerPid)) return false;
            checked = true;
        }
        return false;
    }
}

CGPoint currentCursorLocation() {
    CGEventRef ev = CGEventCreate(nullptr);
    CGPoint pt = CGPointZero;
    if (ev) {
        pt = CGEventGetLocation(ev);
        CFRelease(ev);
    }
    return pt;
}

void postMouseMove(CGPoint to, int dx, int dy, unsigned heldMask) {
    CGEventType type = kCGEventMouseMoved;
    CGMouseButton button = kCGMouseButtonLeft;
    if (heldMask & (1u << unsigned(Button::Left))) {
        type = kCGEventLeftMouseDragged;
        button = kCGMouseButtonLeft;
    } else if (heldMask & (1u << unsigned(Button::Right))) {
        type = kCGEventRightMouseDragged;
        button = kCGMouseButtonRight;
    } else if (heldMask & (1u << unsigned(Button::Middle))) {
        type = kCGEventOtherMouseDragged;
        button = kCGMouseButtonCenter;
    }
    CGEventRef ev = CGEventCreateMouseEvent(nullptr, type, to, button);
    if (!ev) return;
    if (dx != 0) CGEventSetIntegerValueField(ev, kCGMouseEventDeltaX, dx);
    if (dy != 0) CGEventSetIntegerValueField(ev, kCGMouseEventDeltaY, dy);
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
}

void postMouseButton(CGPoint at, unsigned buttonIndex, bool down, int clickState) {
    CGEventType type = kCGEventLeftMouseDown;
    CGMouseButton button = kCGMouseButtonLeft;
    if (buttonIndex == unsigned(Button::Left)) {
        type = down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp;
        button = kCGMouseButtonLeft;
    } else if (buttonIndex == unsigned(Button::Right)) {
        type = down ? kCGEventRightMouseDown : kCGEventRightMouseUp;
        button = kCGMouseButtonRight;
    } else {
        type = down ? kCGEventOtherMouseDown : kCGEventOtherMouseUp;
        button = kCGMouseButtonCenter;
    }
    CGEventRef ev = CGEventCreateMouseEvent(nullptr, type, at, button);
    if (!ev) return;
    CGEventSetIntegerValueField(ev, kCGMouseEventClickState, clickState);
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
}

void postScroll(int32_t wheelYpx, int32_t wheelXpx) {
    CGEventRef ev = CGEventCreateScrollWheelEvent2(
        nullptr, kCGScrollEventUnitPixel, 2, wheelYpx, wheelXpx, 0);
    if (!ev) return;
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
}

} // namespace

class RemoteInput::Session {
public:
    Session(RemoteInput& owner, uint64_t id, std::string client)
        : owner_(owner), id_(id), client_(std::move(client)) {}

    ~Session() {
        releaseButtons();
    }

    void apply(const InputProtocol::State& state) {
        InputProtocol::Receiver::Update update;
        if (!receiver_.accept(state, update)) return;
        heard_ = Clock::now();
        if (update.restarted) {
            releaseButtons();
            told_.clear();
            padNotified_ = false;
            wheel_[0] = wheel_[1] = 0;
        }
        stream_ = state.stream;

        WindowStreamHost::Target target;
        const bool watching = owner_.find_(id_, state.stream, target);

        if (state.hasPad && !padNotified_) {
            padNotified_ = true;
            tell("Virtual Xbox controllers are not supported on macOS (requires a signed DriverKit driver). Mouse and touchpad control work normally.");
        }

        if (watching) applyMouse(update, target);
        else releaseButtons();
    }

    bool check(Clock::time_point now) {
        if (now - heard_ < kSilence) return true;
        releaseButtons();
        return now - heard_ < std::chrono::minutes(10);
    }

    // Remote control was switched off.
    void suspend() {
        releaseButtons();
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

        if (!AXIsProcessTrusted()) {
            return tell("Grant Accessibility permission to AudioBridge in System Settings > Privacy & Security > Accessibility.");
        }

        CGRect area = CGRectZero;
        if (target.windowId != 0) {
            bool onscreen = false;
            if (!queryWindowBounds(target.windowId, area, onscreen) || !onscreen) {
                return releaseButtons();
            }
        } else if (target.displayId != 0) {
            area = CGDisplayBounds(target.displayId);
        } else {
            return releaseButtons();
        }

        if (area.size.width <= 0 || area.size.height <= 0) return releaseButtons();
        if (!news) return;

        if (!announced_) {
            announced_ = true;
            owner_.log_("Remote control: " + client_ + " is using the mouse");
        }

        // The system takes a moment to report a move that was just posted.
        CGPoint at = hasLeft_ && Clock::now() - posted_ < milliseconds(50) ? left_ : currentCursorLocation();
        if (!CGRectContainsPoint(area, at)) {
            at = hasLeft_ && CGRectContainsPoint(area, left_)
                ? left_
                : CGPointMake(CGRectGetMidX(area), CGRectGetMidY(area));
            postMouseMove(at, 0, 0, held_);
            posted_ = Clock::now();
        }

        if (moved) {
            const double minX = area.origin.x;
            const double maxX = area.origin.x + area.size.width - 1.0;
            const double minY = area.origin.y;
            const double maxY = area.origin.y + area.size.height - 1.0;
            at.x = std::clamp(at.x + double(update.dx), minX, maxX);
            at.y = std::clamp(at.y + double(update.dy), minY, maxY);
            postMouseMove(at, update.dx, update.dy, held_);
            posted_ = Clock::now();
        }
        left_ = at;
        hasLeft_ = true;

        for (size_t i = 0; i < update.count; ++i) {
            const unsigned button = update.changes[i] >> 1;
            const bool down = (update.changes[i] & 1) != 0;
            const unsigned bit = 1u << button;
            if (down == ((held_ & bit) != 0)) continue;

            if (down && !uncover(target, at)) {
                tell("Another window covers that spot on the Mac.");
                continue;
            }

            if (button == unsigned(Button::Left)) {
                const auto now = Clock::now();
                if (down) {
                    const double dist = std::hypot(at.x - lastClickPos_.x, at.y - lastClickPos_.y);
                    if (now - lastClickAt_ <= doubleClick() && dist <= 6.0) {
                        clickCount_ = std::min(clickCount_ + 1, 3);
                    } else {
                        clickCount_ = 1;
                    }
                    lastClickAt_ = now;
                    lastClickPos_ = at;
                }
            }

            postMouseButton(at, button, down, button == unsigned(Button::Left) ? clickCount_ : 1);
            held_ ^= bit;
        }

        if (scrolled && uncover(target, at)) {
            // InputProtocol uses 120 units per wheel notch; convert smoothly to pixel deltas (~30 px/notch).
            wheel_[0] += update.wheelY;
            wheel_[1] += update.wheelX;
            const int32_t dyPx = wheel_[0] / 4;
            const int32_t dxPx = wheel_[1] / 4;
            if (dyPx != 0 || dxPx != 0) {
                // On macOS, horizontal scroll wheel2 positive scrolls left; negate dxPx so positive wheelX scrolls right.
                postScroll(dyPx, -dxPx);
                wheel_[0] -= dyPx * 4;
                wheel_[1] -= dxPx * 4;
            }
        }
    }

    void releaseButtons() {
        if (!held_) return;
        const CGPoint at = hasLeft_ ? left_ : currentCursorLocation();
        for (unsigned button = 0; held_; ++button, held_ >>= 1) {
            if (held_ & 1) postMouseButton(at, button, false, button == unsigned(Button::Left) ? clickCount_ : 1);
        }
    }

    // Brings the window to the front if something else covers the pointer.
    bool uncover(const WindowStreamHost::Target& target, CGPoint at) {
        if (!target.windowId || clickLandsIn(at, target.windowId, target.ownerPid)) return true;
        // Trying holds up all other input, so what just failed is not repeated for every packet.
        if (Clock::now() - uncoverFailed_ < std::chrono::seconds(1)) return false;
        WindowStreamHost::raise(target.windowId, target.ownerPid);
        for (int i = 0; i < 15; ++i) {
            std::this_thread::sleep_for(milliseconds(10));
            if (clickLandsIn(at, target.windowId, target.ownerPid)) return true;
        }
        uncoverFailed_ = Clock::now();
        return false;
    }

    static Clock::duration doubleClick() {
        return std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(NSEvent.doubleClickInterval));
    }

    RemoteInput& owner_;
    const uint64_t id_;
    const std::string client_;
    InputProtocol::Receiver receiver_;
    uint32_t stream_ = 0;
    unsigned held_ = 0;
    bool announced_ = false;
    bool padNotified_ = false;
    bool hasLeft_ = false;
    int wheel_[2]{};
    CGPoint left_ = CGPointZero;
    CGPoint lastClickPos_ = CGPointZero;
    Clock::time_point lastClickAt_{};
    int clickCount_ = 1;
    std::string told_;
    Clock::time_point heard_ = Clock::now(), toldAt_{}, posted_{}, uncoverFailed_{};
};

RemoteInput::RemoteInput(Find find, Notice notice, Log log)
    : find_(std::move(find)), notice_(std::move(notice)), log_(std::move(log)),
      worker_([this] { work(); }) {}

RemoteInput::~RemoteInput() {
    stop();
}

std::string RemoteInput::noticeJson(uint32_t stream, const std::string& message) {
    return "{\"type\":\"input\",\"stream\":" + std::to_string(stream) + ",\"message\":\"" + escapeJson(message) + "\"}";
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
    // Set on the system-wide element, this applies to all accessibility calls of this process.
    // A program that hangs must not hold up the input for seconds.
    AXUIElementRef system = AXUIElementCreateSystemWide();
    AXUIElementSetMessagingTimeout(system, 0.25f);
    CFRelease(system);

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
            if (!session) session = std::make_unique<Session>(*this, item.session, item.client);
            session->apply(item.state);
        }
        const auto now = Clock::now();
        for (auto it = sessions_.begin(); it != sessions_.end();)
            it = !it->second->check(now) ? sessions_.erase(it) : std::next(it);
    }
    sessions_.clear();
}
