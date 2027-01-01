#include "window_stream.h"
#include "h264_encoder.h"
#include <d3d11_4.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <set>

namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
namespace capture = winrt::Windows::Graphics::Capture;
namespace directx = winrt::Windows::Graphics::DirectX;
using VideoProtocol::Quality;
using VideoProtocol::SourceKind;

// Shared with Windows' capture callbacks, which may still be running after they are revoked.
struct CaptureEvents {
    const HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~CaptureEvents() { CloseHandle(wake); }
};

// ASCII-only JSON text, so every client's string bridge can carry it unchanged.
std::string jsonText(const std::wstring& text, size_t limit) {
    std::string out;
    size_t length = (std::min)(text.size(), limit);
    if (length && length < text.size() && IS_HIGH_SURROGATE(text[length - 1])) --length;
    for (size_t i = 0; i < length; ++i) {
        const wchar_t c = text[i];
        if (c == L'"' || c == L'\\') { out += '\\'; out += char(c); }
        else if (c >= 0x20 && c < 0x7f) out += char(c);
        else {
            char escaped[8];
            snprintf(escaped, sizeof(escaped), "\\u%04x", unsigned(c));
            out += escaped;
        }
    }
    return out;
}

std::string stateJson(uint32_t stream, const char* state, const std::string& message) {
    return "{\"type\":\"state\",\"stream\":" + std::to_string(stream) + ",\"state\":\"" + state +
           "\",\"message\":\"" + message + "\"}";
}

std::wstring appName(HWND window) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process);
    if (!handle) return L"Windows";
    wchar_t path[MAX_PATH]{};
    DWORD size = MAX_PATH;
    const bool ok = QueryFullProcessImageNameW(handle, 0, path, &size) != 0;
    CloseHandle(handle);
    std::wstring name = ok ? path : L"Windows";
    name = name.substr(name.find_last_of(L"\\/") + 1);
    const auto dot = name.rfind(L'.');
    return dot == std::wstring::npos ? name : name.substr(0, dot);
}

bool isShareable(HWND window) {
    if (!IsWindowVisible(window) || GetAncestor(window, GA_ROOT) != window || window == GetShellWindow()) return false;
    const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if ((style & WS_EX_TOOLWINDOW) || (GetWindow(window, GW_OWNER) && !(style & WS_EX_APPWINDOW))) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return false;
    // Windows that opted out of capture would only show black.
    DWORD affinity = WDA_NONE;
    return !(GetWindowDisplayAffinity(window, &affinity) && affinity != WDA_NONE);
}

BOOL CALLBACK collectWindow(HWND window, LPARAM parameter) {
    if (!isShareable(window)) return TRUE;
    wchar_t title[256]{};
    // GetWindowText would wait for this program's own GUI thread, which can be waiting for us.
    if (!InternalGetWindowText(window, title, 256)) return TRUE;
    auto& list = *reinterpret_cast<std::vector<WindowStreamHost::Source>*>(parameter);
    // Window handles are significant only in their low 32 bits.
    RECT bounds{};
    WINDOWPLACEMENT placement{sizeof(placement)};
    const bool minimized = IsIconic(window) != 0;
    if (minimized && GetWindowPlacement(window, &placement)) bounds = placement.rcNormalPosition;
    else GetWindowRect(window, &bounds);
    list.push_back({SourceKind::Window, uint32_t(reinterpret_cast<uintptr_t>(window)), appName(window), title,
                    minimized, int(bounds.right - bounds.left), int(bounds.bottom - bounds.top)});
    return TRUE;
}

BOOL CALLBACK collectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM parameter) {
    reinterpret_cast<std::vector<HMONITOR>*>(parameter)->push_back(monitor);
    return TRUE;
}
std::vector<HMONITOR> monitors() {
    std::vector<HMONITOR> list;
    EnumDisplayMonitors(nullptr, nullptr, collectMonitor, reinterpret_cast<LPARAM>(&list));
    return list;
}

// Undoes minimizing without taking keyboard focus from whoever is using the PC.
void restore(HWND window) {
    WINDOWPLACEMENT placement{sizeof(placement)};
    const bool maximized = GetWindowPlacement(window, &placement) && (placement.flags & WPF_RESTORETOMAXIMIZED);
    ShowWindowAsync(window, maximized ? SW_RESTORE : SW_SHOWNOACTIVATE);
}

