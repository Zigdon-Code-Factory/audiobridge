#include "window_stream.h"
#include "h264_encoder.h"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <set>
#include <strings.h>
#include <unistd.h>

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using VideoProtocol::Quality;
using VideoProtocol::SourceKind;

// ASCII-only JSON text, escaping non-ASCII UTF-8 as \uXXXX (including surrogate pairs).
std::string jsonText(const std::string& utf8, size_t maxCodePoints) {
    std::string out;
    out.reserve(utf8.size() + 16);
    size_t i = 0, cpCount = 0;
    while (i < utf8.size() && cpCount < maxCodePoints) {
        const uint8_t b0 = uint8_t(utf8[i]);
        uint32_t cp = 0;
        if (b0 < 0x80) {
            cp = b0;
            i += 1;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            cp = ((b0 & 0x1F) << 6) | (uint8_t(utf8[i + 1]) & 0x3F);
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            cp = ((b0 & 0x0F) << 12) | ((uint8_t(utf8[i + 1]) & 0x3F) << 6) | (uint8_t(utf8[i + 2]) & 0x3F);
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            cp = ((b0 & 0x07) << 18) | ((uint8_t(utf8[i + 1]) & 0x3F) << 12) |
                 ((uint8_t(utf8[i + 2]) & 0x3F) << 6) | (uint8_t(utf8[i + 3]) & 0x3F);
            i += 4;
        } else {
            ++i;
            continue;
        }
        ++cpCount;
        if (cp == '"' || cp == '\\') {
            out += '\\';
            out += char(cp);
        } else if (cp >= 0x20 && cp < 0x7f) {
            out += char(cp);
        } else if (cp <= 0xFFFF) {
            char escaped[8];
            snprintf(escaped, sizeof(escaped), "\\u%04x", unsigned(cp));
            out += escaped;
        } else {
            cp -= 0x10000;
            uint32_t high = 0xD800 + (cp >> 10);
            uint32_t low = 0xDC00 + (cp & 0x3FF);
            char escaped[16];
            snprintf(escaped, sizeof(escaped), "\\u%04x\\u%04x", unsigned(high), unsigned(low));
            out += escaped;
        }
    }
    return out;
}

std::string stateJson(uint32_t stream, const char* state, const std::string& message) {
    return "{\"type\":\"state\",\"stream\":" + std::to_string(stream) + ",\"state\":\"" + state +
           "\",\"message\":\"" + jsonText(message, 240) + "\"}";
}

std::vector<CGDirectDisplayID> activeDisplays() {
    uint32_t count = 0;
    CGDirectDisplayID ids[32]{};
    if (CGGetActiveDisplayList(32, ids, &count) != kCGErrorSuccess || count == 0) return {};
    return std::vector<CGDirectDisplayID>(ids, ids + count);
}

// Null for text that cannot be converted, which std::string cannot take.
std::string utf8(NSString* text) {
    const char* bytes = text.UTF8String;
    return bytes ? bytes : "";
}

double displayBackingScale(CGDirectDisplayID displayId) {
    CGRect bounds = CGDisplayBounds(displayId);
    if (bounds.size.width <= 0) return 1.0;
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(displayId);
    if (!mode) return 1.0;
    double scale = double(CGDisplayModeGetPixelWidth(mode)) / bounds.size.width;
    CGDisplayModeRelease(mode);
    return std::clamp(scale, 1.0, 3.0);
}

CGDirectDisplayID displayForRect(CGRect rect) {
    const auto displays = activeDisplays();
    if (displays.empty()) return CGMainDisplayID();
    CGPoint center = CGPointMake(CGRectGetMidX(rect), CGRectGetMidY(rect));
    CGDirectDisplayID best = displays[0];
    double bestArea = -1.0;
    for (CGDirectDisplayID d : displays) {
        CGRect db = CGDisplayBounds(d);
        if (CGRectContainsPoint(db, center)) return d;
        CGRect inter = CGRectIntersection(db, rect);
        if (!CGRectIsNull(inter)) {
            double area = inter.size.width * inter.size.height;
            if (area > bestArea) {
                bestArea = area;
                best = d;
            }
        }
    }
    return best;
}

struct WindowInfo {
    bool exists = false;
    bool onscreen = false;
    CGWindowID windowId = 0;
    pid_t ownerPid = 0;
    std::string app;
    std::string title;
    CGRect bounds = CGRectZero;
    int layer = 0;
    double alpha = 1.0;
    // The kind of window that sources() lists: not a menu, a tooltip or an invisible helper.
    bool watchable() const {
        return exists && layer == 0 && alpha > 0.0 && bounds.size.width >= 64.0 && bounds.size.height >= 64.0;
    }
};

WindowInfo queryWindowInfo(CGWindowID windowId) {
    WindowInfo info;
    @autoreleasepool {
        CFArrayRef arr = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, windowId);
        if (!arr) return info;
        if (CFArrayGetCount(arr) > 0) {
            NSDictionary* dict = (__bridge NSDictionary*)CFArrayGetValueAtIndex(arr, 0);
            if (dict) {
                info.exists = true;
                info.windowId = windowId;
                NSNumber* pidNum = dict[(__bridge NSString*)kCGWindowOwnerPID];
                if (pidNum) info.ownerPid = pidNum.intValue;
                NSNumber* onscreenNum = dict[(__bridge NSString*)kCGWindowIsOnscreen];
                info.onscreen = onscreenNum && onscreenNum.boolValue; // absent for minimized windows
                info.layer = [dict[(__bridge NSString*)kCGWindowLayer] intValue];
                NSNumber* alphaNum = dict[(__bridge NSString*)kCGWindowAlpha];
                if (alphaNum) info.alpha = alphaNum.doubleValue;
                NSString* owner = dict[(__bridge NSString*)kCGWindowOwnerName];
                NSString* name = dict[(__bridge NSString*)kCGWindowName];
                if (owner) info.app = utf8(owner);
                if (name) info.title = utf8(name);
                CFDictionaryRef boundsDict = (__bridge CFDictionaryRef)dict[(__bridge NSString*)kCGWindowBounds];
                if (boundsDict) CGRectMakeWithDictionaryRepresentation(boundsDict, &info.bounds);
            }
        }
        CFRelease(arr);
    }
    return info;
}

