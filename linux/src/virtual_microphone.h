#pragma once
#include "audio_render.h"
#include <atomic>
#include <mutex>
#include <thread>
#include <memory>
#include <condition_variable>

class VirtualMicrophone {
public:
    enum class State { Starting, Ready, Unavailable };
    ~VirtualMicrophone(){stop();}
    void start();
    void stop();
    void pushAudio(const float* data,unsigned frames);
    State status() const{return status_;}
    int error() const{return error_;}
private:
    void run();
    std::atomic<State> status_{State::Starting};
    std::atomic<int> error_{0};
    std::atomic<bool> running_{false}, failed_{false};
    std::thread worker_;
    std::mutex mutex_, waitMutex_;
    std::condition_variable wake_;
    std::unique_ptr<AudioRender> render_;
};
