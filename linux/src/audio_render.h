#pragma once
#include "pulse_connection.h"
#include <string>
#include <vector>
#include <atomic>
#include <mutex>
#include <deque>
#include <functional>
class AudioRender {
public:
    using DeviceInvalidatedCallback=std::function<void()>;
    ~AudioRender() { cleanup(); }
    static std::vector<std::pair<std::wstring,std::wstring>> getDevices();
    bool initialize(const std::wstring& id=L"");
    bool start();
    void stop();
    void cleanup();
    bool isRunning() const {return running_;}
    void pushAudio(const float* data,uint32_t count);
    void setOnDeviceInvalidated(DeviceInvalidatedCallback cb){invalidated_=std::move(cb);}
private:
    void write(pa_stream* stream,size_t bytes);
    void fail();
    PulseConnection pulse_;
    pa_stream* stream_=nullptr;
    std::string sink_;
    bool defaultRoute_=true;
    std::atomic<bool> running_{false};
    std::mutex mutex_;
    std::deque<float> buffer_;
    DeviceInvalidatedCallback invalidated_;
};
