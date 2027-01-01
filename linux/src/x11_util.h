#pragma once
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace x11util {

inline void ensureThreads() {
    static std::once_flag once;
    std::call_once(once, [] { XInitThreads(); });
}

struct ErrorRegistry {
    std::mutex mutex;
    std::map<Display*, int> errors;
    XErrorHandler previous = nullptr;
    bool installed = false;

    static ErrorRegistry& instance() {
        static ErrorRegistry reg;
        return reg;
    }

    static int handler(Display* dpy, XErrorEvent* ev) {
        auto& reg = instance();
        XErrorHandler prev = nullptr;
        {
            std::lock_guard<std::mutex> lock(reg.mutex);
            auto it = reg.errors.find(dpy);
            if (it != reg.errors.end()) {
                it->second = ev ? ev->error_code : 1;
                return 0;
            }
            prev = reg.previous;
        }
        return prev ? prev(dpy, ev) : 0;
    }

    void attach(Display* dpy) {
        if (!dpy) return;
        std::lock_guard<std::mutex> lock(mutex);
        if (!installed) {
            previous = XSetErrorHandler(handler);
            installed = true;
        }
        errors[dpy] = 0;
    }

    void detach(Display* dpy) {
        if (!dpy) return;
        std::lock_guard<std::mutex> lock(mutex);
        errors.erase(dpy);
    }

    void clear(Display* dpy) {
        if (!dpy) return;
        std::lock_guard<std::mutex> lock(mutex);
        auto it = errors.find(dpy);
        if (it != errors.end()) it->second = 0;
    }

    int last(Display* dpy) {
        if (!dpy) return 0;
        std::lock_guard<std::mutex> lock(mutex);
        auto it = errors.find(dpy);
        return it == errors.end() ? 0 : it->second;
    }
};

class ScopedDisplay {
public:
    ScopedDisplay() {
        ensureThreads();
        dpy_ = XOpenDisplay(nullptr);
        if (dpy_) ErrorRegistry::instance().attach(dpy_);
    }
    ~ScopedDisplay() {
        if (dpy_) {
            XSync(dpy_, False);
            ErrorRegistry::instance().detach(dpy_);
            XCloseDisplay(dpy_);
        }
    }
    ScopedDisplay(const ScopedDisplay&) = delete;
    ScopedDisplay& operator=(const ScopedDisplay&) = delete;

    Display* get() const { return dpy_; }
    explicit operator bool() const { return dpy_ != nullptr; }

    void clearError() const { ErrorRegistry::instance().clear(dpy_); }
    int syncError() const {
        if (!dpy_) return 1;
        XSync(dpy_, False);
        return ErrorRegistry::instance().last(dpy_);
    }
    int lastError() const { return ErrorRegistry::instance().last(dpy_); }

private:
    Display* dpy_ = nullptr;
};

struct MonitorInfo {
    int x = 0, y = 0, width = 0, height = 0;
    bool primary = false;
};

inline std::vector<MonitorInfo> listMonitors(Display* dpy) {
    std::vector<MonitorInfo> result;
    if (!dpy) return result;
    const int screen = DefaultScreen(dpy);
    const Window root = RootWindow(dpy, screen);

    int rrEvent = 0, rrError = 0;
    if (XRRQueryExtension(dpy, &rrEvent, &rrError)) {
        int nMonitors = 0;
        XRRMonitorInfo* monitors = XRRGetMonitors(dpy, root, True, &nMonitors);
        if (monitors && nMonitors > 0) {
            for (int i = 0; i < nMonitors; ++i) {
                if (monitors[i].width > 0 && monitors[i].height > 0) {
                    result.push_back({monitors[i].x, monitors[i].y,
                                      monitors[i].width, monitors[i].height,
                                      monitors[i].primary != 0});
                }
            }
            XRRFreeMonitors(monitors);
        } else {
            if (monitors) XRRFreeMonitors(monitors);
            XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
            if (res) {
                const RROutput primaryOut = XRRGetOutputPrimary(dpy, root);
                for (int i = 0; i < res->ncrtc; ++i) {
                    XRRCrtcInfo* crtc = XRRGetCrtcInfo(dpy, res, res->crtcs[i]);
                    if (crtc) {
                        if (crtc->width > 0 && crtc->height > 0 && crtc->noutput > 0) {
                            bool isPrimary = false;
                            for (int o = 0; o < crtc->noutput; ++o)
                                if (crtc->outputs[o] == primaryOut) isPrimary = true;
                            result.push_back({crtc->x, crtc->y, int(crtc->width), int(crtc->height), isPrimary});
                        }
                        XRRFreeCrtcInfo(crtc);
                    }
                }
                XRRFreeScreenResources(res);
            }
        }
    }

    if (result.empty()) {
        const int w = DisplayWidth(dpy, screen);
        const int h = DisplayHeight(dpy, screen);
        if (w > 0 && h > 0) result.push_back({0, 0, w, h, true});
    }
    return result;
}

inline std::vector<Atom> getAtomListProperty(Display* dpy, Window win, Atom prop) {
    std::vector<Atom> out;
    if (!dpy || !win || prop == None) return out;
    Atom actualType = None;
    int actualFormat = 0;
    unsigned long nItems = 0, bytesAfter = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(dpy, win, prop, 0, 1024, False, XA_ATOM,
                           &actualType, &actualFormat, &nItems, &bytesAfter, &data) == Success && data) {
        if (actualType == XA_ATOM && actualFormat == 32) {
            auto* atoms = reinterpret_cast<Atom*>(data);
            out.assign(atoms, atoms + nItems);
        }
        XFree(data);
    }
    return out;
}

