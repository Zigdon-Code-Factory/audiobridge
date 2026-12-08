#pragma once

#include <chrono>
#include <functional>
#include <utility>

#ifdef _WIN32
#include <Windows.h>
#else
#include <glib.h>
#endif

// Server maintenance must keep running when the webview is minimized or its
// JavaScript polling is suspended. Use the native GUI event loop so maintenance
// and desktop actions still run on the same thread.
class GuiTickTimer {
public:
    using Callback = std::function<void()>;
    GuiTickTimer() = default;
    GuiTickTimer(const GuiTickTimer&) = delete;
    GuiTickTimer& operator=(const GuiTickTimer&) = delete;
    ~GuiTickTimer() { stop(); }

    void setCallback(Callback callback) { callback_ = std::move(callback); }

    bool start() {
        if (timer_) return true;
#ifdef _WIN32
        if (active_) return false;
        timer_ = SetTimer(nullptr, 0, intervalMs, timerProc);
        if (timer_) active_ = this;
#else
        timer_ = g_timeout_add(intervalMs, [](gpointer data) -> gboolean {
            static_cast<GuiTickTimer*>(data)->refreshIfDue();
            return G_SOURCE_CONTINUE;
        }, this);
#endif
        return timer_ != 0;
    }

    void stop() {
        if (!timer_) return;
#ifdef _WIN32
        KillTimer(nullptr, timer_);
        active_ = nullptr;
#else
        g_source_remove(timer_);
#endif
        timer_ = 0;
    }

    // Keep synchronous refreshes for the webview's immediate confirmation of
    // desktop actions. The native timer skips a recently completed refresh.
    void refresh() {
        if (!callback_ || running_) return;
        running_ = true;
        struct Reset { bool& flag; ~Reset() { flag = false; } } reset{running_};
        lastTick_ = Clock::now();
        callback_();
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr unsigned intervalMs = 50;

    void refreshIfDue() {
        if (Clock::now() - lastTick_ >= std::chrono::milliseconds(intervalMs))
            refresh();
    }

#ifdef _WIN32
    // SetTimer without a window posts WM_TIMER to the owning GUI thread. It
    // continues to fire even when the webview's window is minimized.
    static void CALLBACK timerProc(HWND, UINT, UINT_PTR id, DWORD) {
        if (active_ && active_->timer_ == id) active_->refreshIfDue();
    }
    inline static thread_local GuiTickTimer* active_ = nullptr;
    UINT_PTR timer_ = 0;
#else
    guint timer_ = 0;
#endif
    Callback callback_;
    Clock::time_point lastTick_{};
    bool running_ = false;
};
