#pragma once
#include "pulse_connection.h"
#include <functional>
#include <atomic>
#include <thread>
#include <condition_variable>
#include <mutex>
#include <deque>
#include <string>
#include <vector>

struct AudioDeviceInfo { std::wstring id, name; };
class AudioCapture {
public:
    using FrameCallback = std::function<void(const float*, uint32_t)>;
    ~AudioCapture() { cleanup(); }
    static std::vector<AudioDeviceInfo> getDevices(bool loopback=true);
    static std::wstring getDefaultDeviceName(bool loopback=true);
    bool initialize(const std::wstring& id=L"", bool loopback=true);
    void cleanup();
    bool start(FrameCallback callback);
    void stop();
    void setFrameSize(uint32_t samples) {
        if (samples==120 || samples==240 || samples==480 || samples==960) quantum_=samples;
        cv_.notify_one();
    }
    void setOnDeviceInvalidated(std::function<void()> cb) { invalidated_=std::move(cb); }
    uint32_t getSampleRate() const { return 48000; }
    uint32_t getChannels() const { return 2; }
    bool isUsingKernelTap() const { return false; } // native Pulse/PipeWire route
    bool isRunning() const { return running_; }
    bool hasFailed() const { return failed_; }
    long lastError() const { return error_; }
    bool isLoopback() const { return loopback_; }
private:
    void fail();
    void read(pa_stream* stream);
    void dispatch();
    PulseConnection pulse_;
    pa_stream* stream_=nullptr;
    std::string source_, defaultId_;
    bool loopback_=true, defaultRoute_=true;
    std::atomic<bool> running_{false}, failed_{false};
    std::atomic<long> error_{0};
    std::atomic<uint32_t> quantum_{120};
    FrameCallback callback_;
    std::function<void()> invalidated_;
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<float> pending_;
};