inline std::vector<Window> getWindowListProperty(Display* dpy, Window win, Atom prop) {
    std::vector<Window> out;
    if (!dpy || !win || prop == None) return out;
    Atom actualType = None;
    int actualFormat = 0;
    unsigned long nItems = 0, bytesAfter = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(dpy, win, prop, 0, 4096, False, XA_WINDOW,
                           &actualType, &actualFormat, &nItems, &bytesAfter, &data) == Success && data) {
        if (actualType == XA_WINDOW && actualFormat == 32) {
            auto* wins = reinterpret_cast<Window*>(data);
            out.assign(wins, wins + nItems);
        }
        XFree(data);
    }
    return out;
}

inline bool hasAtom(const std::vector<Atom>& list, Atom needle) {
    return needle != None && std::find(list.begin(), list.end(), needle) != list.end();
}

inline bool windowHasState(Display* dpy, Window win, Atom stateAtom) {
    if (!dpy || !win || stateAtom == None) return false;
    const Atom netWmState = XInternAtom(dpy, "_NET_WM_STATE", False);
    return hasAtom(getAtomListProperty(dpy, win, netWmState), stateAtom);
}

inline bool isWindowMinimized(Display* dpy, Window win) {
    if (!dpy || !win) return false;
    const Atom hidden = XInternAtom(dpy, "_NET_WM_STATE_HIDDEN", False);
    if (windowHasState(dpy, win, hidden)) return true;

    const Atom wmState = XInternAtom(dpy, "WM_STATE", False);
    Atom actualType = None;
    int actualFormat = 0;
    unsigned long nItems = 0, bytesAfter = 0;
    unsigned char* data = nullptr;
    bool iconic = false;
    if (XGetWindowProperty(dpy, win, wmState, 0, 2, False, wmState,
                           &actualType, &actualFormat, &nItems, &bytesAfter, &data) == Success && data) {
        if (actualFormat == 32 && nItems >= 1) {
            const long state = *reinterpret_cast<long*>(data);
            iconic = (state == IconicState);
        }
        XFree(data);
    }
    return iconic;
}

// Returns bottom-to-top stacking order of top-level client windows.
inline std::vector<Window> clientWindowsStacking(Display* dpy, bool* fromEwmh = nullptr) {
    const Window root = DefaultRootWindow(dpy);
    const Atom stacking = XInternAtom(dpy, "_NET_CLIENT_LIST_STACKING", False);
    auto list = getWindowListProperty(dpy, root, stacking);
    if (!list.empty()) {
        if (fromEwmh) *fromEwmh = true;
        return list;
    }
    const Atom clientList = XInternAtom(dpy, "_NET_CLIENT_LIST", False);
    list = getWindowListProperty(dpy, root, clientList);
    if (!list.empty()) {
        if (fromEwmh) *fromEwmh = true;
        return list;
    }
    if (fromEwmh) *fromEwmh = false;
    Window rootRet = None, parentRet = None;
    Window* children = nullptr;
    unsigned int nChildren = 0;
    if (XQueryTree(dpy, root, &rootRet, &parentRet, &children, &nChildren) && children) {
        list.assign(children, children + nChildren);
        XFree(children);
    }
    return list;
}

