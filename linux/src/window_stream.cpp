#include "window_stream.h"
#include "h264_encoder.h"
#include "linux_platform.h"
#include "x11_util.h"

#include <X11/extensions/XShm.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xfixes.h>
#include <sys/ipc.h>
#include <sys/shm.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <set>

namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using VideoProtocol::Quality;
using VideoProtocol::SourceKind;

// ASCII-only JSON text, so every client's string bridge can carry it unchanged.
std::string jsonText(const std::wstring& text, size_t limit) {
    std::string out;
    const size_t length = std::min(text.size(), limit);
    for (size_t i = 0; i < length; ++i) {
        const uint32_t c = static_cast<uint32_t>(text[i]);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += char(c);
        } else if (c >= 0x20 && c < 0x7f) {
            out += char(c);
        } else if (c <= 0xffff) {
            char escaped[8];
            snprintf(escaped, sizeof(escaped), "\\u%04x", unsigned(c));
            out += escaped;
        } else if (c <= 0x10ffff) {
            const uint32_t u = c - 0x10000;
            char escaped[16];
            snprintf(escaped, sizeof(escaped), "\\u%04x\\u%04x",
                     unsigned(0xd800 + (u >> 10)), unsigned(0xdc00 + (u & 0x3ff)));
            out += escaped;
        }
    }
    return out;
}

std::string stateJson(uint32_t stream, const char* state, const std::string& message) {
    return "{\"type\":\"state\",\"stream\":" + std::to_string(stream) + ",\"state\":\"" + state +
           "\",\"message\":\"" + message + "\"}";
}

std::string getWindowTitle(Display* dpy, Window win) {
    const Atom netWmName = XInternAtom(dpy, "_NET_WM_NAME", False);
    const Atom utf8String = XInternAtom(dpy, "UTF8_STRING", False);
    Atom actualType = None;
    int actualFormat = 0;
    unsigned long nItems = 0, bytesAfter = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(dpy, win, netWmName, 0, 256, False, utf8String,
                           &actualType, &actualFormat, &nItems, &bytesAfter, &data) == Success && data) {
        std::string title(reinterpret_cast<const char*>(data), nItems);
        XFree(data);
        if (!title.empty()) return title;
    }
    XTextProperty prop{};
    if (XGetWMName(dpy, win, &prop) && prop.value) {
        std::string title;
        char** list = nullptr;
        int count = 0;
        if (Xutf8TextPropertyToTextList(dpy, &prop, &list, &count) >= Success && list && count > 0 && list[0]) {
            title = list[0];
            XFreeStringList(list);
        } else {
            title.assign(reinterpret_cast<const char*>(prop.value), prop.nitems);
        }
        XFree(prop.value);
        if (!title.empty()) return title;
    }
    char* legacy = nullptr;
    if (XFetchName(dpy, win, &legacy) && legacy) {
        std::string title(legacy);
        XFree(legacy);
        return title;
    }
    return {};
}

std::string getWindowApp(Display* dpy, Window win) {
    XClassHint hint{};
    if (XGetClassHint(dpy, win, &hint)) {
        std::string app;
        if (hint.res_class && hint.res_class[0]) app = hint.res_class;
        else if (hint.res_name && hint.res_name[0]) app = hint.res_name;
        if (hint.res_name) XFree(hint.res_name);
        if (hint.res_class) XFree(hint.res_class);
        if (!app.empty()) return app;
    }
    return "X11";
}

bool isExcludedWindowType(Display* dpy, Window win) {
    const Atom prop = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
    const auto types = x11util::getAtomListProperty(dpy, win, prop);
    if (types.empty()) return false;
    static const char* const excluded[] = {
        "_NET_WM_WINDOW_TYPE_DOCK",
        "_NET_WM_WINDOW_TYPE_DESKTOP",
        "_NET_WM_WINDOW_TYPE_TOOLTIP",
        "_NET_WM_WINDOW_TYPE_NOTIFICATION",
        "_NET_WM_WINDOW_TYPE_POPUP_MENU",
        "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU",
        "_NET_WM_WINDOW_TYPE_SPLASH",
        "_NET_WM_WINDOW_TYPE_COMBO",
        "_NET_WM_WINDOW_TYPE_DND",
    };
    for (const char* name : excluded) {
        if (x11util::hasAtom(types, XInternAtom(dpy, name, False)))
            return true;
    }
    return false;
}

bool isShareableWindow(Display* dpy, Window win, XWindowAttributes& attr, bool& minimized) {
    if (!dpy || !win) return false;
    x11util::ErrorRegistry::instance().clear(dpy);
    if (!XGetWindowAttributes(dpy, win, &attr) || x11util::ErrorRegistry::instance().last(dpy) != 0)
        return false;
    if (attr.c_class != InputOutput || attr.override_redirect) return false;
    if (attr.width <= 0 || attr.height <= 0) return false;
    if (isExcludedWindowType(dpy, win)) return false;

    const Atom skipTaskbar = XInternAtom(dpy, "_NET_WM_STATE_SKIP_TASKBAR", False);
    if (x11util::windowHasState(dpy, win, skipTaskbar)) return false;

    minimized = x11util::isWindowMinimized(dpy, win);
    if (attr.map_state != IsViewable && !minimized) return false;
    return true;
}

int compareWideCaseInsensitive(const std::wstring& a, const std::wstring& b) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const wint_t ca = std::towlower(a[i]);
        const wint_t cb = std::towlower(b[i]);
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    return a.size() == b.size() ? 0 : (a.size() < b.size() ? -1 : 1);
}

int monitorForRect(const std::vector<x11util::MonitorInfo>& monitors, int x, int y, int w, int h) {
    if (monitors.empty()) return -1;
    const int cx = x + w / 2;
    const int cy = y + h / 2;
    for (size_t i = 0; i < monitors.size(); ++i) {
        const auto& m = monitors[i];
        if (cx >= m.x && cx < m.x + m.width && cy >= m.y && cy < m.y + m.height)
            return int(i);
    }
    int best = 0;
    long bestDist = LONG_MAX;
    for (size_t i = 0; i < monitors.size(); ++i) {
        const auto& m = monitors[i];
        const long dx = long(cx) - (m.x + m.width / 2);
        const long dy = long(cy) - (m.y + m.height / 2);
        const long d = dx * dx + dy * dy;
        if (d < bestDist) { bestDist = d; best = int(i); }
    }
    return best;
}