// Public-API Accessibility helper: finds the AXUIElement matching `windowId` by bounds/title.
AXUIElementRef findAXWindow(CGWindowID windowId, pid_t ownerPid) {
    if (!AXIsProcessTrusted() || ownerPid <= 0) return nullptr;
    WindowInfo cg = queryWindowInfo(windowId);
    if (!cg.exists) return nullptr;

    AXUIElementRef app = AXUIElementCreateApplication(ownerPid);
    if (!app) return nullptr;

    CFTypeRef windowsVal = nullptr;
    AXError err = AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &windowsVal);
    CFRelease(app);
    if (err != kAXErrorSuccess || !windowsVal || CFGetTypeID(windowsVal) != CFArrayGetTypeID()) {
        if (windowsVal) CFRelease(windowsVal);
        return nullptr;
    }

    CFArrayRef windows = static_cast<CFArrayRef>(windowsVal);
    CFIndex count = CFArrayGetCount(windows);
    AXUIElementRef best = nullptr;
    int bestScore = -1;

    for (CFIndex i = 0; i < count; ++i) {
        AXUIElementRef candidate = static_cast<AXUIElementRef>(const_cast<void*>(CFArrayGetValueAtIndex(windows, i)));
        if (!candidate) continue;

        int score = 0;
        if (count == 1) score += 10;

        CGPoint pos = CGPointZero;
        CGSize sz = CGSizeZero;
        bool hasPos = false, hasSize = false;
        CFTypeRef val = nullptr;
        if (AXUIElementCopyAttributeValue(candidate, kAXPositionAttribute, &val) == kAXErrorSuccess && val) {
            if (CFGetTypeID(val) == AXValueGetTypeID())
                hasPos = AXValueGetValue(static_cast<AXValueRef>(val), kAXValueTypeCGPoint, &pos);
            CFRelease(val);
        }
        val = nullptr;
        if (AXUIElementCopyAttributeValue(candidate, kAXSizeAttribute, &val) == kAXErrorSuccess && val) {
            if (CFGetTypeID(val) == AXValueGetTypeID())
                hasSize = AXValueGetValue(static_cast<AXValueRef>(val), kAXValueTypeCGSize, &sz);
            CFRelease(val);
        }
        if (cg.exists && hasPos && hasSize) {
            double diff = std::abs(pos.x - cg.bounds.origin.x) + std::abs(pos.y - cg.bounds.origin.y) +
                          std::abs(sz.width - cg.bounds.size.width) + std::abs(sz.height - cg.bounds.size.height);
            if (diff < 8.0) score += 100;
            else if (std::abs(sz.width - cg.bounds.size.width) + std::abs(sz.height - cg.bounds.size.height) < 8.0)
                score += 40;
        }
        val = nullptr;
        if (!cg.title.empty() && AXUIElementCopyAttributeValue(candidate, kAXTitleAttribute, &val) == kAXErrorSuccess && val) {
            if (CFGetTypeID(val) == CFStringGetTypeID()) {
                NSString* axTitle = (__bridge NSString*)val;
                if (axTitle && cg.title == utf8(axTitle)) score += 60;
            }
            CFRelease(val);
        }

        if (score > bestScore) {
            bestScore = score;
            best = candidate;
        }
    }

    // Rather none than another window of the same program.
    if (bestScore < 40) best = nullptr;
    if (best) CFRetain(best);
    CFRelease(windows);
    return best;
}

bool axIsMinimized(AXUIElementRef axWin) {
    if (!axWin) return false;
    CFTypeRef val = nullptr;
    bool minimized = false;
    if (AXUIElementCopyAttributeValue(axWin, kAXMinimizedAttribute, &val) == kAXErrorSuccess && val) {
        if (CFGetTypeID(val) == CFBooleanGetTypeID()) minimized = CFBooleanGetValue(static_cast<CFBooleanRef>(val));
        CFRelease(val);
    }
    return minimized;
}

bool axGetRect(AXUIElementRef axWin, CGRect& out) {
    if (!axWin) return false;
    CGPoint pos = CGPointZero;
    CGSize sz = CGSizeZero;
    bool hasPos = false, hasSize = false;
    CFTypeRef val = nullptr;
    if (AXUIElementCopyAttributeValue(axWin, kAXPositionAttribute, &val) == kAXErrorSuccess && val) {
        if (CFGetTypeID(val) == AXValueGetTypeID())
            hasPos = AXValueGetValue(static_cast<AXValueRef>(val), kAXValueTypeCGPoint, &pos);
        CFRelease(val);
    }
    val = nullptr;
    if (AXUIElementCopyAttributeValue(axWin, kAXSizeAttribute, &val) == kAXErrorSuccess && val) {
        if (CFGetTypeID(val) == AXValueGetTypeID())
            hasSize = AXValueGetValue(static_cast<AXValueRef>(val), kAXValueTypeCGSize, &sz);
        CFRelease(val);
    }
    if (!hasPos || !hasSize) return false;
    out = CGRectMake(pos.x, pos.y, sz.width, sz.height);
    return true;
}

void axSetPosition(AXUIElementRef axWin, CGPoint pos) {
    if (!axWin) return;
    AXValueRef val = AXValueCreate(kAXValueTypeCGPoint, &pos);
    if (!val) return;
    AXUIElementSetAttributeValue(axWin, kAXPositionAttribute, val);
    CFRelease(val);
}

void axSetSize(AXUIElementRef axWin, CGSize sz) {
    if (!axWin) return;
    AXValueRef val = AXValueCreate(kAXValueTypeCGSize, &sz);
    if (!val) return;
    AXUIElementSetAttributeValue(axWin, kAXSizeAttribute, val);
    CFRelease(val);
}

void raiseMacWindow(CGWindowID windowId, pid_t ownerPid) {
    @autoreleasepool {
        if (AXIsProcessTrusted()) {
            AXUIElementRef axWin = findAXWindow(windowId, ownerPid);
            if (axWin) {
                if (axIsMinimized(axWin)) {
                    AXUIElementSetAttributeValue(axWin, kAXMinimizedAttribute, kCFBooleanFalse);
                }
                AXUIElementPerformAction(axWin, kAXRaiseAction);
                CFRelease(axWin);
            }
        }
        if (ownerPid > 0) {
            if (AXIsProcessTrusted()) {
                // Newer systems ignore a request to activate that comes from the background.
                AXUIElementRef axApp = AXUIElementCreateApplication(ownerPid);
                AXUIElementSetAttributeValue(axApp, kAXFrontmostAttribute, kCFBooleanTrue);
                CFRelease(axApp);
            }
            NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:ownerPid];
            if (app) {
                [app unhide];
                if (@available(macOS 14.0, *)) {
                    [app activateWithOptions:0];
                } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                    [app activateWithOptions:NSApplicationActivateIgnoringOtherApps];
#pragma clang diagnostic pop
                }
            }
        }
    }
}

