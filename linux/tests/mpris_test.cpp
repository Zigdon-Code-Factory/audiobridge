#include "linux_platform.h"
#include <gio/gio.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <thread>
#include <iostream>

static const char xml[]=R"xml(<node><interface name="org.mpris.MediaPlayer2.Player">
<method name="PlayPause"/><method name="Next"/><method name="Previous"/>
<property name="Metadata" type="a{sv}" access="read"/>
<property name="PlaybackStatus" type="s" access="read"/>
<property name="Position" type="x" access="read"/>
</interface></node>)xml";
int main(){
    // Caller runs inside dbus-run-session: do not register a fixture on the
    // user's running desktop bus.
    std::atomic<bool> ready{false};std::atomic<int> actions{0};
    GMainLoop* loop=nullptr;
    std::thread worker([&]{
        auto* ctx=g_main_context_new();g_main_context_push_thread_default(ctx);
        loop=g_main_loop_new(ctx,FALSE);
        g_autoptr(GDBusConnection) bus=g_bus_get_sync(G_BUS_TYPE_SESSION,nullptr,nullptr);
        assert(bus);
        g_autoptr(GDBusNodeInfo) info=g_dbus_node_info_new_for_xml(xml,nullptr);assert(info);
        GDBusInterfaceVTable handlers{};
        handlers.method_call=[](GDBusConnection*,const gchar*,const gchar*,const gchar*,const gchar*,GVariant*,GDBusMethodInvocation* invocation,gpointer data){
            ++*static_cast<std::atomic<int>*>(data);
            g_dbus_method_invocation_return_value(invocation,nullptr);
        };
        handlers.get_property=[](GDBusConnection*,const gchar*,const gchar*,const gchar*,const gchar* property,GError**,gpointer)->GVariant*{
            std::string name=property;
            if(name=="PlaybackStatus")return g_variant_new_string("Playing");
            if(name=="Position")return g_variant_new_int64(12345000);
            if(name=="Metadata"){
                GVariantBuilder metadata;g_variant_builder_init(&metadata,G_VARIANT_TYPE("a{sv}"));
                g_variant_builder_add(&metadata,"{sv}","xesam:title",g_variant_new_string("Fixture \"track\""));
                const char* artists[]={"One","Two",nullptr};
                g_variant_builder_add(&metadata,"{sv}","xesam:artist",g_variant_new_strv(artists,-1));
                g_variant_builder_add(&metadata,"{sv}","xesam:album",g_variant_new_string("Album"));
                g_variant_builder_add(&metadata,"{sv}","mpris:length",g_variant_new_int64(98765000));
                return g_variant_builder_end(&metadata);
            }
            return nullptr;
        };
        auto object=g_dbus_connection_register_object(bus,"/org/mpris/MediaPlayer2",info->interfaces[0],&handlers,&actions,nullptr,nullptr);
        assert(object);
        g_autoptr(GVariant) name=g_dbus_connection_call_sync(bus,"org.freedesktop.DBus","/org/freedesktop/DBus",
            "org.freedesktop.DBus","RequestName",g_variant_new("(su)","org.mpris.MediaPlayer2.AudioBridgeFixture",0),
            G_VARIANT_TYPE("(u)"),G_DBUS_CALL_FLAGS_NONE,1000,nullptr,nullptr);
        assert(name);
        ready=true;
        g_main_loop_run(loop);
        g_dbus_connection_unregister_object(bus,object);
        g_main_loop_unref(loop);g_main_context_pop_thread_default(ctx);g_main_context_unref(ctx);
    });
    while(!ready)std::this_thread::sleep_for(std::chrono::milliseconds(10));
    auto media=LinuxPlatform::mediaInfo();
    assert(media.find(R"json(Fixture \"track\")json")!=std::string::npos);
    assert(media.find("One, Two")!=std::string::npos);
    assert(media.find("\"s\":1")!=std::string::npos&&media.find("\"p\":12345")!=std::string::npos&&media.find("\"d\":98765")!=std::string::npos);
    for(int action:{0x10,0x11,0x12})assert(LinuxPlatform::mediaAction(action).empty());
    assert(actions==3);
    g_main_loop_quit(loop);worker.join();
    std::cout<<"MPRIS metadata, timeline and transport actions passed\n";
}