// Gets the effective work area for a monitor, respecting _NET_WORKAREA when applicable.
x11util::MonitorInfo monitorWorkArea(Display* dpy, const x11util::MonitorInfo& mon) {
    x11util::MonitorInfo area = mon;
    const Atom netWorkarea = XInternAtom(dpy, "_NET_WORKAREA", False);
    Atom actualType = None;
    int actualFormat = 0;
    unsigned long nItems = 0, bytesAfter = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(dpy, DefaultRootWindow(dpy), netWorkarea, 0, 4, False, XA_CARDINAL,
                           &actualType, &actualFormat, &nItems, &bytesAfter, &data) == Success && data) {
        if (actualFormat == 32 && nItems >= 4) {
            auto* vals = reinterpret_cast<unsigned long*>(data);
            const int wx = int(vals[0]), wy = int(vals[1]);
            const int ww = int(vals[2]), wh = int(vals[3]);
            const int left = std::max(mon.x, wx);
            const int top = std::max(mon.y, wy);
            const int right = std::min(mon.x + mon.width, wx + ww);
            const int bottom = std::min(mon.y + mon.height, wy + wh);
            if (right - left >= 160 && bottom - top >= 120) {
                area.x = left;
                area.y = top;
                area.width = right - left;
                area.height = bottom - top;
            }
        }
        XFree(data);
    }
    return area;
}

