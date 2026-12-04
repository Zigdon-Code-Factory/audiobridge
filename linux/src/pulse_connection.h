#pragma once
#include <pulse/pulseaudio.h>
#include <chrono>
#include <string>
#include <vector>
#include <thread>

struct PulseDevice {
    std::string id, name, monitor, monitorOf;
    bool virtualMic = false;
    uint32_t ownerModule = PA_INVALID_INDEX;
};
struct PulseDevices {
    std::vector<PulseDevice> sources, sinks;
    std::string defaultSource, defaultSink;
};

// All methods ending in Locked require the threaded mainloop lock. A bounded
// wait releases the lock so callbacks can run; no sound-server stall hangs GTK.
class PulseConnection {
public:
    ~PulseConnection() { close(); }
    PulseConnection() = default;
    PulseConnection(const PulseConnection&) = delete;
    PulseConnection& operator=(const PulseConnection&) = delete;
    bool open();
    void close();
    void lock() { pa_threaded_mainloop_lock(loop_); }
    void unlock() { pa_threaded_mainloop_unlock(loop_); }
    pa_context* context() const { return context_; }
    template<class Predicate> bool waitLocked(Predicate done, int timeoutMs = 1400) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (!done()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            lock();
        }
        return true;
    }
    bool operationLocked(pa_operation* op, const bool& done);
    bool devicesLocked(PulseDevices& result);
    bool streamReadyLocked(pa_stream* stream);
    uint32_t loadModule(const char* name, const std::string& args);
    bool unloadModule(uint32_t id);
    bool moduleMatches(uint32_t id,const char* name,const std::string& argument);
    static PulseDevices devices();
private:
    pa_threaded_mainloop* loop_ = nullptr;
    pa_context* context_ = nullptr;
};

bool pulseVirtualEndpoint(const std::string& name);
void pulseCloseStream(pa_stream*& stream);
