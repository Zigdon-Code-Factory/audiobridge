#include "audio_capture.h"
#include "audio_render.h"
#include "virtual_microphone.h"
#include "linux_platform.h"
#include <cassert>
#include <cmath>
#include <algorithm>
#include <array>
#include <atomic>
#include <iostream>

using namespace std::chrono_literals;
template<class F>void eventually(F f,int ms=4000){
    const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(ms);
    while(!f()&&std::chrono::steady_clock::now()<end)std::this_thread::sleep_for(10ms);
    assert(f());
}
int main(){
    // Caller must use the synthetic audio server fixture. Never record a
    // physical microphone or alter the desktop's existing sound routing.
    const auto initial=PulseConnection::devices();
    assert(initial.defaultSink=="ab_test_output");
    assert(initial.defaultSource=="ab_test_mic");
    std::atomic<float> peak{0};
    std::atomic<uint32_t> lastFrames{0},callbacks{0};
    AudioCapture capture;
    assert(capture.initialize(L"",true));
    assert(capture.start([&](const float* data,uint32_t frames){
        float p=0;for(uint32_t i=0;i<frames*2;++i)p=std::max(p,std::abs(data[i]));
        if(p>peak)peak=p;
        lastFrames=frames;++callbacks;
    }));
    AudioRender render;
    assert(render.initialize());
    assert(render.start());
    std::array<float,480> tone{};
    for(size_t i=0;i<tone.size();++i)tone[i]=.25f*std::sin(i*.1f);
    // Null sinks may need a couple seconds to drain initial silence.
    for(int i=0;i<350&&peak.load()<.04f;++i){
        render.pushAudio(tone.data(),tone.size());
        std::this_thread::sleep_for(10ms);
    }
    assert(peak>.04f&&callbacks>0);
    for(uint32_t quantum:{120u,240u,480u,960u}){
        capture.setFrameSize(quantum);
        eventually([&]{return lastFrames==quantum;});
    }
    capture.stop();render.stop();
    assert(!capture.isRunning()&&!render.isRunning());

    // Recording mode exposes real recording sources, not sink monitors or
    // our own virtual destination (feedback prevention).
    auto inputs=AudioCapture::getDevices(false);
    assert(std::any_of(inputs.begin(),inputs.end(),[](const auto& d){return d.id==L"ab_test_mic";}));
    assert(std::none_of(inputs.begin(),inputs.end(),[](const auto& d){return d.id.find(L".monitor")!=std::wstring::npos;}));
    assert(capture.initialize(L"",false));
    assert(capture.start([&](const float*,uint32_t frames){lastFrames=frames;++callbacks;}));
    auto previous=callbacks.load();eventually([&]{return callbacks>previous;});
    capture.cleanup();

    // Native Linux virtual microphone delivers synthetic audio into a
    // separate source without changing either system default.
    VirtualMicrophone mic;
    mic.start();
    eventually([&]{return mic.status()==VirtualMicrophone::State::Ready;},6000);
    auto devices=PulseConnection::devices();
    assert(devices.defaultSink==initial.defaultSink&&devices.defaultSource==initial.defaultSource);
    std::string virtualSource;
    for(const auto& d:devices.sources)if(d.id.rfind("audiobridge_microphone",0)==0)virtualSource=d.id;
    assert(virtualSource=="audiobridge_microphone");
    for(const auto& d:AudioCapture::getDevices(false))assert(!pulseVirtualEndpoint(LinuxPlatform::utf8(d.id)));
    for(const auto& d:AudioCapture::getDevices(true))assert(!pulseVirtualEndpoint(LinuxPlatform::utf8(d.id)));
    PulseConnection reader;
    assert(reader.open());reader.lock();
    pa_sample_spec spec{PA_SAMPLE_FLOAT32LE,48000,1};
    auto* stream=pa_stream_new(reader.context(),"Test virtual mic read",&spec,nullptr);
    assert(stream);
    std::atomic<float> micPeak{0};
    pa_stream_set_read_callback(stream,[](pa_stream* stream,size_t,void* target){
        auto& peak=*static_cast<std::atomic<float>*>(target);
        while(pa_stream_readable_size(stream)>0&&pa_stream_readable_size(stream)!=size_t(-1)){
            const void* bytes;size_t count;
            if(pa_stream_peek(stream,&bytes,&count)<0||!count)break;
            if(bytes){
                auto* data=static_cast<const float*>(bytes);
                for(size_t i=0;i<count/sizeof(float);++i)
                    if(std::abs(data[i])>peak)peak=std::abs(data[i]);
            }
            if(pa_stream_drop(stream)<0)break;
        }
    },&micPeak);
    pa_buffer_attr attr{48000,UINT32_MAX,UINT32_MAX,UINT32_MAX,960};
    assert(pa_stream_connect_record(stream,virtualSource.c_str(),&attr,PA_STREAM_ADJUST_LATENCY)>=0);
    assert(reader.streamReadyLocked(stream));reader.unlock();
    for(int i=0;i<400&&micPeak.load()<.03f;++i){mic.pushAudio(tone.data(),tone.size());std::this_thread::sleep_for(10ms);}
    assert(micPeak>.03f);
    reader.lock();pulseCloseStream(stream);reader.unlock();reader.close();
    mic.stop();
    eventually([&]{
        auto ds=PulseConnection::devices();
        return std::none_of(ds.sources.begin(),ds.sources.end(),[&](const auto& d){return d.id==virtualSource;});
    });
    // Hot unplug of test source must notify and permit bounded shutdown.
    PulseConnection modules;assert(modules.open());
    const auto module=modules.loadModule("module-null-sink","sink_name=ab_test_temporary rate=48000 channels=2");
    assert(module!=PA_INVALID_INDEX);
    std::atomic<bool> lost{false};
    assert(capture.initialize(L"ab_test_temporary",true));
    capture.setOnDeviceInvalidated([&]{lost=true;});
    assert(capture.start([](const float*,uint32_t){}));
    assert(modules.unloadModule(module));
    eventually([&]{return lost.load()&&!capture.isRunning();});
    auto start=std::chrono::steady_clock::now();
    capture.cleanup();
    assert(std::chrono::steady_clock::now()-start<2s);
    std::cout<<"Linux native capture modes, exact frame sizes, rendering, virtual microphone and unplug recovery passed\n";
}