bool isWindowCovered(CGWindowID windowId, CGRect bounds) {
    if (bounds.size.width <= 0 || bounds.size.height <= 0) return false;
    @autoreleasepool {
        CFArrayRef above = CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenAboveWindow | kCGWindowListExcludeDesktopElements, windowId);
        if (!above) return false;
        // Sample 5 points (center + 4 inner corners) to check if all are covered by layer-0 windows above.
        CGPoint samples[5] = {
            CGPointMake(CGRectGetMidX(bounds), CGRectGetMidY(bounds)),
            CGPointMake(bounds.origin.x + bounds.size.width * 0.2, bounds.origin.y + bounds.size.height * 0.2),
            CGPointMake(bounds.origin.x + bounds.size.width * 0.8, bounds.origin.y + bounds.size.height * 0.2),
            CGPointMake(bounds.origin.x + bounds.size.width * 0.2, bounds.origin.y + bounds.size.height * 0.8),
            CGPointMake(bounds.origin.x + bounds.size.width * 0.8, bounds.origin.y + bounds.size.height * 0.8),
        };
        bool covered[5]{};
        CFIndex count = CFArrayGetCount(above);
        for (CFIndex i = 0; i < count; ++i) {
            NSDictionary* dict = (__bridge NSDictionary*)CFArrayGetValueAtIndex(above, i);
            if (!dict) continue;
            NSNumber* layer = dict[(__bridge NSString*)kCGWindowLayer];
            if (!layer || layer.intValue != 0) continue;
            NSNumber* alpha = dict[(__bridge NSString*)kCGWindowAlpha];
            if (alpha && alpha.doubleValue < 0.05) continue;
            CGRect r = CGRectZero;
            CFDictionaryRef bd = (__bridge CFDictionaryRef)dict[(__bridge NSString*)kCGWindowBounds];
            if (!bd || !CGRectMakeWithDictionaryRepresentation(bd, &r)) continue;
            for (int p = 0; p < 5; ++p) {
                if (!covered[p] && CGRectContainsPoint(r, samples[p])) covered[p] = true;
            }
        }
        CFRelease(above);
        return covered[0] && covered[1] && covered[2] && covered[3] && covered[4];
    }
}

// Holds a watched window visible (and optionally moved to a chosen display) via Accessibility.
// Gracefully no-ops if Accessibility permission has not been granted.
class WindowKeeper {
public:
    ~WindowKeeper() { release(); }

    void hold(CGWindowID windowId, pid_t ownerPid, unsigned keep) {
        if (windowId == windowId_ && keep == keep_) return;
        waiting_ = 0;
        if (windowId != windowId_ || !keep) release();
        if (!windowId || !keep || !AXIsProcessTrusted()) return;

        if (!windowId_) {
            {
                std::lock_guard<std::mutex> lock(mutex());
                if (!held().insert(windowId).second) {
                    // The other viewer holds it. Take over once that one leaves.
                    waiting_ = windowId;
                    waitingPid_ = ownerPid;
                    waitingKeep_ = keep;
                    return;
                }
            }
            windowId_ = windowId;
            ownerPid_ = ownerPid;
            WindowInfo info = queryWindowInfo(windowId);
            from_ = info.bounds;
            home_ = displayForRect(from_);
            moved_ = 0;
            // Kept, because two windows of one program may later look the same.
            element_ = findAXWindow(windowId_, ownerPid_);
        }
        keep_ = keep;

        AXUIElementRef axWin = element_;
        if (!axWin) return;

        const auto displays = activeDisplays();
        const CGDirectDisplayID wanted = (keep >= 2 && keep - 2 < displays.size()) ? displays[keep - 2] : home_;
        if (wanted == home_) {
            if (moved_) {
                axSetPosition(axWin, from_.origin);
                axSetSize(axWin, from_.size);
                moved_ = 0;
            }
        } else {
            CGRect target = CGDisplayBounds(wanted);
            // Leave room for the macOS menu bar (~28pt) at the top.
            const double topInset = 28.0;
            const double availW = std::max(100.0, target.size.width);
            const double availH = std::max(100.0, target.size.height - topInset);
            const double w = std::min(from_.size.width, availW);
            const double h = std::min(from_.size.height, availH);
            const CGPoint dest = CGPointMake(
                std::round(target.origin.x + (availW - w) * 0.5),
                std::round(target.origin.y + topInset + (availH - h) * 0.5));
            axSetPosition(axWin, dest);
            if (w < from_.size.width || h < from_.size.height) {
                axSetSize(axWin, CGSizeMake(w, h));
            }
            moved_ = wanted;
        }
        if (axIsMinimized(axWin)) {
            AXUIElementSetAttributeValue(axWin, kAXMinimizedAttribute, kCFBooleanFalse);
        }
        AXUIElementPerformAction(axWin, kAXRaiseAction);
    }

    void check() {
        if (waiting_ && Clock::now() - checked_ >= milliseconds(300)) {
            checked_ = Clock::now();
            hold(waiting_, waitingPid_, waitingKeep_);
        }
        if (!windowId_ || !keep_ || !AXIsProcessTrusted()) return;
        const auto now = Clock::now();
        if (now - checked_ < milliseconds(300)) return;
        checked_ = now;

        if (!element_) element_ = findAXWindow(windowId_, ownerPid_);
        AXUIElementRef axWin = element_;
        if (!axWin) return;
        if (axIsMinimized(axWin)) {
            AXUIElementSetAttributeValue(axWin, kAXMinimizedAttribute, kCFBooleanFalse);
            AXUIElementPerformAction(axWin, kAXRaiseAction);
        } else {
            WindowInfo info = queryWindowInfo(windowId_);
            if (info.exists && isWindowCovered(windowId_, info.bounds)) {
                AXUIElementPerformAction(axWin, kAXRaiseAction);
            }
        }
    }