// Holds a watched window on top, optionally on another monitor, so that nothing done on the PC
// covers or minimizes it by accident. Puts it back when released.
class WindowKeeper {
public:
    ~WindowKeeper() { release(); }
    void hold(HWND window, unsigned keep) {
        if (window == window_ && keep == keep_) return;
        if (window != window_ || !keep) release();
        if (!window || !keep) return;
        if (!window_) {
            // With two viewers the first one is in charge; otherwise neither knows the way back.
            // The second one takes over once the first is gone.
            {
                std::lock_guard<std::mutex> lock(mutex());
                if (!held().insert(window).second) {
                    waiting_ = window;
                    waitingKeep_ = keep;
                    return;
                }
            }
            window_ = window;
            wasTopmost_ = topmost();
            home_ = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
            WINDOWPLACEMENT placement{sizeof(placement)};
            // Still minimized if its app is slow to react; its own position is then off-screen.
            if (IsIconic(window) && GetWindowPlacement(window, &placement)) from_ = placement.rcNormalPosition;
            else GetWindowRect(window, &from_);
            moved_ = nullptr;
        }
        keep_ = keep;
        const auto list = monitors();
        const HMONITOR wanted = keep >= 2 && keep - 2 < list.size() ? list[keep - 2] : home_;
        if (wanted == home_) {
            if (moved_) place(from_);
            moved_ = nullptr;
        } else {
            const RECT source = workArea(home_), target = workArea(wanted);
            RECT to{};
            if (IsZoomed(window)) {
                // Maximized windows overhang their monitor by an invisible border.
                to = {target.left + from_.left - source.left, target.top + from_.top - source.top,
                      target.right + from_.right - source.right, target.bottom + from_.bottom - source.bottom};
            } else {
                const LONG width = (std::min)(from_.right - from_.left, target.right - target.left);
                const LONG height = (std::min)(from_.bottom - from_.top, target.bottom - target.top);
                to.left = target.left + (target.right - target.left - width) / 2;
                to.top = target.top + (target.bottom - target.top - height) / 2;
                to.right = to.left + width;
                to.bottom = to.top + height;
            }
            place(to);
            moved_ = wanted;
        }
        order(HWND_TOPMOST);
    }
    // Undoes minimizing or another program taking the top place.
    void check() {
        const auto now = std::chrono::steady_clock::now();
        if (now - checked_ < std::chrono::milliseconds(300)) return;
        checked_ = now;
        if (waiting_ && IsWindow(waiting_)) hold(waiting_, waitingKeep_);
        if (!window_ || !IsWindow(window_)) return;
        if (IsIconic(window_)) restore(window_);
        else if (!topmost()) order(HWND_TOPMOST);
    }
    void release() {
        waiting_ = nullptr;
        if (!window_) return;
        if (IsWindow(window_)) {
            if (!wasTopmost_) order(HWND_NOTOPMOST);
            WINDOWPLACEMENT placement{sizeof(placement)};
            // Minimized: decide where it will reappear.
            if (moved_ && IsIconic(window_) && GetWindowPlacement(window_, &placement) &&
                MonitorFromRect(&placement.rcNormalPosition, MONITOR_DEFAULTTONEAREST) == moved_) {
                placement.rcNormalPosition = from_;
                placement.showCmd = SW_SHOWMINNOACTIVE;
                placement.flags |= WPF_ASYNCWINDOWPLACEMENT;
                SetWindowPlacement(window_, &placement);
            }
            // Someone who dragged it elsewhere meanwhile wants it there.
            if (moved_ && !IsIconic(window_) && MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST) == moved_)
                place(from_);
        }
        std::lock_guard<std::mutex> lock(mutex());
        held().erase(window_);
        window_ = nullptr;
        keep_ = 0;
    }

