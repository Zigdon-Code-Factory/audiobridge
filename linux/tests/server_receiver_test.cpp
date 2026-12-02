#include "audiobridge_linux.h"
#include "audio_render.h"
#include "pulse_connection.h"
#include <json-glib/json-glib.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>
#include <array>

using namespace std::chrono_literals;
std::mutex mutex;
std::map<std::string,std::string> events;
void event(const char* type,const char* value) {
    std::lock_guard<std::mutex> lock(mutex);events[type]=value;
}
std::string state(const char* method) {
    std::lock_guard<std::mutex> lock(mutex);return events[method];
}
template<class F>void eventually(F f,int ms=3500){
    auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(ms);
    while(!f()&&std::chrono::steady_clock::now()<end)std::this_thread::sleep_for(20ms);
    assert(f());
}
bool field(const char* name){
    auto s=state("onDesktopState");
    g_autoptr(JsonParser) parser=json_parser_new();
    if(!json_parser_load_from_data(parser,s.c_str(),s.size(),nullptr))return false;
    auto* root=json_parser_get_root(parser);
    if(!JSON_NODE_HOLDS_OBJECT(root))return false;
    auto* obj=json_node_get_object(root);
    if(!json_object_has_member(obj,"settings"))return false;
    auto* settings=json_object_get_object_member(obj,"settings");
    return settings&&json_object_has_member(settings,name)&&json_object_get_boolean_member(settings,name);
}
int revision(){
    auto s=state("onDesktopState");
    g_autoptr(JsonParser) parser=json_parser_new();
    if(!json_parser_load_from_data(parser,s.c_str(),s.size(),nullptr))return 0;
    auto* root=json_parser_get_root(parser);if(!JSON_NODE_HOLDS_OBJECT(root))return 0;
    auto* obj=json_node_get_object(root);
    if(!json_object_has_member(obj,"settings"))return 0;
    auto* settings=json_object_get_object_member(obj,"settings");
    return settings?json_object_get_int_member(settings,"revision"):0;
}
void control(int id,int command,int value){
    assert(revision()>0);
    assert(ab_send_desktop_control(id,revision(),command,value));
    eventually([&]{
        auto s=state("onDesktopResult");
        return s.find("\"request\":"+std::to_string(id))!=std::string::npos ||
            s.find("\"id\":"+std::to_string(id))!=std::string::npos;
    });
    assert(state("onDesktopResult").find("\"ok\":true")!=std::string::npos);
}
int main(int argc,char** argv) {
    assert(argc==2);
    assert(PulseConnection::devices().defaultSink=="ab_test_output");
    ab_set_event_handler(event);
    ab_prepare_connect();
    const std::string key="v2:"+std::string(64,'a');
    char* result=ab_connect("127.0.0.1",std::stoi(argv[1]),"Linux E2E Receiver","linux-e2e-receiver",key.c_str());
    assert(result&&std::string(result)=="accepted");ab_free_string(result);
    assert(ab_is_dtls_active());
    eventually([]{return state("onDesktopState").find("\"admin\":true")!=std::string::npos&&revision()>0;});
    eventually([]{return state("onStreamConfig").find("\"pcm\":true")!=std::string::npos;});
    eventually([]{return ab_player_latency_ms()>0;},4000);
    auto previous=revision();
    control(1,3,0); // PCM -> Opus through the actual server's UI-thread controls
    eventually([&]{return revision()>previous&&state("onStreamConfig").find("\"pcm\":false")!=std::string::npos;});
    previous=revision();
    control(2,2,10);
    eventually([&]{return revision()>previous&&state("onStreamConfig").find("\"samples\":480")!=std::string::npos;});
    ab_send_ping();eventually([]{return ab_get_rtt()>0;});
    // Actual receiver microphone uses the synthetic default input; the
    // server must accept a return stream and safely switch to local capture.
    const char* error=nullptr;
    ab_mic_set_muted(true);
    assert(ab_audio_apply(false,true,"auto",&error));
    assert(ab_get_audio_state().mic_capturing);
    previous=revision();
    control(3,13,1);
    eventually([&]{return revision()>previous&&field("localMicEnabled")&&field("localMicRunning");},4500);
    previous=revision();
    control(4,13,0);
    eventually([&]{return revision()>previous&&!field("localMicEnabled")&&!field("localMicRunning");});
    ab_audio_shutdown();
    ab_disconnect();
    assert(!ab_is_connected());
    ab_set_event_handler(nullptr);
    std::cout<<"Actual Linux server + native Flutter receiver: encrypted stream, codec/frame tuning, Admin control, mic return and PC mic handover passed\n";
}