    void release() {
        waiting_ = 0;
        if (!windowId_) return;
        if (moved_ && AXIsProcessTrusted()) {
            AXUIElementRef axWin = element_;
            if (axWin) {
                CGRect cur = CGRectZero;
                if (!axIsMinimized(axWin) && axGetRect(axWin, cur) && displayForRect(cur) == moved_) {
                    axSetPosition(axWin, from_.origin);
                    axSetSize(axWin, from_.size);
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex());
            held().erase(windowId_);
        }
        if (element_) CFRelease(element_);
        element_ = nullptr;
        windowId_ = 0;
        ownerPid_ = 0;
        keep_ = 0;
        moved_ = 0;
    }

private:
    static std::mutex& mutex() { static std::mutex value; return value; }
    static std::set<CGWindowID>& held() { static std::set<CGWindowID> value; return value; }

    AXUIElementRef element_ = nullptr;
    CGWindowID waiting_ = 0; // held by the other viewer
    pid_t waitingPid_ = 0;
    unsigned waitingKeep_ = 0;
    CGWindowID windowId_ = 0;
    pid_t ownerPid_ = 0;
    unsigned keep_ = 0;
    CGDirectDisplayID home_ = 0;
    CGDirectDisplayID moved_ = 0;
    CGRect from_ = CGRectZero;
    Clock::time_point checked_{};
};

struct Profile {
    unsigned width, height, fps, bitrate;
};

Profile baseProfile(Quality quality) {
    switch (quality) {
    case Quality::DataSaver: return {1280, 720, 30, 3000000};
    case Quality::High:      return {1920, 1088, 60, 14000000};
    default:                 return {1280, 720, 60, 7000000};
    }
}

Profile profile(const VideoProtocol::Request& request) {
    Profile result = baseProfile(request.quality);
    if (request.fps) {
        result.bitrate = result.bitrate / 2 + result.bitrate / 2 * request.fps / result.fps;
        result.fps = request.fps;
    }
    return result;
}

std::pair<unsigned, unsigned> encodedSize(unsigned physW, unsigned physH, const Profile& limits) {
    double boxW = limits.width, boxH = limits.height;
    if (physH > physW) std::swap(boxW, boxH);
    const double scale = std::min({1.0, boxW / double(std::max(1u, physW)), boxH / double(std::max(1u, physH))});
    const auto align = [scale](unsigned v) -> unsigned {
        return unsigned(std::max(160.0, std::round(double(v) * scale / 16.0) * 16.0));
    };
    return {align(physW), align(physH)};
}

} // namespace

// Objective-C ScreenCaptureKit stream output & delegate helper.
API_AVAILABLE(macos(12.3))
@interface ABStreamDelegate : NSObject <SCStreamOutput, SCStreamDelegate> {
@public
    std::function<void(CVPixelBufferRef)> onFrame;
    std::function<void(std::string)> onStop;
    std::mutex cbMutex;
    bool active;
}
- (void)invalidate;
@end

API_AVAILABLE(macos(12.3))
@implementation ABStreamDelegate

- (instancetype)init {
    self = [super init];
    if (self) active = true;
    return self;
}

- (void)invalidate {
    std::lock_guard<std::mutex> lock(cbMutex);
    active = false;
    onFrame = nullptr;
    onStop = nullptr;
}

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
    (void)stream;
    if (type != SCStreamOutputTypeScreen || !sampleBuffer || !CMSampleBufferIsValid(sampleBuffer)) return;

    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, false);
    if (attachments && CFArrayGetCount(attachments) > 0) {
        CFDictionaryRef dict = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(attachments, 0));
        if (dict) {
            CFNumberRef statusNum = static_cast<CFNumberRef>(
                CFDictionaryGetValue(dict, (__bridge CFStringRef)SCStreamFrameInfoStatus));
            if (statusNum) {
                NSInteger status = 0;
                CFNumberGetValue(statusNum, kCFNumberNSIntegerType, &status);
                if (status != SCFrameStatusComplete) return;
            }
        }
    }

    CVImageBufferRef imageBuffer = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!imageBuffer) return;

    // Under the lock, so that after invalidate() no call is still on its way into the viewer.
    std::lock_guard<std::mutex> lock(cbMutex);
    if (active && onFrame) onFrame(imageBuffer);
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
    (void)stream;
    std::string reason = error && error.localizedDescription ? utf8(error.localizedDescription) : "";
    std::lock_guard<std::mutex> lock(cbMutex);
    if (active && onStop) onStop(std::move(reason));
}

@end

class WindowStreamHost::Viewer {
public:
    Viewer(uint64_t session, std::string client, const Send& send, const Log& log, Targets& targets)
        : session_(session), client_(std::move(client)), send_(send), log_(log), targets_(targets),
          thread_([this] { run(); }) {}

    ~Viewer() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

    bool start(const VideoProtocol::Request& request) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (finished_) return false;
            pending_ = std::make_unique<VideoProtocol::Request>(request);
        }
        wake_.notify_all();
        return true;
    }

    void keyframe(uint32_t stream) {
        keyStream_.store(stream);
        wake_.notify_all();
    }

    void raise(uint32_t stream) {
        raiseStream_.store(stream);
        wake_.notify_all();
    }

    void repeat() {
        repeat_.store(true);
        wake_.notify_all();
    }

    bool finished() const { return finished_.load(); }