void moveResizeWindow(Display* dpy, Window win, int x, int y, int width, int height) {
    if (!dpy || !win || width <= 0 || height <= 0) return;
    // Account for WM frame extents when positioning via _NET_MOVERESIZE_WINDOW / XMoveResizeWindow.
    XMoveResizeWindow(dpy, win, x, y, unsigned(width), unsigned(height));
    XEvent ev{};
    ev.xclient.type = ClientMessage;
    ev.xclient.window = win;
    ev.xclient.message_type = XInternAtom(dpy, "_NET_MOVERESIZE_WINDOW", False);
    ev.xclient.format = 32;
    // Gravity Static (10), flags X|Y|W|H (bits 8..11), source pager (2 << 12).
    ev.xclient.data.l[0] = (2L << 12) | (0x0fL << 8) | StaticGravity;
    ev.xclient.data.l[1] = x;
    ev.xclient.data.l[2] = y;
    ev.xclient.data.l[3] = width;
    ev.xclient.data.l[4] = height;
    XSendEvent(dpy, DefaultRootWindow(dpy), False,
               SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XFlush(dpy);
}

// Holds a watched window on top, optionally on another monitor, so nothing done on the PC
// covers or minimizes it by accident. Puts it back when released.
class WindowKeeper {
public:
    void hold(Display* dpy, Window window, unsigned keep) {
        if (!dpy) return;
        if (window == window_ && keep == keep_) return;
        if (window != window_ || !keep) release(dpy);
        if (!window || !keep) return;

        const auto monitors = x11util::listMonitors(dpy);
        if (!window_) {
            {
                std::lock_guard<std::mutex> lock(mutex());
                if (!held().insert(window).second) {
                    // Another viewer is in charge; this one takes over once that is gone.
                    waiting_ = window;
                    waitingKeep_ = keep;
                    return;
                }
            }
            window_ = window;
            aboveAtom_ = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
            wasAbove_ = x11util::windowHasState(dpy, window, aboveAtom_);
            int x = 0, y = 0, w = 0, h = 0;
            if (x11util::getWindowRootRect(dpy, window, x, y, w, h)) {
                fromX_ = x;
                fromY_ = y;
                fromW_ = w;
                fromH_ = h;
                hasFrom_ = true;
                homeMonitor_ = monitorForRect(monitors, x, y, w, h);
            } else {
                hasFrom_ = false;
                homeMonitor_ = 0;
            }
            movedMonitor_ = -1;
        }
        keep_ = keep;

        if (x11util::isWindowMinimized(dpy, window_))
            x11util::unminimizeWindow(dpy, window_);

        const int wanted = (keep >= 2 && keep - 2 < monitors.size()) ? int(keep - 2) : homeMonitor_;
        if (wanted == homeMonitor_ || !hasFrom_ || wanted < 0 || size_t(wanted) >= monitors.size()) {
            if (movedMonitor_ >= 0 && hasFrom_)
                moveResizeWindow(dpy, window_, fromX_, fromY_, fromW_, fromH_);
            movedMonitor_ = -1;
        } else {
            const auto target = monitorWorkArea(dpy, monitors[size_t(wanted)]);
            const int w = std::min(fromW_, target.width);
            const int h = std::min(fromH_, target.height);
            const int tx = target.x + (target.width - w) / 2;
            const int ty = target.y + (target.height - h) / 2;
            moveResizeWindow(dpy, window_, tx, ty, w, h);
            movedMonitor_ = wanted;
        }
        setAbove(dpy, true);
        XRaiseWindow(dpy, window_);
        XFlush(dpy);
    }

    void check(Display* dpy) {
        if (!dpy) return;
        const auto now = Clock::now();
        if (now - checked_ < milliseconds(300)) return;
        checked_ = now;
        if (waiting_) hold(dpy, waiting_, waitingKeep_);
        if (!window_) return;
        XWindowAttributes attr{};
        x11util::ErrorRegistry::instance().clear(dpy);
        if (!XGetWindowAttributes(dpy, window_, &attr) || x11util::ErrorRegistry::instance().last(dpy) != 0)
            return;
        // Not one its app has hidden, for example by closing it to the tray.
        if (x11util::isWindowMinimized(dpy, window_)) {
            x11util::unminimizeWindow(dpy, window_);
            setAbove(dpy, true);
        } else if (!x11util::windowHasState(dpy, window_, aboveAtom_)) {
            setAbove(dpy, true);
        }
    }

    void release(Display* dpy) {
        waiting_ = 0;
        if (!window_) return;
        if (dpy) {
            XWindowAttributes attr{};
            x11util::ErrorRegistry::instance().clear(dpy);
            if (XGetWindowAttributes(dpy, window_, &attr) && x11util::ErrorRegistry::instance().last(dpy) == 0) {
                if (!wasAbove_) setAbove(dpy, false);
                if (movedMonitor_ >= 0 && hasFrom_ && !x11util::isWindowMinimized(dpy, window_)) {
                    int x = 0, y = 0, w = 0, h = 0;
                    if (x11util::getWindowRootRect(dpy, window_, x, y, w, h)) {
                        const auto monitors = x11util::listMonitors(dpy);
                        if (monitorForRect(monitors, x, y, w, h) == movedMonitor_)
                            moveResizeWindow(dpy, window_, fromX_, fromY_, fromW_, fromH_);
                    }
                }
                XSync(dpy, False);
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex());
            held().erase(window_);
        }
        window_ = 0;
        keep_ = 0;
        wasAbove_ = false;
        hasFrom_ = false;
        movedMonitor_ = -1;
    }

private:
    static std::mutex& mutex() { static std::mutex value; return value; }
    static std::set<Window>& held() { static std::set<Window> value; return value; }

    void setAbove(Display* dpy, bool above) const {
        if (!dpy || !window_ || aboveAtom_ == None) return;
        x11util::sendNetWmState(dpy, window_, above ? 1 : 0, aboveAtom_);
    }

    Window window_ = 0;
    Window waiting_ = 0;
    unsigned waitingKeep_ = 0;
    Atom aboveAtom_ = None;
    unsigned keep_ = 0;
    bool wasAbove_ = false;
    bool hasFrom_ = false;
    int homeMonitor_ = 0;
    int movedMonitor_ = -1;
    int fromX_ = 0, fromY_ = 0, fromW_ = 0, fromH_ = 0;
    Clock::time_point checked_{};
};

// Whether other viewable windows hide this one completely.
bool isWindowCovered(Display* dpy, Window target) {
    int tx = 0, ty = 0, tw = 0, th = 0;
    bool viewable = false;
    if (!x11util::getWindowRootRect(dpy, target, tx, ty, tw, th, &viewable) || !viewable)
        return false;

    const auto stack = x11util::clientWindowsStacking(dpy);
    auto it = std::find(stack.begin(), stack.end(), target);
    if (it == stack.end()) return false;

    Region visible = XCreateRegion();
    XRectangle rect{short(tx), short(ty), static_cast<unsigned short>(tw), static_cast<unsigned short>(th)};
    XUnionRectWithRegion(&rect, visible, visible);

    for (++it; it != stack.end() && !XEmptyRegion(visible); ++it) {
        const Window above = *it;
        int ax = 0, ay = 0, aw = 0, ah = 0;
        bool aboveViewable = false;
        if (!x11util::getWindowRootRect(dpy, above, ax, ay, aw, ah, &aboveViewable) || !aboveViewable)
            continue;
        if (x11util::isWindowMinimized(dpy, above)) continue;
        Region covering = XCreateRegion();
        XRectangle arect{short(ax), short(ay), static_cast<unsigned short>(aw), static_cast<unsigned short>(ah)};
        XUnionRectWithRegion(&arect, covering, covering);
        XSubtractRegion(visible, covering, visible);
        XDestroyRegion(covering);
    }

    const bool covered = XEmptyRegion(visible) != 0;
    XDestroyRegion(visible);
    return covered;
}

// Reusable XShm capture buffer with automatic cleanup and XGetImage fallback.
class X11FrameGrabber {
public:
    ~X11FrameGrabber() { releaseShm(); }

    void attach(Display* dpy) {
        dpy_ = dpy;
        shmSupported_ = dpy_ && XShmQueryExtension(dpy_);
    }

    void detach() {
        releaseShm();
        dpy_ = nullptr;
        shmSupported_ = false;
    }

    // Captures (srcX, srcY, width, height) from `drawable` into a contiguous BGRA buffer.
    // `visual` and `depth` are those of the window it shows.
    bool grab(Drawable drawable, Visual* visual, unsigned depth, int srcX, int srcY, int width, int height,
              std::vector<uint8_t>& bgra, int& outStride) {
        if (!dpy_ || !drawable || !visual || width <= 0 || height <= 0) return false;

        XImage* img = nullptr;
        bool usedShm = false;
        if (shmSupported_ && ensureShm(visual, depth, width, height)) {
            x11util::ErrorRegistry::instance().clear(dpy_);
            if (XShmGetImage(dpy_, drawable, shmImage_, srcX, srcY, AllPlanes) &&
                x11util::ErrorRegistry::instance().last(dpy_) == 0) {
                img = shmImage_;
                usedShm = true;
            }
        }
        if (!img) {
            x11util::ErrorRegistry::instance().clear(dpy_);
            img = XGetImage(dpy_, drawable, srcX, srcY, unsigned(width), unsigned(height), AllPlanes, ZPixmap);
            if (!img || x11util::ErrorRegistry::instance().last(dpy_) != 0) {
                if (img) XDestroyImage(img);
                return false;
            }
        }

        // A pixmap has no visual, so its image comes without color masks.
        if (!img->red_mask && !img->green_mask && !img->blue_mask) {
            img->red_mask = visual->red_mask;
            img->green_mask = visual->green_mask;
            img->blue_mask = visual->blue_mask;
        }

        outStride = width * 4;
        bgra.resize(size_t(outStride) * size_t(height));

        const bool directBgra =
            img->bits_per_pixel == 32 && img->byte_order == LSBFirst &&
            img->blue_mask == 0x000000ffUL && img->green_mask == 0x0000ff00UL &&
            img->red_mask == 0x00ff0000UL;

        if (directBgra) {
            for (int y = 0; y < height; ++y) {
                std::memcpy(bgra.data() + size_t(y) * size_t(outStride),
                            img->data + size_t(y) * size_t(img->bytes_per_line),
                            size_t(outStride));
            }
        } else {
            const auto shiftOf = [](unsigned long mask) {
                int shift = 0;
                if (!mask) return 0;
                while ((mask & 1UL) == 0) { mask >>= 1; ++shift; }
                return shift;
            };
            const auto scaleOf = [](unsigned long mask, int shift) {
                const unsigned long maxVal = mask >> shift;
                return maxVal ? maxVal : 1UL;
            };
            const int rShift = shiftOf(img->red_mask);
            const int gShift = shiftOf(img->green_mask);
            const int bShift = shiftOf(img->blue_mask);
            const unsigned long rMax = scaleOf(img->red_mask, rShift);
            const unsigned long gMax = scaleOf(img->green_mask, gShift);
            const unsigned long bMax = scaleOf(img->blue_mask, bShift);

            for (int y = 0; y < height; ++y) {
                uint8_t* dst = bgra.data() + size_t(y) * size_t(outStride);
                for (int x = 0; x < width; ++x) {
                    const unsigned long px = XGetPixel(img, x, y);
                    dst[x * 4 + 0] = uint8_t(((px & img->blue_mask) >> bShift) * 255 / bMax);
                    dst[x * 4 + 1] = uint8_t(((px & img->green_mask) >> gShift) * 255 / gMax);
                    dst[x * 4 + 2] = uint8_t(((px & img->red_mask) >> rShift) * 255 / rMax);
                    dst[x * 4 + 3] = 255;
                }
            }
        }

        if (!usedShm) XDestroyImage(img);
        return true;
    }

private:
    bool ensureShm(Visual* visual, unsigned depth, int width, int height) {
        if (shmImage_ && shmWidth_ == width && shmHeight_ == height && shmDepth_ == depth) return true;
        releaseShm();
        shmImage_ = XShmCreateImage(dpy_, visual, depth, ZPixmap, nullptr, &shmInfo_,
                                    unsigned(width), unsigned(height));
        if (!shmImage_) return false;
        const size_t bytes = size_t(shmImage_->bytes_per_line) * size_t(shmImage_->height);
        shmInfo_.shmid = shmget(IPC_PRIVATE, bytes, IPC_CREAT | 0600);
        if (shmInfo_.shmid < 0) {
            XDestroyImage(shmImage_);
            shmImage_ = nullptr;
            return false;
        }
        shmInfo_.shmaddr = static_cast<char*>(shmat(shmInfo_.shmid, nullptr, 0));
        if (shmInfo_.shmaddr == reinterpret_cast<char*>(-1)) {
            shmctl(shmInfo_.shmid, IPC_RMID, nullptr);
            XDestroyImage(shmImage_);
            shmImage_ = nullptr;
            return false;
        }
        shmImage_->data = shmInfo_.shmaddr;
        shmInfo_.readOnly = False;
        x11util::ErrorRegistry::instance().clear(dpy_);
        if (!XShmAttach(dpy_, &shmInfo_) ||
            (XSync(dpy_, False), x11util::ErrorRegistry::instance().last(dpy_) != 0)) {
            shmdt(shmInfo_.shmaddr);
            shmctl(shmInfo_.shmid, IPC_RMID, nullptr);
            shmImage_->data = nullptr;
            XDestroyImage(shmImage_);
            shmImage_ = nullptr;
            return false;
        }
        // Mark for immediate removal once detached or if the process exits unexpectedly.
        shmctl(shmInfo_.shmid, IPC_RMID, nullptr);
        shmAttached_ = true;
        shmWidth_ = width;
        shmHeight_ = height;
        shmDepth_ = depth;
        return true;
    }

    void releaseShm() {
        if (shmAttached_ && dpy_) {
            x11util::ErrorRegistry::instance().clear(dpy_);
            XShmDetach(dpy_, &shmInfo_);
            XSync(dpy_, False);
            shmAttached_ = false;
        }
        if (shmInfo_.shmaddr && shmInfo_.shmaddr != reinterpret_cast<char*>(-1)) {
            shmdt(shmInfo_.shmaddr);
            shmInfo_.shmaddr = nullptr;
        }
        if (shmImage_) {
            shmImage_->data = nullptr;
            XDestroyImage(shmImage_);
            shmImage_ = nullptr;
        }
        shmWidth_ = shmHeight_ = 0;
    }

    Display* dpy_ = nullptr;
    bool shmSupported_ = false;
    bool shmAttached_ = false;
    XShmSegmentInfo shmInfo_{};
    XImage* shmImage_ = nullptr;
    int shmWidth_ = 0, shmHeight_ = 0;
    unsigned shmDepth_ = 0;
};

// Overlays the X11 mouse cursor onto a captured BGRA frame (in root coordinates).
void overlayCursor(Display* dpy, bool hasFixes, std::vector<uint8_t>& bgra,
                   int width, int height, int stride, int originX, int originY) {
    if (!dpy || !hasFixes) return;
    x11util::ErrorRegistry::instance().clear(dpy);
    XFixesCursorImage* cursor = XFixesGetCursorImage(dpy);
    if (!cursor || x11util::ErrorRegistry::instance().last(dpy) != 0) {
        if (cursor) XFree(cursor);
        return;
    }
    const int cx = int(cursor->x) - int(cursor->xhot) - originX;
    const int cy = int(cursor->y) - int(cursor->yhot) - originY;
    for (int y = 0; y < int(cursor->height); ++y) {
        const int dy = cy + y;
        if (dy < 0 || dy >= height) continue;
        uint8_t* dstRow = bgra.data() + size_t(dy) * size_t(stride);
        for (int x = 0; x < int(cursor->width); ++x) {
            const int dx = cx + x;
            if (dx < 0 || dx >= width) continue;
            const uint32_t px = uint32_t(cursor->pixels[size_t(y) * cursor->width + size_t(x)]);
            const uint32_t a = (px >> 24) & 0xff;
            if (a == 0) continue;
            uint8_t* dst = dstRow + size_t(dx) * 4;
            const uint32_t r = (px >> 16) & 0xff;
            const uint32_t g = (px >> 8) & 0xff;
            const uint32_t b = px & 0xff;
            if (a == 255) {
                dst[0] = uint8_t(b);
                dst[1] = uint8_t(g);
                dst[2] = uint8_t(r);
            } else {
                const uint32_t inv = 255 - a;
                // XFixes cursor pixels are premultiplied ARGB.
                dst[0] = uint8_t(std::min(255u, b + (dst[0] * inv) / 255));
                dst[1] = uint8_t(std::min(255u, g + (dst[1] * inv) / 255));
                dst[2] = uint8_t(std::min(255u, r + (dst[2] * inv) / 255));
            }
        }
    }
    XFree(cursor);
}

struct Profile { unsigned width, height, fps, bitrate; };
Profile baseProfile(Quality quality) {
    switch (quality) {
    case Quality::DataSaver: return {1280, 720, 30, 3000000};
    case Quality::High: return {1920, 1088, 60, 14000000};
    default: return {1280, 720, 60, 7000000};
    }
}
Profile profile(const VideoProtocol::Request& request) {
    Profile result = baseProfile(request.quality);
    if (request.fps) {
        // Pictures closer together differ less, so twice the rate needs only half as much again.
        result.bitrate = result.bitrate / 2 + result.bitrate / 2 * request.fps / result.fps;
        result.fps = request.fps;
    }
    return result;
}

std::pair<int, int> encodedSize(int srcW, int srcH, const Profile& limits) {
    double boxWidth = limits.width, boxHeight = limits.height;
    if (srcH > srcW) std::swap(boxWidth, boxHeight);
    const double scale = std::min({1.0, boxWidth / srcW, boxHeight / srcH});
    // The client restores the exact aspect ratio, so rounding to whole macroblocks is invisible.
    const auto align = [scale](int value) {
        return int(std::max(160.0, std::round(value * scale / 16.0) * 16.0));
    };
    return {align(srcW), align(srcH)};
}

} // namespace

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
        wake_.notify_one();
        if (thread_.joinable()) thread_.join();
    }

    bool start(const VideoProtocol::Request& request) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (finished_) return false;
            pending_ = std::make_unique<VideoProtocol::Request>(request);
        }
        wake_.notify_one();
        return true;
    }

    void keyframe(uint32_t stream) {
        keyStream_ = stream;
        wake_.notify_one();
    }

    void raise(uint32_t stream) {
        raiseStream_ = stream;
        wake_.notify_one();
    }

    void repeat() {
        repeat_ = true;
        wake_.notify_one();
    }

    bool finished() const { return finished_; }