inline bool getWindowRootRect(Display* dpy, Window win, int& x, int& y, int& width, int& height,
                              bool* viewable = nullptr) {
    if (!dpy || !win) return false;
    ErrorRegistry::instance().clear(dpy);
    XWindowAttributes attr{};
    if (!XGetWindowAttributes(dpy, win, &attr) || ErrorRegistry::instance().last(dpy) != 0)
        return false;
    if (viewable) *viewable = (attr.map_state == IsViewable);
    if (attr.width <= 0 || attr.height <= 0) return false;
    int rootX = 0, rootY = 0;
    Window child = None;
    const Window root = DefaultRootWindow(dpy);
    if (!XTranslateCoordinates(dpy, win, root, 0, 0, &rootX, &rootY, &child))
        return false;
    x = rootX;
    y = rootY;
    width = attr.width;
    height = attr.height;
    return true;
}

inline void sendNetWmState(Display* dpy, Window win, long action, Atom prop1, Atom prop2 = None) {
    if (!dpy || !win || prop1 == None) return;
    XEvent ev{};
    ev.xclient.type = ClientMessage;
    ev.xclient.window = win;
    ev.xclient.message_type = XInternAtom(dpy, "_NET_WM_STATE", False);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = action; // 0 = remove, 1 = add, 2 = toggle
    ev.xclient.data.l[1] = long(prop1);
    ev.xclient.data.l[2] = long(prop2);
    ev.xclient.data.l[3] = 2; // source indication: pager/tool
    XSendEvent(dpy, DefaultRootWindow(dpy), False,
               SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XFlush(dpy);
}

inline void unminimizeWindow(Display* dpy, Window win) {
    if (!dpy || !win) return;
    const Atom hidden = XInternAtom(dpy, "_NET_WM_STATE_HIDDEN", False);
    sendNetWmState(dpy, win, 0, hidden);
    XMapWindow(dpy, win);
    XFlush(dpy);
}

inline void raiseWindowToTop(Display* dpy, Window win) {
    if (!dpy || !win) return;
    unminimizeWindow(dpy, win);
    XRaiseWindow(dpy, win);
    // Also send _NET_ACTIVE_WINDOW so EWMH window managers bring it above other windows.
    XEvent ev{};
    ev.xclient.type = ClientMessage;
    ev.xclient.window = win;
    ev.xclient.message_type = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = 2; // pager/tool
    ev.xclient.data.l[1] = CurrentTime;
    XSendEvent(dpy, DefaultRootWindow(dpy), False,
               SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XFlush(dpy);
}

// XWayland shows a program only other X11 programs: whole displays are black there, and mouse
// input does not reach the rest of the desktop.
inline bool isXWayland(Display* dpy) {
    if (!dpy) return false;
    int opcode = 0, event = 0, error = 0;
    if (XQueryExtension(dpy, "XWAYLAND", &opcode, &event, &error)) return true;
    bool found = false;
    if (!XRRQueryExtension(dpy, &event, &error)) return false;
    // Before 23.1 only the names of its displays give it away.
    if (XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, DefaultRootWindow(dpy))) {
        for (int i = 0; i < res->noutput && !found; ++i)
            if (XRROutputInfo* output = XRRGetOutputInfo(dpy, res, res->outputs[i])) {
                found = output->name && !std::strncmp(output->name, "XWAYLAND", 8);
                XRRFreeOutputInfo(output);
            }
        XRRFreeScreenResources(res);
    }
    return found;
}

inline bool getWindowPid(Display* dpy, Window win, unsigned long& pid) {
    if (!dpy || !win) return false;
    const Atom netWmPid = XInternAtom(dpy, "_NET_WM_PID", False);
    Atom actualType = None;
    int actualFormat = 0;
    unsigned long nItems = 0, bytesAfter = 0;
    unsigned char* data = nullptr;
    bool ok = false;
    if (XGetWindowProperty(dpy, win, netWmPid, 0, 1, False, XA_CARDINAL,
                           &actualType, &actualFormat, &nItems, &bytesAfter, &data) == Success && data) {
        if (actualFormat == 32 && nItems >= 1) {
            pid = *reinterpret_cast<unsigned long*>(data);
            ok = true;
        }
        XFree(data);
    }
    return ok;
}

} // namespace x11util