private:
    void state(const char* name, const std::string& message = {}) {
        state_ = name;
        message_ = message;
        lastState_ = Clock::now();
        const auto json = stateJson(request_.stream, name, message);
        if (!send_(session_, VideoProtocol::controlType, reinterpret_cast<const uint8_t*>(json.data()), json.size()))
            gone_ = true;
    }

    void run() {
        @autoreleasepool {
            for (;;) {
                loop();
                {
                    // Before the cleanup, so that a new request meanwhile creates a new viewer.
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (!pending_ || stopping_) finished_ = true;
                }
                if (finished_) break;
                closeCapture();
                encoder_.close();
                gone_ = false;
                failures_ = 0;
            }
            closeCapture();
            keeper_.release();
            encoder_.close();
        }
    }

    void loop() {
        auto nextDue = Clock::now();
        constexpr auto early = std::chrono::microseconds(2000);
        // Repeating a still picture refines it and lets the client detect a lost last frame.
        constexpr auto stillInterval = milliseconds(250);

        while (!gone_) {
            std::unique_ptr<VideoProtocol::Request> next;
            CVPixelBufferRef incoming = nullptr;
            bool stopNow = false, captureStopped = false;
            std::string stopReason;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                const auto now = Clock::now();
                // A picture that came early waits until it is due.
                const bool hasIncoming = incomingBuffer_ || (capturing_ && fresh_);
                const bool asked = request_.stream && (keyStream_.load() == request_.stream ||
                                                       raiseStream_.load() == request_.stream);
                const auto waitUntil = hasIncoming
                    ? (nextDue - early)
                    : (now + milliseconds(100));
                if (!stopping_ && !pending_ && !captureStopped_ &&
                    !asked && !(hasIncoming && now >= nextDue - early)) {
                    wake_.wait_until(lock, waitUntil);
                }
                stopNow = stopping_;
                captureStopped = captureStopped_;
                stopReason = stopReason_;
                next.swap(pending_);
                if (incomingBuffer_) {
                    incoming = incomingBuffer_;
                    incomingBuffer_ = nullptr;
                    captured_ = incomingTime_;
                }
            }
            if (stopNow) {
                if (incoming) CVPixelBufferRelease(incoming);
                return;
            }
            if (next) {
                if (incoming) {
                    CVPixelBufferRelease(incoming);
                    incoming = nullptr;
                }
                open(*next);
            }
            if (!capturing_) {
                if (incoming) CVPixelBufferRelease(incoming);
                if (ended()) return;
                continue;
            }

            if (incoming) {
                if (latestBuffer_) CVPixelBufferRelease(latestBuffer_);
                latestBuffer_ = incoming;
                fresh_ = true;
                lastCapture_ = Clock::now();
            }

            const auto now = Clock::now();
            if (captureStopped && !next) {
                closeCapture();
                state("ended", stopReason.empty() ? "That window was closed." : stopReason);
                continue;
            }

            if (windowId_) {
                if (now - boundsChecked_ >= milliseconds(150)) {
                    boundsChecked_ = now;
                    WindowInfo info = queryWindowInfo(windowId_);
                    if (!info.exists) {
                        closeCapture();
                        state("ended", "That window was closed.");
                        continue;
                    }
                    const unsigned newW = unsigned(std::max(1.0, std::round(info.bounds.size.width)));
                    const unsigned newH = unsigned(std::max(1.0, std::round(info.bounds.size.height)));
                    if (newW != sourceW_ || newH != sourceH_) {
                        sourceW_ = newW;
                        sourceH_ = newH;
                        backingScale_ = displayBackingScale(displayForRect(info.bounds));
                        resized_ = now;
                        needsReconfig_ = true;
                    }
                }
                if (needsReconfig_ && now - resized_ >= milliseconds(300)) {
                    needsReconfig_ = false;
                    reconfigureStream();
                }
            }

            if (raiseStream_.exchange(0) == request_.stream && windowId_) {
                raiseMacWindow(windowId_, ownerPid_);
                lastCapture_ = now;
                covered_ = false;
            }

            keeper_.check();
            updateState(now);

            if (keyStream_.exchange(0) == request_.stream && !key_) {
                key_ = true;
                if (now - opened_ > std::chrono::seconds(2) && now - adapted_ > std::chrono::seconds(1))
                    adaptBitrate(bitrate_ * 7 / 10, now);
            } else if (bitrate_ < limits_.bitrate && now - adapted_ > std::chrono::seconds(8)) {
                adaptBitrate(bitrate_ * 5 / 4, now);
            }

            const bool idle = now - lastEncode_ >= stillInterval;
            if (!latestBuffer_ || !(key_ || idle || (fresh_ && now >= nextDue - early))) continue;
            if (fresh_) {
                nextDue = std::max(nextDue, now - early) + std::chrono::microseconds(1000000 / limits_.fps);
            }
            if (!encodeLatest()) return;
        }
    }

    bool ended() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_ || !request_.stream) return false; // the first request is on its way
        finished_ = true;
        return true;
    }

    void updateState(Clock::time_point now) {
        const char* next = "streaming";
        const char* message = "";
        if (windowId_) {
            WindowInfo info = queryWindowInfo(windowId_);
            if (info.exists && !info.onscreen) {
                next = "minimized";
                message = "The window is minimized or on another Space on the Mac.";
            } else if (info.exists && now - lastCapture_ > std::chrono::seconds(2)) {
                if (now - coverChecked_ > std::chrono::seconds(1)) {
                    coverChecked_ = now;
                    covered_ = isWindowCovered(windowId_, info.bounds);
                }
                if (covered_) {
                    next = "covered";
                    message = "Other windows cover this one on the Mac.";
                }
            }
        }
        if (state_ != next || repeat_.exchange(false) || now - lastState_ > std::chrono::seconds(2))
            state(next, message);
    }

    void adaptBitrate(unsigned bitrate, Clock::time_point now) {
        bitrate = std::min(limits_.bitrate, std::max(1500000u, bitrate));
        adapted_ = now;
        if (bitrate == bitrate_) return;
        bitrate_ = bitrate;
        encoder_.setBitrate(bitrate_);
    }

    void open(const VideoProtocol::Request& request) {
        closeCapture();
        if (request.kind != request_.kind || request.source != request_.source) keeper_.release();
        const bool qualityChanged = !encoder_.isOpen() || request.quality != request_.quality ||
                                    request.fps != request_.fps;
        request_ = request;
        limits_ = profile(request);
        bitrate_ = limits_.bitrate;
        if (qualityChanged || !encoder_.idle()) encoder_.close();
        else encoder_.setBitrate(bitrate_);

        if (!CGPreflightScreenCaptureAccess()) {
            static std::atomic<bool> requestedOnce{false};
            if (!requestedOnce.exchange(true)) CGRequestScreenCaptureAccess();
            state("error",
                  "Grant Screen Recording permission to AudioBridge in System Settings > Privacy & Security > Screen Recording.");
            return;
        }

        if (@available(macOS 12.3, *)) {
            openScreenCaptureKit(request);
        } else {
            state("error", "Window streaming requires macOS 12.3 or newer.");
        }
    }

    API_AVAILABLE(macos(12.3))
    SCStreamConfiguration* makeConfig() const {
        SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
        config.width = encodedW_;
        config.height = encodedH_;
        config.minimumFrameInterval = CMTimeMake(1, static_cast<int32_t>(limits_.fps));
        config.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        config.queueDepth = 3;
        config.showsCursor = YES;
        config.scalesToFit = YES;
        if (@available(macOS 13.0, *)) config.capturesAudio = NO;
        // The encoded size is rounded; the client stretches the picture back, bars would show.
        if (@available(macOS 14.0, *)) config.preservesAspectRatio = NO;
        return config;
    }

    API_AVAILABLE(macos(12.3))
    void openScreenCaptureKit(const VideoProtocol::Request& request) {
        // Fetch shareable content synchronously on this worker thread.
        __block SCShareableContent* content = nil;
        __block NSError* fetchError = nil;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [SCShareableContent getShareableContentExcludingDesktopWindows:YES
                                                   onScreenWindowsOnly:NO
                                                     completionHandler:^(SCShareableContent* c, NSError* err) {
            content = c;
            fetchError = err;
            dispatch_semaphore_signal(sem);
        }];
        if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC)) != 0 || !content) {
            std::string msg = "Could not query macOS windows for capture.";
            if (fetchError && fetchError.localizedDescription) msg = utf8(fetchError.localizedDescription);
            log_("Window video: " + msg);
            state("error", msg);
            return;
        }

        SCContentFilter* filter = nil;
        std::string label = "display";
        CGWindowID winId = 0;
        CGDirectDisplayID dispId = 0;
        pid_t ownerPid = 0;

        if (request.kind == SourceKind::Window) {
            SCWindow* matched = nil;
            for (SCWindow* w in content.windows) {
                if (w.windowID == request.source && queryWindowInfo(w.windowID).watchable()) {
                    matched = w;
                    break;
                }
            }
            if (!matched) {
                state("ended", "That window is no longer available.");
                return;
            }
            winId = matched.windowID;
            ownerPid = matched.owningApplication ? matched.owningApplication.processID : 0;
            if (matched.owningApplication && matched.owningApplication.applicationName)
                label = utf8(matched.owningApplication.applicationName);

            WindowInfo cg = queryWindowInfo(winId);
            if (cg.exists && !cg.onscreen) {
                raiseMacWindow(winId, ownerPid);
                std::this_thread::sleep_for(milliseconds(120));
                cg = queryWindowInfo(winId);
            }
            CGRect b = cg.exists && cg.bounds.size.width > 0 ? cg.bounds : matched.frame;
            sourceW_ = unsigned(std::max(1.0, std::round(b.size.width)));
            sourceH_ = unsigned(std::max(1.0, std::round(b.size.height)));
            backingScale_ = displayBackingScale(displayForRect(b));

            filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:matched];
            keeper_.hold(winId, ownerPid, request.keep);
        } else {
            const auto displays = activeDisplays();
            if (request.source >= displays.size()) {
                state("ended", "That display is no longer available.");
                return;
            }
            dispId = displays[request.source];
            SCDisplay* matched = nil;
            for (SCDisplay* d in content.displays) {
                if (d.displayID == dispId) {
                    matched = d;
                    break;
                }
            }
            if (!matched) {
                state("ended", "That display is no longer available.");
                return;
            }
            CGRect b = CGDisplayBounds(dispId);
            sourceW_ = unsigned(std::max(1.0, std::round(b.size.width)));
            sourceH_ = unsigned(std::max(1.0, std::round(b.size.height)));
            backingScale_ = displayBackingScale(dispId);
            label = "Display " + std::to_string(request.source + 1);
            filter = [[SCContentFilter alloc] initWithDisplay:matched excludingWindows:@[]];
        }

        const unsigned physW = unsigned(std::max(1.0, std::round(double(sourceW_) * backingScale_)));
        const unsigned physH = unsigned(std::max(1.0, std::round(double(sourceH_) * backingScale_)));
        const auto [encW, encH] = encodedSize(physW, physH, limits_);
        encodedW_ = encW;
        encodedH_ = encH;

        SCStreamConfiguration* config = makeConfig();

        ABStreamDelegate* delegate = [[ABStreamDelegate alloc] init];
        delegate->onFrame = [this](CVPixelBufferRef pb) {
            CVPixelBufferRetain(pb);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (incomingBuffer_) CVPixelBufferRelease(incomingBuffer_);
                incomingBuffer_ = pb;
                incomingTime_ = Clock::now();
            }
            wake_.notify_one();
        };
        delegate->onStop = [this](std::string reason) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                captureStopped_ = true;
                stopReason_ = std::move(reason);
            }
            wake_.notify_all();
        };

        SCStream* stream = [[SCStream alloc] initWithFilter:filter configuration:config delegate:delegate];
        dispatch_queue_t q = dispatch_queue_create("com.audiobridge.screencapture", DISPATCH_QUEUE_SERIAL);
        NSError* addErr = nil;
        if (![stream addStreamOutput:delegate type:SCStreamOutputTypeScreen sampleHandlerQueue:q error:&addErr]) {
            [delegate invalidate];
            std::string msg = addErr && addErr.localizedDescription ? utf8(addErr.localizedDescription)
                                                                    : "Failed to attach ScreenCaptureKit output.";
            log_("Window video: " + msg);
            state("error", msg);
            return;
        }

        __block NSError* startErr = nil;
        dispatch_semaphore_t startSem = dispatch_semaphore_create(0);
        [stream startCaptureWithCompletionHandler:^(NSError* err) {
            startErr = err;
            dispatch_semaphore_signal(startSem);
        }];
        if (dispatch_semaphore_wait(startSem, dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC)) != 0 || startErr) {
            [delegate invalidate];
            // It may still start later, with nobody left to stop it.
            [stream stopCaptureWithCompletionHandler:^(NSError* /*err*/) {}];
            std::string msg = startErr && startErr.localizedDescription ? utf8(startErr.localizedDescription)
                                                                        : "Failed to start ScreenCaptureKit capture.";
            log_("Window video: " + msg);
            state("error", msg);
            return;
        }

        scStream_ = stream;
        scDelegate_ = delegate;
        windowId_ = winId;
        displayId_ = dispId;
        ownerPid_ = ownerPid;
        capturing_ = true;
        opened_ = lastCapture_ = adapted_ = boundsChecked_ = Clock::now();
        covered_ = false;
        needsReconfig_ = false;
        key_ = true;

        {
            std::lock_guard<std::mutex> lock(targets_.mutex);
            targets_.bySession[session_] = {request_.stream, windowId_, displayId_, ownerPid_};
        }
        log_("Window video: " + client_ + " is watching " + label);
        state("streaming");
    }

    void reconfigureStream() {
        if (@available(macOS 12.3, *)) {
            SCStream* stream = (SCStream*)scStream_;
            if (!stream) return;
            const unsigned physW = unsigned(std::max(1.0, std::round(double(sourceW_) * backingScale_)));
            const unsigned physH = unsigned(std::max(1.0, std::round(double(sourceH_) * backingScale_)));
            const auto [encW, encH] = encodedSize(physW, physH, limits_);
            if (encW == encodedW_ && encH == encodedH_) return;
            encodedW_ = encW;
            encodedH_ = encH;

            SCStreamConfiguration* config = makeConfig();

            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [stream updateConfiguration:config completionHandler:^(NSError* /*err*/) {
                dispatch_semaphore_signal(sem);
            }];
            dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
        }
    }

    void closeCapture() {
        {
            std::lock_guard<std::mutex> lock(targets_.mutex);
            targets_.bySession.erase(session_);
        }
        if (@available(macOS 12.3, *)) {
            ABStreamDelegate* delegate = (ABStreamDelegate*)scDelegate_;
            if (delegate) {
                [delegate invalidate];
            }
            SCStream* stream = (SCStream*)scStream_;
            if (stream) {
                dispatch_semaphore_t sem = dispatch_semaphore_create(0);
                [stream stopCaptureWithCompletionHandler:^(NSError* /*err*/) {
                    dispatch_semaphore_signal(sem);
                }];
                dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
                scStream_ = nil;
            }
            scDelegate_ = nil;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (incomingBuffer_) {
                CVPixelBufferRelease(incomingBuffer_);
                incomingBuffer_ = nullptr;
            }
            captureStopped_ = false;
            stopReason_.clear();
        }
        if (latestBuffer_) {
            CVPixelBufferRelease(latestBuffer_);
            latestBuffer_ = nullptr;
        }
        capturing_ = false;
        windowId_ = 0;
        displayId_ = 0;
        ownerPid_ = 0;
        fresh_ = false;
    }

    bool encodeLatest() {
        if (!latestBuffer_) return true;
        const unsigned pbW = unsigned(CVPixelBufferGetWidth(latestBuffer_));
        const unsigned pbH = unsigned(CVPixelBufferGetHeight(latestBuffer_));
        if (!pbW || !pbH) return true;

        if (!encoder_.isOpen() || encoder_.width() != pbW || encoder_.height() != pbH) {
            std::string error;
            if (!encoder_.open(pbW, pbH, limits_.fps, bitrate_, error)) {
                log_("Window video: " + error);
                state("error", error);
                return false;
            }
            key_ = true;
            opened_ = Clock::now();
            if (loggedEncoder_ != encoder_.name()) {
                loggedEncoder_ = encoder_.name();
                log_("Window video encoder: " + loggedEncoder_);
            }
        }

        const bool still = !fresh_;
        const auto now = Clock::now();
        lastEncode_ = now;
        fresh_ = false;

        std::vector<H264Encoder::Output> frames;
        const int64_t ptsUs = std::chrono::duration_cast<std::chrono::microseconds>(now - started_).count();
        if (!encoder_.encode(latestBuffer_, key_, ptsUs, frames)) {
            encoder_.close();
            if (++failures_ > 3) {
                state("error", "The Mac's video encoder stopped working.");
                return false;
            }
            key_ = true;
            return true;
        }
        key_ = false;
        if (!frames.empty()) failures_ = 0;
        for (const auto& frame : frames) {
            if (!sendFrame(frame, pbW, pbH, still)) return false;
        }
        return true;
    }

    bool sendFrame(const H264Encoder::Output& frame, unsigned encW, unsigned encH, bool still) {
        VideoProtocol::FrameInfo info;
        info.stream = request_.stream;
        info.number = ++number_;
        info.width = uint16_t(std::min(encW, 65535u));
        info.height = uint16_t(std::min(encH, 65535u));
        info.sourceWidth = uint16_t(std::min(sourceW_, 65535u));
        info.sourceHeight = uint16_t(std::min(sourceH_, 65535u));
        info.key = frame.key;
        const auto age = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - captured_).count() / 100;
        if (!still) info.age = uint16_t(std::clamp<long long>(age, 1, 65535));

        size_t sent = 0;
        return VideoProtocol::packetize(info, frame.bytes.data(), frame.bytes.size(),
                                        [&](const uint8_t* data, size_t length) {
            if (sent && sent % 8 == 0) std::this_thread::sleep_for(std::chrono::microseconds(500));
            ++sent;
            return !stopping_ && send_(session_, VideoProtocol::dataType, data, length);
        });
    }

    const uint64_t session_;
    const std::string client_;
    const Send& send_;
    const Log& log_;
    Targets& targets_;

    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::atomic<bool> finished_{false}, repeat_{false};
    std::atomic<uint32_t> keyStream_{0}, raiseStream_{0};
    std::unique_ptr<VideoProtocol::Request> pending_;
    CVPixelBufferRef incomingBuffer_ = nullptr;
    Clock::time_point incomingTime_{};
    bool captureStopped_ = false;
    std::string stopReason_;

    // Owned by worker thread:
    VideoProtocol::Request request_;
    Profile limits_ = baseProfile(VideoProtocol::Quality::Balanced);
    id scStream_ = nil;
    id scDelegate_ = nil;
    CVPixelBufferRef latestBuffer_ = nullptr;
    H264Encoder encoder_;
    WindowKeeper keeper_;
    std::string loggedEncoder_;

    CGWindowID windowId_ = 0;
    CGDirectDisplayID displayId_ = 0;
    pid_t ownerPid_ = 0;
    unsigned sourceW_ = 1280, sourceH_ = 720;
    unsigned encodedW_ = 1280, encodedH_ = 720;
    double backingScale_ = 1.0;

    Clock::time_point started_ = Clock::now(), lastEncode_{}, resized_{}, captured_{}, lastCapture_{};
    Clock::time_point opened_{}, adapted_{}, lastState_{}, coverChecked_{}, boundsChecked_{};
    std::string state_, message_;
    unsigned bitrate_ = 0;
    bool capturing_ = false, fresh_ = false, key_ = true, covered_ = false, gone_ = false, needsReconfig_ = false;
    int failures_ = 0;
    uint32_t number_ = 0;

    std::thread thread_; // last: uses every other member
};