private:
    void state(const char* name, const std::string& message = {}) {
        state_ = name;
        message_ = message;
        lastState_ = Clock::now();
        const auto json = stateJson(request_.stream, name, message);
        if (!send_(session_, VideoProtocol::controlType,
                   reinterpret_cast<const uint8_t*>(json.data()), json.size()))
            gone_ = true;
    }

    void run() {
        x11util::ScopedDisplay display;
        dpy_ = display.get();
        if (dpy_) {
            int compEv = 0, compErr = 0;
            hasComposite_ = XCompositeQueryExtension(dpy_, &compEv, &compErr) != 0;
            int fixEv = 0, fixErr = 0;
            hasFixes_ = XFixesQueryExtension(dpy_, &fixEv, &fixErr) != 0;
            grabber_.attach(dpy_);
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
        } else {
            // Drain any pending request so we report a clear error state.
            std::unique_ptr<VideoProtocol::Request> next;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait_for(lock, std::chrono::seconds(1), [this] { return stopping_ || pending_; });
                next.swap(pending_);
                finished_ = true;
            }
            if (next) {
                request_ = *next;
                state("error", "No X11 display is available on this PC.");
            }
        }
        closeCapture();
        keeper_.release(dpy_);
        encoder_.close();
        grabber_.detach();
        dpy_ = nullptr;
    }

    void loop() {
        auto nextDue = Clock::now();
        constexpr auto early = std::chrono::microseconds(1500);
        // Repeating a still picture refines it and lets the client detect a lost last frame.
        constexpr auto still = milliseconds(250);
        while (!gone_) {
            std::unique_ptr<VideoProtocol::Request> next;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (stopping_) return;
                if (!pending_) {
                    const auto now = Clock::now();
                    auto wait = active_ ? (nextDue - early - now) : milliseconds(50);
                    if (wait > milliseconds(100)) wait = milliseconds(100);
                    if (wait > Clock::duration::zero()) {
                        wake_.wait_for(lock, wait, [this] {
                            return stopping_ || pending_ != nullptr ||
                                   keyStream_.load() != 0 || raiseStream_.load() != 0 ||
                                   repeat_.load();
                        });
                    }
                }
                if (stopping_) return;
                next.swap(pending_);
            }

            if (next) {
                open(*next);
                nextDue = Clock::now();
            }
            if (!active_) {
                if (ended()) return;
                continue;
            }

            const auto now = Clock::now();
            if (raiseStream_.exchange(0) == request_.stream && window_) {
                x11util::raiseWindowToTop(dpy_, window_);
                lastCapture_ = now;
                covered_ = false;
            }

            keeper_.check(dpy_);

            if (window_ && !checkWindowAlive()) {
                closeCapture();
                state("ended", "That window was closed.");
                continue;
            }

            updateState(now);

            if (keyStream_.exchange(0) == request_.stream && !key_) {
                key_ = true;
                if (now - opened_ > std::chrono::seconds(2) && now - adapted_ > std::chrono::seconds(1))
                    adaptBitrate(bitrate_ * 7 / 10, now);
            } else if (bitrate_ < limits_.bitrate && now - adapted_ > std::chrono::seconds(8)) {
                adaptBitrate(bitrate_ * 5 / 4, now);
            }

            const bool due = now >= nextDue - early;
            const bool idleRepeat = hasFrame_ && now - lastEncode_ >= still;
            if (!(key_ || due || idleRepeat)) continue;

            const bool captured = captureFrame();
            const auto afterCapture = Clock::now();
            if (captured) {
                const bool changed = !hasFrame_ || frameChanged();
                if (changed) {
                    fresh_ = true;
                    lastCapture_ = afterCapture;
                    capturedAt_ = now;
                    prevFrame_ = frame_;
                }
                hasFrame_ = true;
            }

            const bool needSend = hasFrame_ && (key_ || fresh_ || afterCapture - lastEncode_ >= still);
            if (due) {
                const auto interval = std::chrono::microseconds(1000000 / limits_.fps);
                nextDue = std::max(nextDue + interval, afterCapture);
            }
            if (!needSend) continue;
            if (!encodeLatest()) return;
        }
    }

    bool ended() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_) return false;
        finished_ = true;
        return true;
    }

    bool checkWindowAlive() const {
        XWindowAttributes attr{};
        x11util::ErrorRegistry::instance().clear(dpy_);
        return XGetWindowAttributes(dpy_, window_, &attr) &&
               x11util::ErrorRegistry::instance().last(dpy_) == 0;
    }

    void updateState(Clock::time_point now) {
        const char* next = "streaming";
        const char* message = "";
        if (window_) {
            XWindowAttributes attr{};
            x11util::ErrorRegistry::instance().clear(dpy_);
            const bool ok = XGetWindowAttributes(dpy_, window_, &attr) &&
                            x11util::ErrorRegistry::instance().last(dpy_) == 0;
            const bool minimized = ok && (x11util::isWindowMinimized(dpy_, window_) || attr.map_state != IsViewable);
            if (minimized) {
                next = "minimized";
                message = "The window is minimized on the PC.";
            } else if (now - lastCapture_ > std::chrono::seconds(2)) {
                if (now - coverChecked_ > std::chrono::seconds(1)) {
                    coverChecked_ = now;
                    covered_ = isWindowCovered(dpy_, window_);
                }
                if (covered_) {
                    next = "covered";
                    message = "Other windows cover this one on the PC, so its app may have stopped drawing.";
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
        if (request.kind != request_.kind || request.source != request_.source)
            keeper_.release(dpy_);
        const bool qualityChanged = !encoder_.isOpen() || request.quality != request_.quality ||
                                    request.fps != request_.fps;
        request_ = request;
        limits_ = profile(request);
        bitrate_ = limits_.bitrate;
        if (qualityChanged || !encoder_.idle()) encoder_.close();
        else encoder_.setBitrate(bitrate_);

        std::string label = "display";
        Target currentTarget{};
        currentTarget.stream = request.stream;

        if (request.kind == SourceKind::Window) {
            const Window win = Window(request.source);
            XWindowAttributes attr{};
            bool minimized = false;
            // Only windows the list offers; the client cannot name anything else.
            const auto offered = x11util::clientWindowsStacking(dpy_);
            if (!win || std::find(offered.begin(), offered.end(), win) == offered.end() ||
                !isShareableWindow(dpy_, win, attr, minimized)) {
                state("ended", "That window is no longer available.");
                return;
            }
            if (minimized) {
                x11util::unminimizeWindow(dpy_, win);
                for (int i = 0; i < 40 && !stopping_; ++i) {
                    if (!x11util::isWindowMinimized(dpy_, win)) break;
                    std::this_thread::sleep_for(milliseconds(10));
                }
            }
            window_ = win;
            monitorIndex_ = -1;
            if (hasComposite_) {
                x11util::ErrorRegistry::instance().clear(dpy_);
                XCompositeRedirectWindow(dpy_, window_, CompositeRedirectAutomatic);
                XSync(dpy_, False);
                redirected_ = (x11util::ErrorRegistry::instance().last(dpy_) == 0);
            }
            keeper_.hold(dpy_, window_, request.keep);
            label = getWindowApp(dpy_, window_);
            int wx = 0, wy = 0, ww = 0, wh = 0;
            x11util::getWindowRootRect(dpy_, window_, wx, wy, ww, wh);
            currentTarget.window = uint32_t(window_);
            currentTarget.monitor = -1;
            currentTarget.x = wx;
            currentTarget.y = wy;
            currentTarget.width = ww;
            currentTarget.height = wh;
        } else {
            window_ = 0;
            if (x11util::isXWayland(dpy_)) {
                state("ended", "Whole displays can only be watched in an X11 session. This PC uses Wayland.");
                return;
            }
            const auto monitors = x11util::listMonitors(dpy_);
            if (request.source >= monitors.size()) {
                state("ended", "That display is no longer available.");
                return;
            }
            monitorIndex_ = int(request.source);
            monitorRect_ = monitors[request.source];
            currentTarget.window = 0;
            currentTarget.monitor = monitorIndex_;
            currentTarget.x = monitorRect_.x;
            currentTarget.y = monitorRect_.y;
            currentTarget.width = monitorRect_.width;
            currentTarget.height = monitorRect_.height;
        }

        active_ = true;
        opened_ = lastCapture_ = adapted_ = Clock::now();
        covered_ = false;
        key_ = true;
        hasFrame_ = false;
        fresh_ = false;
        prevFrame_.clear();
        {
            std::lock_guard<std::mutex> lock(targets_.mutex);
            targets_.bySession[session_] = currentTarget;
        }
        log_("Window video: " + client_ + " is watching " + label);
        state("streaming");
    }

    void closeCapture() {
        {
            std::lock_guard<std::mutex> lock(targets_.mutex);
            targets_.bySession.erase(session_);
        }
        if (dpy_ && window_ && redirected_) {
            x11util::ErrorRegistry::instance().clear(dpy_);
            XCompositeUnredirectWindow(dpy_, window_, CompositeRedirectAutomatic);
            XSync(dpy_, False);
            redirected_ = false;
        }
        active_ = false;
        window_ = 0;
        monitorIndex_ = -1;
        hasFrame_ = false;
        fresh_ = false;
        prevFrame_.clear();
    }

    bool captureFrame() {
        if (window_) {
            int wx = 0, wy = 0, ww = 0, wh = 0;
            bool viewable = false;
            if (!x11util::getWindowRootRect(dpy_, window_, wx, wy, ww, wh, &viewable) || !viewable ||
                ww <= 0 || wh <= 0)
                return false;

            if (ww != srcWidth_ || wh != srcHeight_) {
                srcWidth_ = ww;
                srcHeight_ = wh;
                resized_ = Clock::now();
                prevFrame_.clear();
            }
            {
                std::lock_guard<std::mutex> lock(targets_.mutex);
                auto it = targets_.bySession.find(session_);
                if (it != targets_.bySession.end()) {
                    it->second.x = wx;
                    it->second.y = wy;
                    it->second.width = ww;
                    it->second.height = wh;
                }
            }

            XWindowAttributes attributes{};
            if (!XGetWindowAttributes(dpy_, window_, &attributes)) return false;
            Visual* const visual = attributes.visual;
            const unsigned visualDepth = unsigned(attributes.depth);
            bool ok = false;
            if (hasComposite_ && redirected_) {
                x11util::ErrorRegistry::instance().clear(dpy_);
                Pixmap pixmap = XCompositeNameWindowPixmap(dpy_, window_);
                XSync(dpy_, False);
                if (pixmap && x11util::ErrorRegistry::instance().last(dpy_) == 0) {
                    Window rootRet = None;
                    int px = 0, py = 0;
                    unsigned int pw = 0, ph = 0, border = 0, depth = 0;
                    if (XGetGeometry(dpy_, pixmap, &rootRet, &px, &py, &pw, &ph, &border, &depth) &&
                        pw > 0 && ph > 0) {
                        const int gw = std::min(ww, int(pw));
                        const int gh = std::min(wh, int(ph));
                        ok = grabber_.grab(pixmap, visual, visualDepth, 0, 0, gw, gh, frame_, frameStride_);
                        if (ok) {
                            srcWidth_ = gw;
                            srcHeight_ = gh;
                        }
                    }
                    XFreePixmap(dpy_, pixmap);
                }
            }
            if (!ok) {
                // Fallback when composite pixmap is unavailable (e.g., Xvfb without compositor).
                ok = grabber_.grab(window_, visual, visualDepth, 0, 0, ww, wh, frame_, frameStride_);
            }
            // Partly off the screen without Composite. Never otherwise: a window that has just closed
            // would show whatever is behind it.
            if (!ok && !redirected_) {
                const int screenW = DisplayWidth(dpy_, DefaultScreen(dpy_));
                const int screenH = DisplayHeight(dpy_, DefaultScreen(dpy_));
                const int rx = std::clamp(wx, 0, std::max(0, screenW - 1));
                const int ry = std::clamp(wy, 0, std::max(0, screenH - 1));
                const int rw = std::min(ww, screenW - rx);
                const int rh = std::min(wh, screenH - ry);
                if (rw > 0 && rh > 0) {
                    ok = grabRoot(rx, ry, rw, rh) &&
                         x11util::getWindowRootRect(dpy_, window_, wx, wy, ww, wh, &viewable) && viewable;
                    if (ok) {
                        wx = rx;
                        wy = ry;
                        srcWidth_ = rw;
                        srcHeight_ = rh;
                    }
                }
            }
            if (ok) {
                overlayCursor(dpy_, hasFixes_, frame_, srcWidth_, srcHeight_, frameStride_, wx, wy);
            }
            return ok;
        }

        // Monitor capture from root window.
        const auto monitors = x11util::listMonitors(dpy_);
        if (monitorIndex_ < 0 || size_t(monitorIndex_) >= monitors.size()) return false;
        monitorRect_ = monitors[size_t(monitorIndex_)];
        if (monitorRect_.width != srcWidth_ || monitorRect_.height != srcHeight_) {
            srcWidth_ = monitorRect_.width;
            srcHeight_ = monitorRect_.height;
            resized_ = Clock::now();
            prevFrame_.clear();
        }
        {
            std::lock_guard<std::mutex> lock(targets_.mutex);
            auto it = targets_.bySession.find(session_);
            if (it != targets_.bySession.end()) {
                it->second.x = monitorRect_.x;
                it->second.y = monitorRect_.y;
                it->second.width = monitorRect_.width;
                it->second.height = monitorRect_.height;
            }
        }
        const bool ok = grabRoot(monitorRect_.x, monitorRect_.y, monitorRect_.width, monitorRect_.height);
        if (ok) {
            overlayCursor(dpy_, hasFixes_, frame_, srcWidth_, srcHeight_, frameStride_,
                          monitorRect_.x, monitorRect_.y);
        }
        return ok;
    }

    bool grabRoot(int x, int y, int width, int height) {
        const int screen = DefaultScreen(dpy_);
        return grabber_.grab(RootWindow(dpy_, screen), DefaultVisual(dpy_, screen), unsigned(DefaultDepth(dpy_, screen)),
                             x, y, width, height, frame_, frameStride_);
    }

    bool frameChanged() const {
        return frame_.size() != prevFrame_.size() ||
               std::memcmp(frame_.data(), prevFrame_.data(), frame_.size()) != 0;
    }

    bool encodeLatest() {
        const auto [wantW, wantH] = encodedSize(srcWidth_, srcHeight_, limits_);
        const bool differs = wantW != encWidth_ || wantH != encHeight_;
        const bool settled = key_ || Clock::now() - resized_ >= milliseconds(300);
        if (!encoder_.isOpen() || (differs && settled)) {
            encWidth_ = wantW;
            encHeight_ = wantH;
            std::string error;
            if (!encoder_.open(unsigned(encWidth_), unsigned(encHeight_), limits_.fps, bitrate_, error)) {
                log_("Window video: " + error);
                state("error", error);
                return false;
            }
            key_ = true;
            opened_ = Clock::now();
            if (loggedEncoder_ != encoder_.name()) {
                loggedEncoder_ = encoder_.name();
                log_("Window video encoder: " + loggedEncoder_ + " (software)");
            }
        }

        const bool still = !fresh_;
        const auto now = Clock::now();
        lastEncode_ = now;
        fresh_ = false;
        std::vector<H264Encoder::Output> frames;
        const auto timeMs = std::chrono::duration_cast<milliseconds>(now - started_).count();
        if (!encoder_.encodeBgra(frame_.data(), srcWidth_, srcHeight_, frameStride_, key_, timeMs, frames)) {
            encoder_.close();
            if (++failures_ > 3) {
                state("error", "The PC's video encoder stopped working.");
                return false;
            }
            key_ = true;
            return true;
        }
        key_ = false;
        if (!frames.empty()) failures_ = 0;
        for (const auto& f : frames)
            if (!sendFrame(f, still)) return false;
        return true;
    }

    bool sendFrame(const H264Encoder::Output& frame, bool still) {
        VideoProtocol::FrameInfo info;
        info.stream = request_.stream;
        info.number = ++number_;
        info.width = uint16_t(encWidth_);
        info.height = uint16_t(encHeight_);
        info.sourceWidth = uint16_t(std::min(srcWidth_, 65535));
        info.sourceHeight = uint16_t(std::min(srcHeight_, 65535));
        info.key = frame.key;
        const auto age = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - capturedAt_).count() / 100;
        if (!still) info.age = uint16_t(std::min(std::max(age, decltype(age)(1)), decltype(age)(65535)));
        size_t sent = 0;
        return VideoProtocol::packetize(info, frame.bytes.data(), frame.bytes.size(),
                                        [&](const uint8_t* data, size_t length) {
            // Spread large frames so they neither overflow Wi-Fi queues nor delay audio.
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
    std::atomic<bool> stopping_{false}, finished_{false}, repeat_{false};
    std::atomic<uint32_t> keyStream_{0}, raiseStream_{0};
    std::unique_ptr<VideoProtocol::Request> pending_;

    // Worker-thread state.
    Display* dpy_ = nullptr;
    bool hasComposite_ = false;
    bool hasFixes_ = false;
    bool redirected_ = false;
    bool active_ = false;
    VideoProtocol::Request request_;
    Profile limits_ = baseProfile(VideoProtocol::Quality::Balanced);
    Window window_ = 0;
    int monitorIndex_ = -1;
    x11util::MonitorInfo monitorRect_{};
    X11FrameGrabber grabber_;
    std::vector<uint8_t> frame_;
    std::vector<uint8_t> prevFrame_;
    int frameStride_ = 0;
    int srcWidth_ = 0, srcHeight_ = 0;
    int encWidth_ = 0, encHeight_ = 0;
    H264Encoder encoder_;
    WindowKeeper keeper_;
    std::string loggedEncoder_;
    Clock::time_point started_ = Clock::now(), lastEncode_{}, resized_{}, capturedAt_{}, lastCapture_{};
    Clock::time_point opened_{}, adapted_{}, lastState_{}, coverChecked_{};
    std::string state_, message_;
    unsigned bitrate_ = 0;
    bool hasFrame_ = false, fresh_ = false, key_ = true, covered_ = false, gone_ = false;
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

WindowStreamHost::~WindowStreamHost() { stop(); }

bool WindowStreamHost::supported() {
    x11util::ScopedDisplay display;
    return bool(display);
}

std::vector<WindowStreamHost::Source> WindowStreamHost::sources() {
    std::vector<Source> list;
    x11util::ScopedDisplay display;
    if (!display) return list;
    Display* dpy = display.get();

    const auto windows = x11util::clientWindowsStacking(dpy);
    std::set<Window> seen;
    for (Window win : windows) {
        if (!win || !seen.insert(win).second) continue;
        XWindowAttributes attr{};
        bool minimized = false;
        if (!isShareableWindow(dpy, win, attr, minimized)) continue;
        const std::string title = getWindowTitle(dpy, win);
        if (title.empty()) continue;
        const std::string app = getWindowApp(dpy, win);
        list.push_back({SourceKind::Window, uint32_t(win),
                        LinuxPlatform::wide(app), LinuxPlatform::wide(title),
                        minimized, attr.width, attr.height});
    }

    // Not z-order: the list must not reshuffle whenever focus changes on the PC.
    std::sort(list.begin(), list.end(), [](const Source& a, const Source& b) {
        const int order = compareWideCaseInsensitive(a.app, b.app);
        return order ? order < 0 : a.id < b.id;
    });

    if (x11util::isXWayland(dpy)) return list;
    const auto monitors = x11util::listMonitors(dpy);
    for (size_t i = 0; i < monitors.size(); ++i) {
        list.push_back({SourceKind::Monitor, uint32_t(i), L"Display",
                        L"Display " + std::to_wstring(i + 1) + (monitors[i].primary ? L" (main)" : L""),
                        false, monitors[i].width, monitors[i].height});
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
    for (size_t i = 0; i < pages.size(); ++i)
        pages[i] = "{\"type\":\"windows\",\"list\":" + std::to_string(list) + ",\"page\":" + std::to_string(i) +
                   ",\"pages\":" + std::to_string(pages.size()) + ",\"windows\":[" + pages[i] + "]}";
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
                    const auto json = stateJson(stream, "denied", "Video sharing is turned off on the PC.");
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
        send_(item.session, VideoProtocol::controlType,
              reinterpret_cast<const uint8_t*>(json.data()), json.size());
    };
    auto found = viewers_.find(item.session);
    auto& newest = newest_[item.session];
    const auto stream = item.request.stream;
    if (!allowed_.load(std::memory_order_acquire)) {
        if (item.request.op == VideoProtocol::Op::Stop) {
            if (stream >= newest) newest = stream;
        } else if (item.request.op != VideoProtocol::Op::Keyframe) {
            text(stateJson(stream, "denied", "Video sharing is turned off on the PC."));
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
                text(stateJson(item.request.stream, "error", "Two devices are already watching this PC."));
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
