#include "audio_capture.h"
#include "linux_platform.h"
#include <algorithm>
#include <array>
#include <cstring>

std::vector<AudioDeviceInfo> AudioCapture::getDevices(bool loopback) {
    auto devices=PulseConnection::devices(); std::vector<AudioDeviceInfo> result;
    for(const auto& d : loopback?devices.sinks:devices.sources)
        if (!d.virtualMic && (loopback ? !d.monitor.empty() : d.monitorOf.empty()))
            result.push_back({LinuxPlatform::wide(d.id),LinuxPlatform::wide(d.name)});
    return result;
}
std::wstring AudioCapture::getDefaultDeviceName(bool loopback) {
    auto ds=PulseConnection::devices();
    for(const auto& d:loopback?ds.sinks:ds.sources)
        if (d.id==(loopback?ds.defaultSink:ds.defaultSource) && !d.virtualMic && (loopback?!d.monitor.empty():d.monitorOf.empty()))
            return LinuxPlatform::wide(d.name);
    return L"";
}
bool AudioCapture::initialize(const std::wstring& id, bool loopback) {
    cleanup();
    loopback_=loopback; defaultRoute_=id.empty(); failed_=false; error_=0;
    if (!pulse_.open()) { error_=PA_ERR_CONNECTIONREFUSED; return false; }
    PulseDevices ds;
    pulse_.lock(); bool ok=pulse_.devicesLocked(ds); pulse_.unlock();
    if (!ok) { error_=PA_ERR_INTERNAL; pulse_.close(); return false; }
    defaultId_=loopback?ds.defaultSink:ds.defaultSource;
    auto target=id.empty()?defaultId_:LinuxPlatform::utf8(id);
    source_.clear();
    for(const auto& d:loopback?ds.sinks:ds.sources)
        if(d.id==target && !d.virtualMic && (loopback?!d.monitor.empty():d.monitorOf.empty())) {
            source_=loopback?d.monitor:d.id; break;
        }
    if(source_.empty()) { error_=PA_ERR_NOENTITY; pulse_.close(); return false; }
    return true;
}
bool AudioCapture::start(FrameCallback cb) {
    if (running_ || source_.empty() || !pulse_.open()) return false;
    if (worker_.joinable()) worker_.join();
    callback_=std::move(cb); failed_=false; error_=0; running_=true;
    pulse_.lock();
    pa_sample_spec spec{PA_SAMPLE_FLOAT32LE,48000,2};
    stream_=pa_stream_new(pulse_.context(),"PC audio capture",&spec,nullptr);
    bool ok=false;
    if(stream_) {
        pa_stream_set_state_callback(stream_,[](pa_stream* s,void* d) {
            if(!PA_STREAM_IS_GOOD(pa_stream_get_state(s))) static_cast<AudioCapture*>(d)->fail();
        },this);
        pa_stream_set_read_callback(stream_,[](pa_stream* s,size_t,void* d){static_cast<AudioCapture*>(d)->read(s);},this);
        const pa_buffer_attr attr{48000*8/20,UINT32_MAX,UINT32_MAX,UINT32_MAX,quantum_.load()*8};
        auto flags=static_cast<pa_stream_flags_t>(PA_STREAM_ADJUST_LATENCY|PA_STREAM_DONT_MOVE);
        ok=pa_stream_connect_record(stream_,source_.c_str(),&attr,flags)>=0 && pulse_.streamReadyLocked(stream_);
    }
    if (!ok) { error_=pa_context_errno(pulse_.context()); running_=false; pulseCloseStream(stream_); }
    else if(defaultRoute_) {
        pa_context_set_subscribe_callback(pulse_.context(),[](pa_context* c,pa_subscription_event_type_t event,uint32_t,void* data){
            if((event&PA_SUBSCRIPTION_EVENT_FACILITY_MASK)!=PA_SUBSCRIPTION_EVENT_SERVER) return;
            auto* op=pa_context_get_server_info(c,[](pa_context*,const pa_server_info* info,void* data){
                auto* self=static_cast<AudioCapture*>(data);
                if(!info || !self->running_) return;
                const char* id=self->loopback_?info->default_sink_name:info->default_source_name;
                if(id && self->defaultId_!=id && self->invalidated_) self->invalidated_();
            },data);
            if(op) pa_operation_unref(op);
        },this);
        if(auto* op=pa_context_subscribe(pulse_.context(),PA_SUBSCRIPTION_MASK_SERVER,nullptr,nullptr)) pa_operation_unref(op);
    }
    pulse_.unlock();
    if(ok) worker_=std::thread(&AudioCapture::dispatch,this);
    return ok && running_;
}
void AudioCapture::read(pa_stream* stream) {
    const void* data; size_t bytes;
    while(running_ && pa_stream_readable_size(stream)>0 && pa_stream_readable_size(stream)!=size_t(-1)) {
        if(pa_stream_peek(stream,&data,&bytes)<0) { fail(); return; }
        if(!bytes) break;
        const size_t count=bytes/sizeof(float);
        const auto* f=static_cast<const float*>(data);
        {
            std::lock_guard<std::mutex> guard(mutex_);
            // 100 ms stereo queue. Drop whole frames on overload.
            constexpr size_t cap=9600;
            auto skip=count>cap?count-cap:0;
            const auto keep=count-skip;
            while(pending_.size()+keep>cap && pending_.size()>=2) {pending_.pop_front();pending_.pop_front();}
            for(size_t i=skip;i<count;++i) pending_.push_back(f?f[i]:0.f);
        }
        cv_.notify_one();
        if(pa_stream_drop(stream)<0) {fail();return;}
    }
}
void AudioCapture::dispatch() {
    std::array<float,1920> frame;
    for(;;) {
        uint32_t count=0;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock,[&]{return !running_||pending_.size()>=2*quantum_.load();});
            if(!running_) break;
            count=quantum_;
            if(pending_.size()<2*count) continue;
            for(size_t i=0;i<2*count;++i){frame[i]=pending_.front();pending_.pop_front();}
        }
        if(callback_) callback_(frame.data(),count);
    }
}
void AudioCapture::fail() {
    if(running_.exchange(false)) {
        failed_=true; error_=PA_ERR_IO; cv_.notify_all(); if(invalidated_) invalidated_();
    }
}
void AudioCapture::stop() {
    running_=false; cv_.notify_all(); if(worker_.joinable()) worker_.join();
    if(stream_) {pulse_.lock(); pulseCloseStream(stream_); pulse_.unlock();}
    std::lock_guard<std::mutex> guard(mutex_); pending_.clear();
}
void AudioCapture::cleanup() { stop(); pulse_.close(); source_.clear(); }
