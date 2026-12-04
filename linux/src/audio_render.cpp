#include "audio_render.h"
#include "linux_platform.h"
#include <array>
#include <algorithm>

std::vector<std::pair<std::wstring,std::wstring>> AudioRender::getDevices(){
    auto ds=PulseConnection::devices();
    std::vector<std::pair<std::wstring,std::wstring>> result;
    for(const auto& d:ds.sinks) if(!d.virtualMic) result.emplace_back(LinuxPlatform::wide(d.id),LinuxPlatform::wide(d.name));
    return result;
}
bool AudioRender::initialize(const std::wstring& id){
    cleanup(); defaultRoute_=id.empty();
    if(!pulse_.open()) return false;
    PulseDevices ds; pulse_.lock(); bool ok=pulse_.devicesLocked(ds); pulse_.unlock();
    if(!ok) return false;
    sink_=id.empty()?ds.defaultSink:LinuxPlatform::utf8(id);
    for(const auto& d:ds.sinks) if(d.id==sink_ && (!id.empty() || !d.virtualMic))return true;
    sink_.clear(); pulse_.close(); return false;
}
bool AudioRender::start(){
    if(running_||sink_.empty()||!pulse_.open())return false;
    pulse_.lock(); running_=true;
    pa_sample_spec spec{PA_SAMPLE_FLOAT32LE,48000,1};
    stream_=pa_stream_new(pulse_.context(),"Microphone return",&spec,nullptr);
    bool ok=false;
    if(stream_){
        pa_stream_set_state_callback(stream_,[](pa_stream* s,void* data){if(!PA_STREAM_IS_GOOD(pa_stream_get_state(s)))static_cast<AudioRender*>(data)->fail();},this);
        pa_stream_set_write_callback(stream_,[](pa_stream* s,size_t n,void* data){static_cast<AudioRender*>(data)->write(s,n);},this);
        pa_buffer_attr attr{11520,3840,0,960,UINT32_MAX};
        auto flags=static_cast<pa_stream_flags_t>(PA_STREAM_ADJUST_LATENCY|PA_STREAM_DONT_MOVE);
        ok=pa_stream_connect_playback(stream_,sink_.c_str(),&attr,flags,nullptr,nullptr)>=0 && pulse_.streamReadyLocked(stream_);
    }
    if(!ok){running_=false;pulseCloseStream(stream_);}
    else if(defaultRoute_){
        pa_context_set_subscribe_callback(pulse_.context(),[](pa_context* c,pa_subscription_event_type_t event,uint32_t,void* data){
            if((event&PA_SUBSCRIPTION_EVENT_FACILITY_MASK)!=PA_SUBSCRIPTION_EVENT_SERVER)return;
            if(auto* op=pa_context_get_server_info(c,[](pa_context*,const pa_server_info* i,void* data){
                auto* self=static_cast<AudioRender*>(data);
                if(i&&i->default_sink_name&&self->running_&&self->sink_!=i->default_sink_name&&self->invalidated_)self->invalidated_();
            },data))pa_operation_unref(op);
        },this);
        if(auto* op=pa_context_subscribe(pulse_.context(),PA_SUBSCRIPTION_MASK_SERVER,nullptr,nullptr))pa_operation_unref(op);
    }
    if(ok){auto size=pa_stream_writable_size(stream_);if(size!=size_t(-1)&&size)write(stream_,size);}
    pulse_.unlock();return ok&&running_;
}
void AudioRender::write(pa_stream* stream,size_t bytes){
    std::array<float,960> samples{};
    while(bytes>=sizeof(float)){
        const auto count=std::min(bytes/sizeof(float),samples.size());
        {std::lock_guard<std::mutex> lock(mutex_);
         for(size_t i=0;i<count;++i){if(buffer_.empty())samples[i]=0.f;else{samples[i]=buffer_.front();buffer_.pop_front();}}}
        const auto size=count*sizeof(float);
        if(pa_stream_write(stream,samples.data(),size,nullptr,0,PA_SEEK_RELATIVE)<0){fail();return;}
        bytes-=size;
    }
}
void AudioRender::pushAudio(const float* data,uint32_t count){
    if(!data||!running_)return;
    std::unique_lock<std::mutex> lock(mutex_,std::try_to_lock);if(!lock)return;
    constexpr size_t cap=4800;
    auto skip=count>cap?count-cap:0;
    while(buffer_.size()+count-skip>cap&&!buffer_.empty())buffer_.pop_front();
    buffer_.insert(buffer_.end(),data+skip,data+count);
}
void AudioRender::fail(){if(running_.exchange(false)&&invalidated_)invalidated_();}
void AudioRender::stop(){
    running_=false;if(stream_){pulse_.lock();pulseCloseStream(stream_);pulse_.unlock();}
    std::lock_guard<std::mutex> guard(mutex_);buffer_.clear();
}
void AudioRender::cleanup(){stop();pulse_.close();sink_.clear();}
