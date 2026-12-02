#include "virtual_microphone.h"
#include "linux_platform.h"
#include <unistd.h>

namespace {
void restoreDefault(PulseConnection& pulse,const PulseDevices& before,const std::string& sink,const std::string& source) {
    PulseDevices after;
    pulse.lock();
    if(pulse.devicesLocked(after)){
        if(after.defaultSink==sink&&!before.defaultSink.empty()&&before.defaultSink!=sink){
            if(auto* op=pa_context_set_default_sink(pulse.context(),before.defaultSink.c_str(),nullptr,nullptr))pa_operation_unref(op);
        }
        if((after.defaultSource==source||after.defaultSource==sink+".monitor")&&!before.defaultSource.empty()&&before.defaultSource!=source){
            if(auto* op=pa_context_set_default_source(pulse.context(),before.defaultSource.c_str(),nullptr,nullptr))pa_operation_unref(op);
        }
    }
    pulse.unlock();
}
}
void VirtualMicrophone::start(){
    if(running_.exchange(true))return;
    status_=State::Starting;worker_=std::thread(&VirtualMicrophone::run,this);
}
void VirtualMicrophone::stop(){
    running_=false;wake_.notify_all();if(worker_.joinable())worker_.join();
    status_=State::Unavailable;
}
void VirtualMicrophone::pushAudio(const float* data,unsigned frames){
    std::unique_lock<std::mutex> lock(mutex_,std::try_to_lock);
    if(lock&&render_&&status_==State::Ready)render_->pushAudio(data,frames);
}
void VirtualMicrophone::run(){
    const std::string suffix=std::to_string(getpid());

    while(running_){
        PulseConnection pulse;
        uint32_t sinkModule=PA_INVALID_INDEX,sourceModule=PA_INVALID_INDEX;
        bool ready=false, ownSink=false, ownSource=false;
        std::string sink="audiobridge_mic_bus",source="audiobridge_microphone";
        PulseDevices before;
        if(pulse.open()){
            pulse.lock(); const bool enumerated=pulse.devicesLocked(before); pulse.unlock();
            if(enumerated){
                auto findSink=[&](const std::string& id)->const PulseDevice*{
                    for(const auto& d:before.sinks)if(d.id==id)return &d;return nullptr;
                };
                auto findSource=[&](const std::string& id)->const PulseDevice*{
                    for(const auto& d:before.sources)if(d.id==id)return &d;return nullptr;
                };
                const auto* existingSink=findSink(sink);
                const auto* existingSource=findSource(source);
                // Stable endpoint across normal restarts. A compatible module
                // left by a previous crash can be used, but never unload a
                // preexisting module which we did not create.
                const bool sinkMatches=existingSink&&existingSink->monitor==sink+".monitor"&&
                    pulse.moduleMatches(existingSink->ownerModule,"module-null-sink","sink_name="+sink);
                const bool sourceMatches=existingSource&&sinkMatches&&
                    pulse.moduleMatches(existingSource->ownerModule,"module-remap-source","source_name="+source)&&
                    pulse.moduleMatches(existingSource->ownerModule,"module-remap-source","master="+sink+".monitor");
                if((existingSink&&!sinkMatches)||(existingSource&&!sourceMatches)){
                    sink+="_"+suffix;source+="_"+suffix;
                    existingSink=nullptr;existingSource=nullptr;
                }
                if(existingSink)sinkModule=existingSink->ownerModule;
                else{
                    sinkModule=pulse.loadModule("module-null-sink","sink_name="+sink+" rate=48000 channels=1 channel_map=mono sink_properties=device.description=AudioBridge_Mic_Bus");
                    ownSink=sinkModule!=PA_INVALID_INDEX;
                }
                if(sinkModule!=PA_INVALID_INDEX){
                    if(existingSource)sourceModule=existingSource->ownerModule;
                    else{
                        sourceModule=pulse.loadModule("module-remap-source","master="+sink+".monitor source_name="+source+" channels=1 master_channel_map=mono channel_map=mono remix=no source_properties=\"device.description='AudioBridge Microphone'\"");
                        ownSource=sourceModule!=PA_INVALID_INDEX;
                    }
                    restoreDefault(pulse,before,sink,source);
                }
                if(sourceModule!=PA_INVALID_INDEX){
                    auto output=std::make_unique<AudioRender>();
                    output->setOnDeviceInvalidated([this]{failed_=true;wake_.notify_all();});
                    failed_=false;
                    if(output->initialize(LinuxPlatform::wide(sink))&&output->start()){
                        std::lock_guard<std::mutex> lock(mutex_);
                        render_=std::move(output);ready=true;
                    }
                }
            }
        }
        error_=ready?0:PA_ERR_NOTSUPPORTED;
        status_=ready?State::Ready:State::Unavailable;
        if(ready){
            std::unique_lock<std::mutex> lock(waitMutex_);
            while(running_&&!failed_){
                wake_.wait_for(lock,std::chrono::seconds(1));
                if(!running_||failed_)break;
                lock.unlock();
                PulseDevices current;
                pulse.lock();const bool ok=pulse.devicesLocked(current);pulse.unlock();
                bool present=false;
                for(const auto& d:current.sources)if(d.id==source)present=true;
                if(!ok||!present)failed_=true;
                lock.lock();
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            render_.reset();
        }
        if(ownSource)pulse.unloadModule(sourceModule);
        if(ownSink)pulse.unloadModule(sinkModule);
        pulse.close();
        if(!running_)break;
        status_=State::Unavailable;
        std::unique_lock<std::mutex> lock(waitMutex_);
        wake_.wait_for(lock,std::chrono::seconds(5),[&]{return !running_;});
    }
}