private:
    static std::mutex& mutex() { static std::mutex value; return value; }
    static std::set<HWND>& held() { static std::set<HWND> value; return value; }
    static RECT workArea(HMONITOR monitor) {
        MONITORINFO info{sizeof(info)};
        GetMonitorInfoW(monitor, &info);
        return info.rcWork;
    }
    bool topmost() const { return (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; }
    void order(HWND after) const {
        SetWindowPos(window_, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    }
    void place(const RECT& to) const {
        SetWindowPos(window_, nullptr, to.left, to.top, to.right - to.left, to.bottom - to.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    }

    HWND window_ = nullptr;
    unsigned keep_ = 0;
    HWND waiting_ = nullptr; // what another viewer holds and this one wants as well
    unsigned waitingKeep_ = 0;
    bool wasTopmost_ = false;
    HMONITOR home_ = nullptr;  // the monitor it came from
    HMONITOR moved_ = nullptr; // the monitor it was moved to, if any
    RECT from_{}; // where it was at first
    std::chrono::steady_clock::time_point checked_{};
};

// Whether other windows hide this one completely. Chromium apps such as Discord then stop
// drawing, which looks like a frozen stream.
bool isCovered(HWND window) {
    RECT area{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &area, sizeof(area)))) return false;
    HRGN visible = CreateRectRgnIndirect(&area);
    int state = SIMPLEREGION;
    for (HWND above = GetWindow(window, GW_HWNDPREV); above && state != NULLREGION; above = GetWindow(above, GW_HWNDPREV)) {
        DWORD cloaked = 0;
        const auto style = GetWindowLongPtrW(above, GWL_EXSTYLE);
        if (!IsWindowVisible(above) || IsIconic(above) || (style & (WS_EX_TRANSPARENT | WS_EX_LAYERED)) ||
            (SUCCEEDED(DwmGetWindowAttribute(above, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked))
            continue;
        RECT other{};
        if (FAILED(DwmGetWindowAttribute(above, DWMWA_EXTENDED_FRAME_BOUNDS, &other, sizeof(other)))) continue;
        HRGN covering = CreateRectRgnIndirect(&other);
        state = CombineRgn(visible, visible, covering, RGN_DIFF);
        DeleteObject(covering);
    }
    DeleteObject(visible);
    return state == NULLREGION;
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

SIZE encodedSize(SIZE source, const Profile& limits) {
    double boxWidth = limits.width, boxHeight = limits.height;
    if (source.cy > source.cx) std::swap(boxWidth, boxHeight);
    const double scale = (std::min)({1.0, boxWidth / source.cx, boxHeight / source.cy});
    // The client restores the exact aspect ratio, so rounding to whole macroblocks is invisible.
    const auto align = [scale](LONG value) {
        return LONG((std::max)(160.0, std::round(value * scale / 16.0) * 16.0));
    };
    return {align(source.cx), align(source.cy)};
}
} // namespace

class WindowStreamHost::Viewer {
public:
    Viewer(uint64_t session, std::string client, const Send& send, const Log& log, Targets& targets)
        : session_(session), client_(std::move(client)), send_(send), log_(log), targets_(targets),
          thread_([this] { run(); }) {}
    ~Viewer() {
        stopping_ = true;
        SetEvent(events_->wake);
        thread_.join();
    }
    // False when this viewer has just ended; the caller then creates another.
    bool start(const VideoProtocol::Request& request) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (finished_) return false;
            pending_ = std::make_unique<VideoProtocol::Request>(request);
        }
        SetEvent(events_->wake);
        return true;
    }
    void keyframe(uint32_t stream) {
        keyStream_ = stream;
        SetEvent(events_->wake);
    }
    void raise(uint32_t stream) {
        raiseStream_ = stream;
        SetEvent(events_->wake);
    }
    // The client repeated its request: it may have missed the answer.
    void repeat() { repeat_ = true; }
    bool finished() const { return finished_; }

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
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        const bool media = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
        for (;;) {
            try {
                loop();
            } catch (const winrt::hresult_error& error) {
                char text[64];
                snprintf(text, sizeof(text), "Capture failed (0x%08X).", unsigned(error.code().value));
                log_("Window video: " + std::string(text));
                state("error", text);
            } catch (const std::exception&) {
                state("error", "Capture failed.");
            }
            {
                // Before the slow cleanup, so that a new request meanwhile creates a new viewer.
                std::lock_guard<std::mutex> lock(mutex_);
                if (!pending_ || stopping_) finished_ = true;
            }
            closeCapture();
            keeper_.release();
            encoder_.close();
            releaseDevice();
            if (finished_) break;
            gone_ = false;
            failures_ = 0;
        }
        if (media) MFShutdown();
        winrt::uninit_apartment();
    }

    void loop() {
        auto nextDue = Clock::now();
        // Captured frames jitter around the display refresh, so one may be sent slightly early.
        // Due times still advance evenly, which holds the average for rates that do not divide
        // the monitor's, such as 90 from 240 Hz.
        constexpr auto early = std::chrono::microseconds(2000);
        while (!stopping_ && !gone_) {
            // A fresh picture inside the frame interval waits only for its slot.
            const auto wait = std::chrono::ceil<std::chrono::microseconds>(nextDue - early - Clock::now());
            if (!fresh_) WaitForSingleObject(events_->wake, 100);
            else if (wait.count() > 0) waitFor(wait);
            if (stopping_) return;

            std::unique_ptr<VideoProtocol::Request> next;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                next.swap(pending_);
            }
            if (next) open(*next);
            if (!session3d_) {
                if (ended()) return;
                continue;
            }
            // The Closed event needs a dispatcher queue on some Windows versions, so also check.
            if (*captureClosed_ || (window_ && !IsWindow(window_))) {
                closeCapture();
                state("ended", "That window was closed.");
                continue;
            }
            const auto now = Clock::now();
            if (raiseStream_.exchange(0) == request_.stream && window_) raiseWindow();
            receiveFrame();
            keeper_.check();
            updateState(now);
            if (keyStream_.exchange(0) == request_.stream && !key_) {
                key_ = true;
                // An unrepairable loss makes the client ask, so send less for a while. Requests
                // while its decoder starts, or repeated for the same loss, say nothing new.
                if (now - opened_ > std::chrono::seconds(2) && now - adapted_ > std::chrono::seconds(1))
                    adaptBitrate(bitrate_ * 7 / 10, now);
            } else if (bitrate_ < limits_.bitrate && now - adapted_ > std::chrono::seconds(8)) {
                adaptBitrate(bitrate_ * 5 / 4, now);
            }
            // Repeating a still picture refines it and lets the client detect a lost last frame.
            const bool idle = now - lastEncode_ >= milliseconds(250);
            if (!latest_ || !(key_ || idle || (fresh_ && now >= nextDue - early))) continue;
            if (fresh_) nextDue = (std::max)(nextDue, now - early) + std::chrono::microseconds(1000000 / limits_.fps);
            if (!encodeLatest()) return;
        }
    }

    // With nothing left to capture, ends the viewer unless another request is already waiting.
    bool ended() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_) return false;
        finished_ = true;
        return true;
    }

    void updateState(Clock::time_point now) {
        const char* next = "streaming";
        const char* message = "";
        if (window_ && IsIconic(window_)) {
            next = "minimized";
            message = "The window is minimized on the PC.";
        } else if (window_ && now - lastCapture_ > std::chrono::seconds(2)) {
            // Checked rarely: only a picture that stopped changing can be a covered window.
            if (now - coverChecked_ > std::chrono::seconds(1)) {
                coverChecked_ = now;
                covered_ = isCovered(window_);
            }
            if (covered_) {
                next = "covered";
                message = "Other windows cover this one on the PC, so its app may have stopped drawing.";
            }
        }
        // The regular repeat replaces a lost state packet and notices a viewer that is gone.
        if (state_ != next || repeat_.exchange(false) || now - lastState_ > std::chrono::seconds(2))
            state(next, message);
    }

    void raiseWindow() {
        if (IsIconic(window_)) restore(window_);
        // Topmost and back again reorders windows without activating this one.
        const UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS;
        const bool topmost = (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        SetWindowPos(window_, HWND_TOPMOST, 0, 0, 0, 0, flags);
        if (!topmost) SetWindowPos(window_, HWND_NOTOPMOST, 0, 0, 0, 0, flags);
        lastCapture_ = Clock::now();
        covered_ = false;
    }

    void adaptBitrate(unsigned bitrate, Clock::time_point now) {
        bitrate = (std::min)(limits_.bitrate, (std::max)(1500000u, bitrate));
        adapted_ = now;
        if (bitrate == bitrate_) return;
        bitrate_ = bitrate;
        encoder_.setBitrate(bitrate_);
    }

    void createDevice() {
        if (device_) return;
        const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        // On a PC with integrated and dedicated graphics the default can be the slower one.
        winrt::com_ptr<IDXGIFactory6> factory;
        winrt::com_ptr<IDXGIAdapter1> adapter;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.put()))))
            factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(adapter.put()));
        HRESULT hr = E_FAIL;
        if (adapter)
            hr = D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, nullptr, 0,
                                   D3D11_SDK_VERSION, device_.put(), nullptr, context_.put());
        if (FAILED(hr)) {
            device_ = nullptr;
            context_ = nullptr;
            winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
                                                   D3D11_SDK_VERSION, device_.put(), nullptr, context_.put()));
        }
        // The encoder uses this device from its own threads.
        device_.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
        videoDevice_ = device_.as<ID3D11VideoDevice>();
        videoContext_ = context_.as<ID3D11VideoContext>();
        winrt::com_ptr<::IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device_.as<IDXGIDevice>().get(), inspectable.put()));
        winrtDevice_ = inspectable.as<directx::Direct3D11::IDirect3DDevice>();
    }
    void releaseDevice() {
        closeProcessor();
        latest_ = nullptr;
        winrtDevice_ = nullptr;
        videoContext_ = nullptr;
        videoDevice_ = nullptr;
        context_ = nullptr;
        device_ = nullptr;
    }

    void open(const VideoProtocol::Request& request) {
        closeCapture();
        // Changing only the picture quality must not make the window jump back and forth.
        if (request.kind != request_.kind || request.source != request_.source) keeper_.release();
        const bool qualityChanged = !encoder_.isOpen() || request.quality != request_.quality ||
                                    request.fps != request_.fps;
        request_ = request;
        limits_ = profile(request);
        bitrate_ = limits_.bitrate;
        // A picture still inside the encoder belongs to the previous window.
        if (qualityChanged || !encoder_.idle()) encoder_.close();
        else encoder_.setBitrate(bitrate_);
        createDevice();

        auto factory = winrt::get_activation_factory<capture::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        capture::GraphicsCaptureItem item{nullptr};
        HMONITOR monitor = nullptr;
        std::string label = "display";
        HRESULT hr = E_INVALIDARG;
        if (request.kind == SourceKind::Window) {
            window_ = reinterpret_cast<HWND>(intptr_t(int32_t(request.source)));
            // Only windows the list offers; the client cannot name anything else.
            if (IsWindow(window_) && isShareable(window_)) {
                // A minimized window has no picture. Restore it without taking keyboard focus.
                if (IsIconic(window_)) {
                    restore(window_);
                    for (int i = 0; i < 50 && IsIconic(window_) && !stopping_; ++i) Sleep(10);
                }
                hr = factory->CreateForWindow(window_, winrt::guid_of<capture::GraphicsCaptureItem>(),
                                              winrt::put_abi(item));
                label = winrt::to_string(appName(window_));
                if (SUCCEEDED(hr)) keeper_.hold(window_, request.keep);
            }
        } else {
            window_ = nullptr;
            const auto list = monitors();
            if (request.source < list.size()) {
                monitor = list[request.source];
                hr = factory->CreateForMonitor(monitor, winrt::guid_of<capture::GraphicsCaptureItem>(),
                                               winrt::put_abi(item));
            }
        }
        if (FAILED(hr) || !item) {
            window_ = nullptr;
            state("ended", hr == E_ACCESSDENIED ? "Windows does not allow capturing that window."
                                                : "That window is no longer available.");
            return;
        }

        poolSize_ = item.Size();
        poolSize_.Width = (std::max)(poolSize_.Width, 1);
        poolSize_.Height = (std::max)(poolSize_.Height, 1);
        pool_ = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
            winrtDevice_, directx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, poolSize_);
        // Each capture gets its own flag, so a late callback cannot close its successor.
        const auto closed = std::make_shared<std::atomic<bool>>(false);
        captureClosed_ = closed;
        const auto events = events_;
        frameToken_ = pool_.FrameArrived([events](auto&&, auto&&) { SetEvent(events->wake); });
        item_ = item;
        closedToken_ = item_.Closed([events, closed](auto&&, auto&&) { *closed = true; SetEvent(events->wake); });
        session3d_ = pool_.CreateCaptureSession(item_);
        try {
            if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired"))
                session3d_.IsBorderRequired(false);
        } catch (const winrt::hresult_error&) {
            // Without permission Windows keeps its yellow capture border; streaming still works.
        }
        try {
            // Recent Windows versions otherwise deliver at most about 60 pictures per second.
            if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession", L"MinUpdateInterval"))
                session3d_.MinUpdateInterval(milliseconds(1));
        } catch (const winrt::hresult_error&) {}
        session3d_.StartCapture();
        opened_ = lastCapture_ = adapted_ = Clock::now();
        covered_ = false;
        key_ = true;
        {
            std::lock_guard<std::mutex> lock(targets_.mutex);
            targets_.bySession[session_] = {request_.stream, window_, monitor};
        }
        log_("Window video: " + client_ + " is watching " + label);
        state("streaming");
    }

    void closeCapture() {
        {
            std::lock_guard<std::mutex> lock(targets_.mutex);
            targets_.bySession.erase(session_);
        }
        if (item_) item_.Closed(closedToken_);
        if (pool_) pool_.FrameArrived(frameToken_);
        if (session3d_) session3d_.Close();
        if (pool_) pool_.Close();
        session3d_ = nullptr;
        pool_ = nullptr;
        item_ = nullptr;
        window_ = nullptr;
        latest_ = nullptr;
        closeProcessor();
        fresh_ = false;
    }

    // Keeps only the newest picture, in a texture this thread owns.
    void receiveFrame() {
        capture::Direct3D11CaptureFrame frame{nullptr};
        while (auto newer = pool_.TryGetNextFrame()) frame = newer;
        if (!frame) return;
        winrt::com_ptr<ID3D11Texture2D> texture;
        auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(texture.put())));
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        const auto content = frame.ContentSize();
        const SIZE size{(std::max)(1L, (std::min)(LONG(desc.Width), LONG(content.Width))),
                        (std::max)(1L, (std::min)(LONG(desc.Height), LONG(content.Height)))};
        if (!latest_ || size.cx != size_.cx || size.cy != size_.cy) {
            closeProcessor();
            latest_ = nullptr;
            desc.Width = UINT(size.cx);
            desc.Height = UINT(size.cy);
            desc.MipLevels = desc.ArraySize = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            desc.CPUAccessFlags = desc.MiscFlags = 0;
            winrt::check_hresult(device_->CreateTexture2D(&desc, nullptr, latest_.put()));
            size_ = size;
            resized_ = Clock::now();
        }
        const D3D11_BOX box{0, 0, 0, UINT(size.cx), UINT(size.cy), 1};
        context_->CopySubresourceRegion(latest_.get(), 0, 0, 0, 0, texture.get(), 0, &box);
        fresh_ = true;
        lastCapture_ = Clock::now();
        // Both clocks are the performance counter. Windows may stamp a frame with the upcoming
        // refresh that will show it, which must not hide the time spent here.
        captured_ = (std::min)(lastCapture_, Clock::time_point(
            std::chrono::duration_cast<Clock::duration>(frame.SystemRelativeTime())));
        if (content.Width != poolSize_.Width || content.Height != poolSize_.Height) {
            frame.Close();
            poolSize_ = {(std::max)(content.Width, 1), (std::max)(content.Height, 1)};
            pool_.Recreate(winrtDevice_, directx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, poolSize_);
        }
    }

    void closeProcessor() {
        inputView_ = nullptr;
        outputViews_.clear();
        nv12_.clear();
        processor_ = nullptr;
        enumerator_ = nullptr;
    }
    void openProcessor() {
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
        content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content.InputFrameRate = content.OutputFrameRate = {limits_.fps, 1};
        content.InputWidth = UINT(size_.cx);
        content.InputHeight = UINT(size_.cy);
        content.OutputWidth = UINT(encoded_.cx);
        content.OutputHeight = UINT(encoded_.cy);
        content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
        winrt::check_hresult(videoDevice_->CreateVideoProcessorEnumerator(&content, enumerator_.put()));
        winrt::check_hresult(videoDevice_->CreateVideoProcessor(enumerator_.get(), 0, processor_.put()));
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{}, yuv{};
        rgb.RGB_Range = 0;             // full-range desktop RGB
        yuv.YCbCr_Matrix = 1;          // BT.709
        yuv.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        videoContext_->VideoProcessorSetStreamColorSpace(processor_.get(), 0, &rgb);
        videoContext_->VideoProcessorSetOutputColorSpace(processor_.get(), &yuv);
        videoContext_->VideoProcessorSetStreamAutoProcessingMode(processor_.get(), 0, FALSE);

        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input{};
        input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        winrt::check_hresult(videoDevice_->CreateVideoProcessorInputView(latest_.get(), enumerator_.get(), &input,
                                                                         inputView_.put()));
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(encoded_.cx);
        desc.Height = UINT(encoded_.cy);
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        // The encoder reads asynchronously, so each frame goes to the next of several textures.
        for (int i = 0; i < 6; ++i) {
            winrt::com_ptr<ID3D11Texture2D> texture;
            winrt::com_ptr<ID3D11VideoProcessorOutputView> view;
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output{};
            output.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            winrt::check_hresult(device_->CreateTexture2D(&desc, nullptr, texture.put()));
            winrt::check_hresult(videoDevice_->CreateVideoProcessorOutputView(texture.get(), enumerator_.get(),
                                                                              &output, view.put()));
            nv12_.push_back(std::move(texture));
            outputViews_.push_back(std::move(view));
        }
    }

    // False ends this viewer.
    bool encodeLatest() {
        const SIZE wanted = encodedSize(size_, limits_);
        const bool differs = wanted.cx != encoded_.cx || wanted.cy != encoded_.cy;
        // While a window is being dragged larger or smaller, scale into the current stream and
        // restart the encoder only once the size settles.
        const bool settled = key_ || Clock::now() - resized_ >= milliseconds(300);
        if (!encoder_.isOpen() || (differs && settled)) {
            closeProcessor();
            encoded_ = wanted;
            std::string error;
            if (!encoder_.open(device_.get(), unsigned(encoded_.cx), unsigned(encoded_.cy), limits_.fps,
                               bitrate_, error)) {
                log_("Window video: " + error);
                state("error", error);
                return false;
            }
            key_ = true;
            opened_ = Clock::now();
            if (loggedEncoder_ != encoder_.name()) {
                loggedEncoder_ = encoder_.name();
                log_("Window video encoder: " + loggedEncoder_ + (encoder_.isHardware() ? "" : " (software)"));
            }
        }
        if (!processor_) openProcessor();
        const size_t slot = slot_++ % nv12_.size();
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = inputView_.get();
        winrt::check_hresult(videoContext_->VideoProcessorBlt(processor_.get(), outputViews_[slot].get(), 0, 1, &stream));
        context_->Flush();
        const bool still = !fresh_;

        const auto now = Clock::now();
        lastEncode_ = now;
        fresh_ = false;
        std::vector<H264Encoder::Output> frames;
        const auto time = std::chrono::duration_cast<std::chrono::nanoseconds>(now - started_).count() / 100;
        if (!encoder_.encode(nv12_[slot].get(), key_, time, frames)) {
            // A driver reset or resolution change can kill the encoder; rebuild it a few times.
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
        for (const auto& frame : frames)
            if (!sendFrame(frame, still)) return false;
        return true;
    }

    bool sendFrame(const H264Encoder::Output& frame, bool still) {
        VideoProtocol::FrameInfo info;
        info.stream = request_.stream;
        info.number = ++number_;
        info.width = uint16_t(encoded_.cx);
        info.height = uint16_t(encoded_.cy);
        info.sourceWidth = uint16_t((std::min)(size_.cx, 65535L));
        info.sourceHeight = uint16_t((std::min)(size_.cy, 65535L));
        info.key = frame.key;
        const auto age = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - captured_).count() / 100;
        if (!still) info.age = uint16_t((std::min)((std::max)(age, decltype(age)(1)), decltype(age)(65535)));
        size_t sent = 0;
        return VideoProtocol::packetize(info, frame.bytes.data(), frame.bytes.size(),
                                        [&](const uint8_t* data, size_t length) {
            // Spread large frames so they neither overflow Wi-Fi queues nor delay audio.
            if (sent && sent % 8 == 0) pause();
            ++sent;
            return !stopping_ && send_(session_, VideoProtocol::dataType, data, length);
        });
    }

    // Until a request or newer picture arrives, or the time is up. Ordinary timeouts are
    // rounded up to 15.6 ms while this app's own windows are covered or minimized.
    void waitFor(std::chrono::microseconds time) {
        LARGE_INTEGER due;
        due.QuadPart = -time.count() * 10;
        const HANDLE handles[] = {events_->wake, timer_.get()};
        if (timer_ && SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE))
            WaitForMultipleObjects(2, handles, FALSE, 100);
        else WaitForSingleObject(events_->wake, DWORD(time.count() / 1000 + 1));
    }

    void pause() {
        LARGE_INTEGER due;
        due.QuadPart = -5000; // 0.5 ms
        if (timer_ && SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE))
            WaitForSingleObject(timer_.get(), 5);
        else Sleep(1);
    }

    const uint64_t session_;
    const std::string client_;
    const Send& send_;
    const Log& log_;
    Targets& targets_;
    const std::shared_ptr<CaptureEvents> events_ = std::make_shared<CaptureEvents>();
    std::atomic<bool> stopping_{false}, finished_{false}, repeat_{false};
    std::atomic<uint32_t> keyStream_{0}, raiseStream_{0};
    std::mutex mutex_;
    std::unique_ptr<VideoProtocol::Request> pending_;

    // Everything below belongs to thread_.
    VideoProtocol::Request request_;
    Profile limits_ = baseProfile(VideoProtocol::Quality::Balanced);
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<ID3D11VideoDevice> videoDevice_;
    winrt::com_ptr<ID3D11VideoContext> videoContext_;
    directx::Direct3D11::IDirect3DDevice winrtDevice_{nullptr};
    HWND window_ = nullptr;
    capture::GraphicsCaptureItem item_{nullptr};
    capture::Direct3D11CaptureFramePool pool_{nullptr};
    capture::GraphicsCaptureSession session3d_{nullptr};
    winrt::event_token frameToken_{}, closedToken_{};
    winrt::Windows::Graphics::SizeInt32 poolSize_{};
    winrt::com_ptr<ID3D11Texture2D> latest_;
    winrt::com_ptr<ID3D11VideoProcessorEnumerator> enumerator_;
    winrt::com_ptr<ID3D11VideoProcessor> processor_;
    winrt::com_ptr<ID3D11VideoProcessorInputView> inputView_;
    std::vector<winrt::com_ptr<ID3D11Texture2D>> nv12_;
    std::vector<winrt::com_ptr<ID3D11VideoProcessorOutputView>> outputViews_;
    H264Encoder encoder_;
    WindowKeeper keeper_;
    std::string loggedEncoder_;
    SIZE size_{}, encoded_{};
    Clock::time_point started_ = Clock::now(), lastEncode_{}, resized_{}, captured_{}, lastCapture_{};
    Clock::time_point opened_{}, adapted_{}, lastState_{}, coverChecked_{};
    std::shared_ptr<std::atomic<bool>> captureClosed_ = std::make_shared<std::atomic<bool>>(false);
    winrt::handle timer_{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)};
    std::string state_, message_;
    unsigned bitrate_ = 0;
    bool fresh_ = false, key_ = true, covered_ = false, gone_ = false;
    size_t slot_ = 0;
    int failures_ = 0;
    uint32_t number_ = 0;
    std::thread thread_; // last: uses every other member
};