WindowStreamHost::WindowStreamHost(Send send, Log log)
    : send_(std::move(send)),
      viewerSend_([this](uint64_t session, uint8_t type, const uint8_t* data, size_t length) {
          return allowed_.load(std::memory_order_acquire) && send_(session, type, data, length);
      }),
      log_(std::move(log)),
      worker_([this] { work(); }) {}

WindowStreamHost::~WindowStreamHost() {
    stop();
}

bool WindowStreamHost::supported() {
    if (@available(macOS 12.3, *)) return true;
    return false;
}

void WindowStreamHost::raise(uint32_t windowId, int32_t ownerPid) { raiseMacWindow(windowId, ownerPid); }

std::vector<WindowStreamHost::Source> WindowStreamHost::sources() {
    std::vector<Source> list;
    @autoreleasepool {
        CFArrayRef windowList = CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
        if (windowList) {
            CFIndex count = CFArrayGetCount(windowList);
            for (CFIndex i = 0; i < count; ++i) {
                NSDictionary* dict = (__bridge NSDictionary*)CFArrayGetValueAtIndex(windowList, i);
                if (!dict) continue;

                NSNumber* layerNum = dict[(__bridge NSString*)kCGWindowLayer];
                if (!layerNum || layerNum.intValue != 0) continue;

                NSNumber* alphaNum = dict[(__bridge NSString*)kCGWindowAlpha];
                if (alphaNum && alphaNum.doubleValue <= 0.0) continue;

                CGRect bounds = CGRectZero;
                CFDictionaryRef boundsDict = (__bridge CFDictionaryRef)dict[(__bridge NSString*)kCGWindowBounds];
                if (!boundsDict || !CGRectMakeWithDictionaryRepresentation(boundsDict, &bounds)) continue;
                if (bounds.size.width < 64.0 || bounds.size.height < 64.0) continue;

                NSNumber* idNum = dict[(__bridge NSString*)kCGWindowNumber];
                if (!idNum) continue;
                const uint32_t winId = idNum.unsignedIntValue;

                NSString* ownerStr = dict[(__bridge NSString*)kCGWindowOwnerName];
                NSString* titleStr = dict[(__bridge NSString*)kCGWindowName];
                std::string app = ownerStr ? utf8(ownerStr) : "";
                std::string title = titleStr ? utf8(titleStr) : "";
                if (app.empty() && title.empty()) continue;
                if (app.empty()) app = "macOS";
                if (title.empty()) title = app;

                list.push_back({SourceKind::Window, winId, std::move(app), std::move(title), false,
                                int(std::round(bounds.size.width)), int(std::round(bounds.size.height))});
            }
            CFRelease(windowList);
        }

        // Stable alphabetical order by app name, then window ID (not z-order).
        std::sort(list.begin(), list.end(), [](const Source& a, const Source& b) {
            const int cmp = strcasecmp(a.app.c_str(), b.app.c_str());
            return cmp != 0 ? cmp < 0 : a.id < b.id;
        });

        const auto displays = activeDisplays();
        const CGDirectDisplayID mainDisplay = CGMainDisplayID();
        for (size_t i = 0; i < displays.size(); ++i) {
            const CGRect bounds = CGDisplayBounds(displays[i]);
            const bool isMain = displays[i] == mainDisplay;
            list.push_back({SourceKind::Monitor, uint32_t(i), "Display",
                            "Display " + std::to_string(i + 1) + (isMain ? " (main)" : ""), false,
                            int(std::round(bounds.size.width)), int(std::round(bounds.size.height))});
        }
    }
    return list;
}

