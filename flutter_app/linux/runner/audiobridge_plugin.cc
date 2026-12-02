#include "audiobridge_plugin.h"
#include "../native/audiobridge_linux.h"

#include <glib/gstdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace {
// Schedule on GTK, never invoke Flutter's messenger from a PA/network thread.
// The destroy callback also frees any unprocessed work on application exit.
void post(std::function<void()> fn) {
    auto* task = new std::function<void()>(std::move(fn));
    g_idle_add_full(G_PRIORITY_DEFAULT, [](gpointer data) -> gboolean {
        (*static_cast<std::function<void()>*>(data))();
        return G_SOURCE_REMOVE;
    }, task, [](gpointer data) { delete static_cast<std::function<void()>*>(data); });
}

FlValue* arg(FlMethodCall* call, const char* name) {
    auto* value = fl_method_call_get_args(call);
    return value && fl_value_get_type(value) == FL_VALUE_TYPE_MAP
        ? fl_value_lookup_string(value, name) : nullptr;
}
std::string asString(FlValue* value, const char* fallback = "") {
    return value && fl_value_get_type(value) == FL_VALUE_TYPE_STRING
        ? fl_value_get_string(value) : fallback;
}
int64_t asInt(FlValue* value, int64_t fallback = 0) {
    return value && fl_value_get_type(value) == FL_VALUE_TYPE_INT
        ? fl_value_get_int(value) : fallback;
}
bool asBool(FlValue* value) {
    return value && fl_value_get_type(value) == FL_VALUE_TYPE_BOOL && fl_value_get_bool(value);
}
double asDouble(FlValue* value, double fallback) {
    if (value && fl_value_get_type(value) == FL_VALUE_TYPE_FLOAT) return fl_value_get_float(value);
    if (value && fl_value_get_type(value) == FL_VALUE_TYPE_INT) return fl_value_get_int(value);
    return fallback;
}

void reply(FlMethodCall* call, FlValue* value = nullptr) {
    g_autoptr(FlValue) owned = value;
    g_autoptr(FlMethodResponse) response = FL_METHOD_RESPONSE(fl_method_success_response_new(owned));
    fl_method_call_respond(call, response, nullptr);
}
void fail(FlMethodCall* call, const char* code, const char* message) {
    g_autoptr(FlMethodResponse) response = FL_METHOD_RESPONSE(fl_method_error_response_new(code, message, nullptr));
    fl_method_call_respond(call, response, nullptr);
}
void set(FlValue* map, const char* key, FlValue* value) {
    fl_value_set_string_take(map, key, value);
}
FlValue* audioState() {
    auto state = ab_get_audio_state();
    auto* map = fl_value_new_map();
    set(map, "playing", fl_value_new_bool(state.playing));
    set(map, "muted", fl_value_new_bool(state.muted));
    set(map, "volume", fl_value_new_float(state.volume));
    // App gain is independent from the OS mixer, whose device volume is not
    // changed by AudioBridge.
    set(map, "micRequested", fl_value_new_bool(state.mic_requested));
    set(map, "recording", fl_value_new_bool(state.mic_capturing));
    set(map, "micMuted", fl_value_new_bool(state.mic_requested && state.mic_muted));
    return map;
}
const char* audioError(const std::string& error) {
    if (error == "AUDIO_SERVER") return "Could not open PulseAudio/PipeWire. Check your running audio service.";
    if (error == "NO_BLUETOOTH_MIC") return "No Bluetooth input is available. Enable the headset microphone profile in system sound settings.";
    if (error == "NO_HANDSET_MIC") return "No matching microphone input is available in system sound settings.";
    if (error == "NOT_CONNECTED") return "Microphone return requires an active connection and microphone access.";
    if (error == "PLAYBACK_FAILED") return "Could not open the system's default playback device.";
    return "Could not open the selected microphone. Check system sound settings.";
}

class Bridge;
std::unique_ptr<Bridge> bridge;
using Call = std::shared_ptr<FlMethodCall>;

class Bridge {
public:
    explicit Bridge(FlBinaryMessenger* messenger) {
        g_autoptr(FlStandardMethodCodec) codec = fl_standard_method_codec_new();
        channel_ = fl_method_channel_new(messenger, "com.audiobridge/audio", FL_METHOD_CODEC(codec));
        fl_method_channel_set_method_call_handler(channel_, [](FlMethodChannel*, FlMethodCall* call, gpointer data) {
            static_cast<Bridge*>(data)->handle(call);
        }, this, nullptr);
        worker_ = std::thread([this] { run(); });
        ab_set_event_handler([](const char* method, const char* data) {
            post([method = std::string(method), data = std::string(data)] {
                if (bridge) bridge->event(method, data);
            });
        });
    }