WindowStreamHost::WindowStreamHost(Send send, Log log)
    : send_(std::move(send)),
      viewerSend_([this](uint64_t session, uint8_t type, const uint8_t* data, size_t length) {
          return allowed_.load(std::memory_order_acquire) && send_(session, type, data, length);
      }),
      log_(std::move(log)) {
    // C++/WinRT caches its factories for the whole process. Were a viewer the only thread in
    // COM's multithreaded apartment, its end would unload the code they point to and the next
    // viewer would crash. Kept until the process exits, like the caches.
    static const HRESULT pinned = [] {
        CO_MTA_USAGE_COOKIE cookie{};
        return CoIncrementMTAUsage(&cookie);
    }();
    if (FAILED(pinned)) log_("Window video: COM is unavailable.");
    worker_ = std::thread([this] { work(); });
}
WindowStreamHost::~WindowStreamHost() { stop(); }

bool WindowStreamHost::supported() {
    try {
        return capture::GraphicsCaptureSession::IsSupported();
    } catch (const winrt::hresult_error&) {
        return false;
    }
}

std::vector<WindowStreamHost::Source> WindowStreamHost::sources() {
    std::vector<Source> list;
    EnumWindows(collectWindow, reinterpret_cast<LPARAM>(&list));
    // Not z-order: the list must not reshuffle whenever focus changes on the PC.
    std::sort(list.begin(), list.end(), [](const Source& a, const Source& b) {
        const int order = _wcsicmp(a.app.c_str(), b.app.c_str());
        return order ? order < 0 : a.id < b.id;
    });
    const auto displays = monitors();
    for (size_t i = 0; i < displays.size(); ++i) {
        MONITORINFO info{sizeof(info)};
        GetMonitorInfoW(displays[i], &info);
        const bool main = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
        list.push_back({SourceKind::Monitor, uint32_t(i), L"Display",
                        L"Display " + std::to_wstring(i + 1) + (main ? L" (main)" : L""), false,
                        int(info.rcMonitor.right - info.rcMonitor.left), int(info.rcMonitor.bottom - info.rcMonitor.top)});
    }
    return list;
}

std::vector<std::string> WindowStreamHost::listJson(const std::vector<Source>& sources, uint32_t list) {
    std::vector<std::string> pages(1);
    for (const auto& source : sources) {
        const std::string item = "{\"id\":" + std::to_string(source.id) + ",\"kind\":" +
            std::to_string(int(source.kind)) + ",\"app\":\"" + jsonText(source.app, 32) + "\",\"title\":\"" +
            jsonText(source.title, 80) + "\",\"width\":" + std::to_string(source.width) + ",\"height\":" + std::to_string(source.height) +
            ",\"minimized\":" + (source.minimized ? "true" : "false") + "}";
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
                    send_(session, VideoProtocol::controlType, reinterpret_cast<const uint8_t*>(json.data()), json.size());
                }
                if (!active.empty()) log_("Window video: stopped active streams (video sharing turned off)");
            }
        }
        for (auto it = viewers_.begin(); it != viewers_.end();)
            it = it->second->finished() ? viewers_.erase(it) : std::next(it);
        for (const auto& item : items) handle(item);
        // Sessions are never reused, and only a few can be connected at once.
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
            // A repeat of the current request, or an old one that arrived late.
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
        if (stream < newest) break; // The client already chose something newer.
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