std::vector<std::string> WindowStreamHost::listJson(const std::vector<Source>& sources, uint32_t list) {
    std::vector<std::string> pages(1);
    for (const auto& source : sources) {
        const std::string item = "{\"id\":" + std::to_string(source.id) + ",\"kind\":" +
            std::to_string(int(source.kind)) + ",\"app\":\"" + jsonText(source.app, 32) + "\",\"title\":\"" +
            jsonText(source.title, 80) + "\",\"width\":" + std::to_string(source.width) + ",\"height\":" +
            std::to_string(source.height) + ",\"minimized\":" + (source.minimized ? "true" : "false") + "}";
        if (!pages.back().empty() && pages.back().size() + item.size() > 1000) pages.emplace_back();
        if (!pages.back().empty()) pages.back() += ',';
        pages.back() += item;
    }
    for (size_t i = 0; i < pages.size(); ++i) {
        pages[i] = "{\"type\":\"windows\",\"list\":" + std::to_string(list) + ",\"page\":" + std::to_string(i) +
                   ",\"pages\":" + std::to_string(pages.size()) + ",\"windows\":[" + pages[i] + "]}";
    }
    return pages;
}

void WindowStreamHost::request(uint64_t session, const std::string& client, const VideoProtocol::Request& request) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || queue_.size() >= 64) return;
        queue_.push_back({session, client, request});
    }
    wake_.notify_one();
}

