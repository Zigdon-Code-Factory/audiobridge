#include "pulse_connection.h"
#include <algorithm>
#include <cstring>

bool pulseVirtualEndpoint(const std::string& name) {
    return name.rfind("audiobridge_mic_", 0) == 0 || name.rfind("audiobridge_microphone", 0) == 0;
}

bool PulseConnection::open() {
    if (loop_) return true;
    loop_ = pa_threaded_mainloop_new();
    if (!loop_) return false;
    context_ = pa_context_new(pa_threaded_mainloop_get_api(loop_), "AudioBridge Server");
    if (!context_ || pa_threaded_mainloop_start(loop_) < 0) {
        if (context_) pa_context_unref(context_);
        pa_threaded_mainloop_free(loop_);
        loop_ = nullptr; context_ = nullptr;
        return false;
    }
    lock();
    bool ok = pa_context_connect(context_, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) >= 0 &&
        waitLocked([&] { auto state=pa_context_get_state(context_); return state==PA_CONTEXT_READY || !PA_CONTEXT_IS_GOOD(state); }) &&
        pa_context_get_state(context_) == PA_CONTEXT_READY;
    unlock();
    if (!ok) close();
    return ok;
}
void PulseConnection::close() {
    if (!loop_) return;
    lock();
    pa_context_set_state_callback(context_, nullptr, nullptr);
    pa_context_set_subscribe_callback(context_, nullptr, nullptr);
    pa_context_disconnect(context_);
    pa_context_unref(context_);
    context_ = nullptr;
    unlock();
    pa_threaded_mainloop_stop(loop_);
    pa_threaded_mainloop_free(loop_);
    loop_ = nullptr;
}
bool PulseConnection::operationLocked(pa_operation* op, const bool& done) {
    if (!op) return false;
    const bool ok = waitLocked([&] { return done || pa_operation_get_state(op)!=PA_OPERATION_RUNNING; }) && done;
    if (pa_operation_get_state(op)==PA_OPERATION_RUNNING) pa_operation_cancel(op);
    pa_operation_unref(op);
    return ok;
}
bool PulseConnection::devicesLocked(PulseDevices& result) {
    struct State { PulseDevices* list; bool done=false, error=false; } state{&result};
    auto* op = pa_context_get_server_info(context_, [](pa_context*, const pa_server_info* info, void* data) {
        auto& s=*static_cast<State*>(data);
        if (info) {
            s.list->defaultSink = info->default_sink_name ? info->default_sink_name : "";
            s.list->defaultSource = info->default_source_name ? info->default_source_name : "";
        } else s.error=true;
        s.done=true;
    }, &state);
    if (!operationLocked(op,state.done) || state.error) return false;
    state.done=false;
    op=pa_context_get_sink_info_list(context_, [](pa_context*, const pa_sink_info* i, int eol, void* data) {
        auto& s=*static_cast<State*>(data);
        if (eol) { s.done=true; s.error=eol<0; return; }
        if (i && i->name) s.list->sinks.push_back({i->name,i->description?i->description:i->name,
            i->monitor_source_name?i->monitor_source_name:"","",pulseVirtualEndpoint(i->name),i->owner_module});
    },&state);
    if (!operationLocked(op,state.done) || state.error) return false;
    state.done=false;
    op=pa_context_get_source_info_list(context_, [](pa_context*, const pa_source_info* i, int eol, void* data) {
        auto& s=*static_cast<State*>(data);
        if (eol) { s.done=true; s.error=eol<0; return; }
        if (i && i->name) s.list->sources.push_back({i->name,i->description?i->description:i->name,"",
            i->monitor_of_sink_name?i->monitor_of_sink_name:"",
            pulseVirtualEndpoint(i->name),i->owner_module});
    }, &state);
    return operationLocked(op,state.done) && !state.error;
}
bool PulseConnection::streamReadyLocked(pa_stream* stream) {
    return waitLocked([&] { auto s=pa_stream_get_state(stream); return s==PA_STREAM_READY || !PA_STREAM_IS_GOOD(s) ||
        pa_context_get_state(context_)!=PA_CONTEXT_READY; }) && pa_stream_get_state(stream)==PA_STREAM_READY;
}
PulseDevices PulseConnection::devices() {
    PulseConnection p; PulseDevices ds;
    if (!p.open()) return ds;
    p.lock(); p.devicesLocked(ds); p.unlock();
    return ds;
}
uint32_t PulseConnection::loadModule(const char* name, const std::string& args) {
    struct State { uint32_t id=PA_INVALID_INDEX; bool done=false; } s;
    lock();
    auto* op=pa_context_load_module(context_,name,args.c_str(),[](pa_context*,uint32_t id,void* data) {
        auto& s=*static_cast<State*>(data); s.id=id; s.done=true;
    },&s);
    const bool ok=operationLocked(op,s.done);
    unlock();
    return ok?s.id:PA_INVALID_INDEX;
}
bool PulseConnection::unloadModule(uint32_t id) {
    if (id==PA_INVALID_INDEX) return true;
    struct State { bool done=false, success=false; } s;
    lock();
    auto* op=pa_context_unload_module(context_,id,[](pa_context*,int ok,void* data) {
        auto& s=*static_cast<State*>(data); s.done=true; s.success=ok!=0;
    },&s);
    bool ok=operationLocked(op,s.done) && s.success;
    unlock(); return ok;
}
void pulseCloseStream(pa_stream*& stream) {
    if(!stream) return;
    pa_stream_set_state_callback(stream,nullptr,nullptr);
    pa_stream_set_write_callback(stream,nullptr,nullptr);
    pa_stream_set_read_callback(stream,nullptr,nullptr);
    pa_stream_set_moved_callback(stream,nullptr,nullptr);
    pa_stream_disconnect(stream); pa_stream_unref(stream); stream=nullptr;
}

bool PulseConnection::moduleMatches(uint32_t id,const char* name,const std::string& argument){
    if(id==PA_INVALID_INDEX)return false;
    struct State {const char* name;const std::string* argument;bool done=false,match=false;} s{name,&argument};
    lock();
    auto* op=pa_context_get_module_info(context_,id,[](pa_context*,const pa_module_info* info,int eol,void* data){
        auto& s=*static_cast<State*>(data);
        if(eol){s.done=true;return;}
        if(info&&info->name&&info->argument&&strcmp(info->name,s.name)==0&&
            std::string(info->argument).find(*s.argument)!=std::string::npos)s.match=true;
    },&s);
    const bool ok=operationLocked(op,s.done)&&s.match;
    unlock();return ok;
}