    ~Bridge() {
        ab_set_event_handler(nullptr);
        fl_method_channel_set_method_call_handler(channel_, nullptr, nullptr, nullptr);
        ab_cancel_connect();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            jobs_.clear();
        }
        cv_.notify_all();
        worker_.join();
        ab_disconnect();
        g_object_unref(channel_);
    }

    void event(const std::string& method, const std::string& data) {
        if (method == "onDisconnected") {
            // Stop native audio even if Dart is busy or its callback fails.
            ab_cancel_connect();
            enqueue([] { ab_disconnect(); });
        }
        g_autoptr(FlValue) value = fl_value_new_string(data.c_str());
        fl_method_channel_invoke_method(channel_, method.c_str(), value, nullptr, nullptr, nullptr);
    }

private:
    void enqueue(std::function<void()> job) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!stopping_) {
            jobs_.push_back(std::move(job));
            cv_.notify_one();
        }
    }
    void run() {
        while (true) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [&] { return stopping_ || !jobs_.empty(); });
                if (stopping_) return;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            job();
        }
    }
    void async(FlMethodCall* call, std::function<void(Call)> job) {
        auto owned = Call(FL_METHOD_CALL(g_object_ref(call)), [](FlMethodCall* c) { g_object_unref(c); });
        enqueue([owned, job = std::move(job)] { job(owned); });
    }
    void apply(FlMethodCall* call, const std::string& method, const std::string& source, bool muted) {
        async(call, [this, method, source, muted](Call call) {
            const auto state = ab_get_audio_state();
            bool play = state.playing, capture = state.mic_requested;
            bool ok = true;
            const char* code = nullptr;
            if (method == "startAudio") play = true;
            else if (method == "stopAudio") play = false;
            else if (method == "startRecording") {
                capture = true;
                micSource_ = source;
                ab_mic_set_muted(muted);
            } else if (method == "stopRecording") capture = false;
            if (method == "stopAudio") {
                // Full playback shutdown always stops capture too.
                ab_audio_shutdown();
            } else {
                ok = ab_audio_apply(play, capture, micSource_.c_str(), &code);
            }
            post([call, method, ok, error = std::string(code ? code : "")] {
                if (!bridge) return;
                if (!ok && !error.empty()) fail(call.get(), error.c_str(), audioError(error));
                else if (method == "startAudio" || method == "startRecording") reply(call.get(), fl_value_new_bool(ok));
                else reply(call.get());
            });
        });
    }

    void handle(FlMethodCall* call) {
        const std::string method(fl_method_call_get_name(call));
        auto* args = fl_method_call_get_args(call);
        if (method == "requestPermissions" || method == "updateServiceState") {
            // Native Linux has no Android foreground-service or permission API.
            reply(call);
        } else if (method == "getAppDirectory") {
            // Avoid storing saved pairing secrets in a world-readable directory.
            g_autofree char* path = g_build_filename(g_get_user_data_dir(), "audiobridge-client", nullptr);
            GStatBuf st{};
            if (g_mkdir_with_parents(path, 0700) != 0 ||
                g_lstat(path, &st) != 0 || !S_ISDIR(st.st_mode) ||
                st.st_uid != getuid() || g_chmod(path, 0700) != 0)
                fail(call, "STORAGE", "Cannot create the private AudioBridge data directory.");
            else reply(call, fl_value_new_string(path));
        } else if (method == "connect") {
            if (connecting_) {
                fail(call, "BUSY", "A connection attempt is already running.");
                return;
            }
            const auto ip = asString(arg(call, "ip"));
            const auto port = asInt(arg(call, "port"), 4012);
            const auto name = asString(arg(call, "deviceName"), "AudioBridge");
            const auto id = asString(arg(call, "deviceId"));
            const auto psk = asString(arg(call, "pskHex"));
            if (ip.empty() || port < 1 || port > 65535 || id.empty() || id == "unknown") {
                fail(call, "INVALID_CONNECTION", "Invalid server or device identity.");
                return;
            }
            connecting_ = true;
            ab_prepare_connect();
            async(call, [ip, port, name, id, psk](Call call) {
                char* raw = ab_connect(ip.c_str(), static_cast<int32_t>(port), name.c_str(), id.c_str(), psk.c_str());
                std::string result = raw ? raw : "error|out_of_memory";
                ab_free_string(raw);
                post([call, result] {
                    if (!bridge) return;
                    bridge->connecting_ = false;
                    reply(call.get(), fl_value_new_string(result.c_str()));
                });
            });
        } else if (method == "disconnect") {
            // Cancellation is immediate even while the worker is awaiting a
            // pairing approval. Joining/closing resources remains off GTK.
            ab_cancel_connect();
            async(call, [](Call call) {
                ab_disconnect();
                post([call] { if (bridge) reply(call.get()); });
            });
        } else if (method == "startAudio" || method == "stopAudio" ||
                   method == "startRecording" || method == "stopRecording") {
            const auto source = asString(arg(call, "micSource"), "auto");
            if (method == "startRecording" && source != "auto" && source != "phone" && source != "bluetooth") {
                fail(call, "INVALID_SOURCE", "Unknown microphone source.");
                return;
            }
            apply(call, method, source, asBool(arg(call, "muted")));
        } else if (method == "setMicMuted") {
            async(call, [muted = asBool(args)](Call call) {
                ab_mic_set_muted(muted);
                post([call] { if (bridge) reply(call.get()); });
            });
        } else if (method == "setMuted") {
            ab_player_set_muted(asBool(args));
            reply(call);
        } else if (method == "setVolume") {
            ab_player_set_volume(asDouble(args, 1.0));
            reply(call);
        } else if (method == "feedAudio") {
            // Only the authenticated native transport may submit audio on Linux.
            // This legacy Android channel entry is not used by Flutter.
            fail(call, "UNSUPPORTED", "Linux audio is received over the authenticated native connection.");
        } else if (method == "getLatency") {
            reply(call, fl_value_new_float(ab_player_latency_ms()));
        } else if (method == "getLatencyBreakdown") {
            auto* map = fl_value_new_map();
            set(map, "jitterBufferMs", fl_value_new_float(ab_player_latency_ms()));
            set(map, "outputBufferMs", fl_value_new_float(ab_output_latency_ms()));
            reply(call, map);
        } else if (method == "getAudioLevels") {
            auto* map = fl_value_new_map();
            set(map, "output", fl_value_new_float(ab_player_output_peak()));
            set(map, "input", fl_value_new_float(ab_mic_input_peak()));
            reply(call, map);
        } else if (method == "getAudioState") {
            reply(call, audioState());
        } else if (method == "sendControl") {
            const auto command = asInt(args);
            if (command >= 0 && command <= 255) ab_send_control(command);
            reply(call);
        } else if (method == "sendDesktopControl") {
            const auto request = asInt(arg(call, "request"), -1);
            const auto revision = asInt(arg(call, "revision"), -1);
            const auto command = asInt(arg(call, "command"), -1);
            auto* value = arg(call, "value");
            if (request < 0 || request > UINT32_MAX || revision < 0 || revision > UINT32_MAX ||
                command < 0 || command > UINT32_MAX || !value || fl_value_get_type(value) != FL_VALUE_TYPE_INT ||
                asInt(value) < INT32_MIN || asInt(value) > INT32_MAX) {
                fail(call, "invalid_control", "Invalid desktop control request.");
            } else {
                reply(call, fl_value_new_bool(ab_send_desktop_control(request, revision, command, asInt(value))));
            }
        } else if (method == "sendKeepalive") {
            // Linux transport also maintains heartbeat while Flutter is busy.
            ab_send_keepalive();
            reply(call);
        } else if (method == "sendPing") {
            ab_send_ping();
            reply(call);
        } else if (method == "getRtt") {
            reply(call, fl_value_new_float(ab_get_rtt()));
        } else if (method == "isConnected") {
            reply(call, fl_value_new_bool(ab_is_connected()));
        } else if (method == "isDtlsActive") {
            reply(call, fl_value_new_bool(ab_is_dtls_active()));
        } else {
            g_autoptr(FlMethodResponse) response = FL_METHOD_RESPONSE(fl_method_not_implemented_response_new());
            fl_method_call_respond(call, response, nullptr);
        }
    }

    FlMethodChannel* channel_;
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    bool stopping_ = false;  // protected by mutex_
    bool connecting_ = false; // GTK only
    std::string micSource_ = "auto"; // worker only
};
} // namespace

void audiobridge_register(FlBinaryMessenger* messenger) {
    if (!bridge) bridge = std::make_unique<Bridge>(messenger);
}
void audiobridge_shutdown() { bridge.reset(); }