void WindowStreamHost::allow(bool allowed) {
    allowed_.store(allowed, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!allowed) {
            revoked_ = true;
            queue_.clear();
        }
    }
    wake_.notify_one();
}

bool WindowStreamHost::target(uint64_t session, uint32_t stream, Target& target) const {
    if (!allowed_.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(targets_.mutex);
    const auto found = targets_.bySession.find(session);
    if (found == targets_.bySession.end() || found->second.stream != stream) return false;
    target = found->second;
    return true;
}

void WindowStreamHost::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void WindowStreamHost::work() {
    for (;;) {
        std::deque<Item> items;
        bool revoked = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait_for(lock, std::chrono::seconds(1), [this] { return stopping_ || revoked_ || !queue_.empty(); });
            if (stopping_) break;
            revoked = revoked_;
            revoked_ = false;
            items.swap(queue_);
        }
        if (revoked) {
            std::vector<std::pair<uint64_t, uint32_t>> active;
            for (const auto& [session, viewer] : viewers_) {
                if (!viewer->finished()) active.emplace_back(session, newest_[session]);
            }
            viewers_.clear();
            if (!allowed_.load(std::memory_order_acquire)) {
                for (const auto& [session, stream] : active) {
                    const auto json = stateJson(stream, "denied", "Video sharing is turned off on the Mac.");
                    send_(session, VideoProtocol::controlType,
                          reinterpret_cast<const uint8_t*>(json.data()), json.size());
                }
                if (!active.empty()) log_("Window video: stopped active streams (video sharing turned off)");
            }
        }
        for (auto it = viewers_.begin(); it != viewers_.end();)
            it = it->second->finished() ? viewers_.erase(it) : std::next(it);
        for (const auto& item : items) handle(item);
        while (newest_.size() > 32) newest_.erase(newest_.begin());
    }
    viewers_.clear();
}

void WindowStreamHost::handle(const Item& item) {
    const auto text = [&](const std::string& json) {
        send_(item.session, VideoProtocol::controlType, reinterpret_cast<const uint8_t*>(json.data()), json.size());
    };
    auto found = viewers_.find(item.session);
    auto& newest = newest_[item.session];
    const auto stream = item.request.stream;
    if (!allowed_.load(std::memory_order_acquire)) {
        if (item.request.op == VideoProtocol::Op::Stop) {
            if (stream >= newest) newest = stream;
        } else if (item.request.op != VideoProtocol::Op::Keyframe) {
            text(stateJson(stream, "denied", "Video sharing is turned off on the Mac."));
        }
        return;
    }
    switch (item.request.op) {
    case VideoProtocol::Op::List:
        for (const auto& page : listJson(sources(), ++list_)) text(page);
        break;
    case VideoProtocol::Op::Start:
        if (stream <= newest) {
            if (stream == newest && found != viewers_.end()) {
                found->second->repeat();
                found->second->keyframe(stream);
            }
            break;
        }
        if (found == viewers_.end() || !found->second->start(item.request)) {
            if (found != viewers_.end()) viewers_.erase(found);
            if (viewers_.size() >= maxViewers) {
                text(stateJson(item.request.stream, "error", "Two devices are already watching this Mac."));
                break;
            }
            found = viewers_.emplace(item.session,
                std::make_unique<Viewer>(item.session, item.client, viewerSend_, log_, targets_)).first;
            found->second->start(item.request);
        }
        newest = stream;
        break;
    case VideoProtocol::Op::Raise:
        if (found != viewers_.end()) found->second->raise(stream);
        break;
    case VideoProtocol::Op::Stop:
        if (stream < newest) break;
        newest = stream;
        if (found != viewers_.end()) {
            viewers_.erase(found);
            log_("Window video: " + item.client + " stopped watching");
        }
        break;
    case VideoProtocol::Op::Keyframe:
        if (found != viewers_.end()) found->second->keyframe(item.request.stream);
        break;
    }
}
