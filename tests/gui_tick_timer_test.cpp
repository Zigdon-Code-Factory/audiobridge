#include "gui_tick_timer.h"

#include <cassert>
#include <iostream>
#include <thread>

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// Run the native event loop with no webview or JavaScript poll at all.
static void pumpFor(std::chrono::milliseconds duration) {
#ifdef _WIN32
    const auto deadline = Clock::now() + duration;
    while (Clock::now() < deadline) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        const auto remaining = deadline - Clock::now();
        if (remaining <= Clock::duration::zero()) break;
        MsgWaitForMultipleObjects(0, nullptr, FALSE,
            static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count()), QS_ALLINPUT);
    }
#else
    auto* loop = g_main_loop_new(nullptr, FALSE);
    g_timeout_add(static_cast<guint>(duration.count()), [](gpointer data) -> gboolean {
        g_main_loop_quit(static_cast<GMainLoop*>(data));
        return G_SOURCE_REMOVE;
    }, loop);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);
#endif
}

int main() {
    GuiTickTimer timer;
    const auto owner = std::this_thread::get_id();
    auto lastSnapshot = Clock::now();
    int ticks = 0, snapshots = 0;
    timer.setCallback([&] {
        assert(std::this_thread::get_id() == owner);
        ++ticks;
        if (Clock::now() - lastSnapshot >= 500ms) {
            // Match the desktop's snapshot interval and the client's expiry.
            assert(Clock::now() - lastSnapshot < 3s);
            lastSnapshot = Clock::now();
            ++snapshots;
        }
        timer.refresh(); // A nested GUI callback must not reenter maintenance.
    });

    assert(timer.start());
    timer.refresh(); // Synchronous action confirmation remains available.
    assert(ticks == 1);
    pumpFor(3700ms); // Longer than the client's permission freshness window.
    assert(snapshots >= 5);
    assert(Clock::now() - lastSnapshot < 3s);
    timer.stop();
    const int stopped = ticks;
    pumpFor(200ms);
    assert(ticks == stopped);
    std::cout << "Native GUI ticks continued without webview polling: " << snapshots
              << " permission refresh intervals\n";
}
