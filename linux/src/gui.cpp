#include "gui.h"
#include "gui_html.h"
#include "network.h"
#include "app_updater.h"
#include "linux_platform.h"
#include <gio/gio.h>
#include <json-glib/json-glib.h>

#include <sstream>
#include <ctime>
#include <algorithm>
#include <cstdlib>

#ifdef _WIN32
#include <Windows.h>
#include <shellapi.h>
#endif

// ---- Helpers ----

std::string ServerGui::wideToUtf8(const std::wstring& ws) { return LinuxPlatform::utf8(ws); }

std::string ServerGui::escapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", (unsigned char)c);
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

// Parse first integer from JSON array like "[15]"
static int parseFirstInt(const std::string& args) {
    g_autoptr(JsonParser) p=json_parser_new();
    if(!json_parser_load_from_data(p,args.c_str(),args.size(),nullptr))return -1;
    auto* root=json_parser_get_root(p);
    if(!JSON_NODE_HOLDS_ARRAY(root))return -1;
    auto* array=json_node_get_array(root);
    if(!json_array_get_length(array))return -1;
    auto* node=json_array_get_element(array,0);
    return JSON_NODE_HOLDS_VALUE(node)?static_cast<int>(json_node_get_int(node)):-1;
}
static std::string parseFirstString(const std::string& args) {
    g_autoptr(JsonParser) p=json_parser_new();
    if(!json_parser_load_from_data(p,args.c_str(),args.size(),nullptr))return {};
    auto* root=json_parser_get_root(p);
    if(!JSON_NODE_HOLDS_ARRAY(root))return {};
    auto* array=json_node_get_array(root);
    if(!json_array_get_length(array))return {};
    auto* node=json_array_get_element(array,0);
    if(!JSON_NODE_HOLDS_VALUE(node)||json_node_get_value_type(node)!=G_TYPE_STRING)return {};
    auto* text=json_node_get_string(node);return text?text:"";
}

// ---- Constructor / Destructor ----

ServerGui::ServerGui() {}
ServerGui::~ServerGui() { updater_.reset(); }

// ---- Initialize ----

bool ServerGui::initialize(const std::string& title) {
    try {
        webview_ = std::make_unique<webview::webview>(
#ifdef _DEBUG
            true,
#else
            false,
#endif
            nullptr
        );
    } catch (const webview::exception& e) {
        fprintf(stderr, "Failed to create webview: %s\n", e.what());
        return false;
    }

    webview_->set_title("AudioBridge Server -- " + title);
    webview_->set_size(1120, 860, WEBVIEW_HINT_NONE);
    webview_->set_size(640, 600, WEBVIEW_HINT_MIN);

    updater_ = std::make_unique<AppUpdater>([this] {
        webview_->dispatch([this] { webview_->terminate(); });
    });
    setupBindings();
    webview_->set_html(gui_html::linuxHtml());

    return true;
}

// ---- Run ----

void ServerGui::run() {
    if (!webview_) return;
    if (!tickTimer_.start()) fprintf(stderr, "Could not start native server tick timer\n");
    webview_->run();
    tickTimer_.stop();
}
void ServerGui::runForTest(unsigned milliseconds) {
    if(!webview_)return;
    guint source=g_timeout_add(milliseconds,[](gpointer data)->gboolean {
        auto* self=static_cast<ServerGui*>(data);
        self->webview_->terminate();
        return G_SOURCE_REMOVE;
    },this);
    run();
    if(g_main_context_find_source_by_id(nullptr,source))g_source_remove(source);
}

// ---- Bindings ----

void ServerGui::setupBindings() {
    webview_->bind("_checkForUpdates", [this](const std::string&) -> std::string {
        updater_->check();
        return "{}";
    });
    webview_->bind("_installUpdate", [this](const std::string&) -> std::string {
        updater_->install();
        return "{}";
    });
    webview_->bind("_setPeerRole", [this](const std::string& args) -> std::string {
        const auto input = parseFirstString(args);
        if (input.size() < 3 || (input[0] != '0' && input[0] != '1') || input[1] != ':') return "{\"applied\":false}";
        const bool ok = onPeerRole_ && onPeerRole_(input.substr(2), input[0] == '1');
        return ok ? "{\"applied\":true}" : "{\"applied\":false}";
    });
    webview_->bind("_setVideoSharing", [this](const std::string& args) -> std::string {
        const int v = parseFirstInt(args);
        if (!onVideoSharing_ || (v != 0 && v != 1)) return R"({"applied":false})";
        return onVideoSharing_(v != 0) ? R"({"applied":true})" : R"({"applied":false})";
    });
    webview_->bind("_setRemoteControl", [this](const std::string& args) -> std::string {
        const int v = parseFirstInt(args);
        if (!onRemoteControl_ || (v != 0 && v != 1)) return R"({"applied":false})";
        onRemoteControl_(v != 0);
        return R"({"applied":true})";
    });
    webview_->bind("_voiceSettings", [this](const std::string& args) -> std::string {
        if (onVoiceChange_) onVoiceChange_(parseFirstString(args));
        return "{}";
    });
    webview_->bind("_voiceRecord", [this](const std::string& args) -> std::string {
        if (onVoiceRecord_) onVoiceRecord_(parseFirstInt(args) != 0);
        return "{}";
    });
    webview_->bind("_voiceClip", [this](const std::string& args) -> std::string {
        return onVoiceClip_ ? onVoiceClip_(parseFirstInt(args) != 0) : "null";
    });
    // The webview can refresh immediately, but server maintenance does not
    // depend on JavaScript polling (which is throttled in the background).
    webview_->bind("_tick", [this](const std::string& /*args*/) -> std::string {
        tickTimer_.refresh();
        return buildStateJson();
    });

    // _setJitter: user moved jitter slider
    webview_->bind("_setJitter", [this](const std::string& args) -> std::string {
        int ms = parseFirstInt(args);
        if (ms < 0) ms = 0;
        if (ms > 150) ms = 150;
        jitterBufferMs_ = ms;
        if (onJitterChange_) onJitterChange_(ms);
        return "{}";
    });

    // _setFrameSize: user changed frame size select (2 => 2.5ms = 120 samples, 5, 10, 20)
    webview_->bind("_setFrameSize", [this](const std::string& args) -> std::string {
        int ms = parseFirstInt(args);
        if (ms != 2 && ms != 5 && ms != 10 && ms != 20) ms = 2;
        frameSizeMs_ = ms;
        if (onFrameSizeChange_) onFrameSizeChange_(ms);
        return "{}";
    });

    // _setCodec: user changed streaming codec ("pcm" or "opus")
    webview_->bind("_setCodec", [this](const std::string& args) -> std::string {
        std::string mode = parseFirstString(args);
        bool raw = (mode != "opus");
        rawPcm_ = raw;
        if (onCodecChange_) onCodecChange_(raw);
        return "{}";
    });

    // _approvePair: user clicked Approve
    webview_->bind("_approvePair", [this](const std::string& args) -> std::string {
        std::string clientId = parseFirstString(args);
        if (!clientId.empty() && onPairApprove_) {
            onPairApprove_(clientId);
            clearPairRequest();
        }
        return "{}";
    });

    // _denyPair: user clicked Deny
    webview_->bind("_denyPair", [this](const std::string& args) -> std::string {
        std::string clientId = parseFirstString(args);
        if (!clientId.empty() && onPairDeny_) {
            onPairDeny_(clientId);
            clearPairRequest();
        }
        return "{}";
    });

    // _revokePeer: user clicked revoke on a paired device
    webview_->bind("_revokePeer", [this](const std::string& args) -> std::string {
        std::string clientId = parseFirstString(args);
        const bool applied = !clientId.empty() && onRevoke_ && onRevoke_(clientId);
        return applied ? "{\"applied\":true}" : "{\"applied\":false}";
    });

    webview_->bind("_setLocalMic", [this](const std::string& args) -> std::string {
        const std::string error = onLocalMic_ ? onLocalMic_(parseFirstString(args), false) : "Unavailable";
        return error.empty() ? R"({"applied":true})" : R"({"applied":false,"error":")" + escapeJson(error) + "\"}";
    });
    webview_->bind("_selectLocalMic", [this](const std::string& args) -> std::string {
        const std::string error = onLocalMic_ ? onLocalMic_(parseFirstString(args), true) : "Unavailable";
        return error.empty() ? R"({"applied":true})" : R"({"applied":false,"error":")" + escapeJson(error) + "\"}";
    });

    // _setCaptureMode: user changed capture mode dropdown
    webview_->bind("_setCaptureMode", [this](const std::string& args) -> std::string {
        std::string mode = parseFirstString(args);
        bool loopback = (mode != "recording");
        const bool applied = onCaptureMode_ && onCaptureMode_(loopback);
        return applied ? "{\"applied\":true}" : "{\"applied\":false}";
    });

    webview_->bind("_openCableSetup", [](const std::string&) -> std::string {
        const bool ok=g_app_info_launch_default_for_uri("https://github.com/Zigdon-Code-Factory/audiobridge/blob/master/linux/README.md",nullptr,nullptr);
        return ok?"{\"applied\":true}":"{\"applied\":false}";
    });

    // _selectDevice: user changed sending device dropdown
    webview_->bind("_selectDevice", [this](const std::string& args) -> std::string {
        int index = parseFirstInt(args);
        std::wstring deviceId;
        {
            std::lock_guard<std::mutex> lock(dataMutex_);
            if (index == 0) {
                deviceId = L"";  // default device
            } else if (index > 0 && index - 1 < (int)audioDevices_.size()) {
                deviceId = audioDevices_[index - 1].id;
            } else return "{\"applied\":false}";
        }
        return onDeviceChange_&&onDeviceChange_(deviceId)?"{\"applied\":true}":"{\"applied\":false}";
    });

    // _selectOutDevice: user changed receiving device dropdown
    webview_->bind("_selectOutDevice", [this](const std::string& args) -> std::string {
        int index = parseFirstInt(args);
        std::wstring deviceId;
        {
            std::lock_guard<std::mutex> lock(dataMutex_);
            if (index == 0) {
                deviceId = L"";
            } else if (index > 0 && index - 1 < (int)outAudioDevices_.size()) {
                deviceId = outAudioDevices_[index - 1].id;
            } else return "{\"applied\":false}";
        }
        return onOutDeviceChange_&&onOutDeviceChange_(deviceId)?"{\"applied\":true}":"{\"applied\":false}";
    });
}

// ---- State JSON Builder ----

int ServerGui::getCurrentDeviceIndex() const {
    // Must be called with dataMutex_ held
    if (currentDeviceId_.empty()) return 0;
    for (size_t i = 0; i < audioDevices_.size(); i++) {
        if (audioDevices_[i].id == currentDeviceId_) return (int)(i + 1);
    }
    return 0;
}

int ServerGui::getCurrentOutDeviceIndex() const {
    // Must be called with dataMutex_ held
    if (currentOutDeviceId_.empty()) return 0;
    for (size_t i = 0; i < outAudioDevices_.size(); i++) {
        if (outAudioDevices_[i].id == currentOutDeviceId_) return (int)(i + 1);
    }
    return 0;
}

// Safe float-to-string that always uses '.' and handles nan/inf
static std::string jsonFloat(double v) {
    if (v != v) return "0";           // nan
    if (v > 1e308 || v < -1e308) return "0"; // inf
    char buf[64];
    snprintf(buf, sizeof(buf), "%.6g", v);
    return buf;
}

std::string ServerGui::buildStateJson() {
    std::lock_guard<std::mutex> lock(dataMutex_);
    std::string s;
    s.reserve(2048);
    s += "{";
    s += "\"update\":" + updater_->stateJson() + ",";
    s += "\"voice\":" + stats_.voiceJson + ",";
    s += "\"connected\":" + std::string(stats_.connected ? "true" : "false") + ",";
    s += "\"micOwner\":\"" + escapeJson(stats_.micOwner) + "\",";
    s += "\"clientCount\":" + std::to_string(stats_.clientCount) + ",";
    s += "\"paused\":" + std::string(stats_.paused ? "true" : "false") + ",";
    s += "\"clientName\":\"" + escapeJson(stats_.clientName) + "\",";
    s += "\"clientAddress\":\"" + escapeJson(stats_.clientAddress) + "\",";
    s += "\"packetsSent\":" + std::to_string(stats_.packetsSent) + ",";
    s += "\"bytesSent\":" + std::to_string(stats_.bytesSent) + ",";
    s += "\"kbps\":" + jsonFloat(stats_.kbps) + ",";
    s += "\"peakLevel\":" + jsonFloat(stats_.peakLevel) + ",";
    s += "\"micPeakLevel\":" + jsonFloat(stats_.micPeakLevel) + ",";
    s += "\"encrypted\":" + std::string(stats_.encrypted ? "true" : "false") + ",";
    s += "\"rawPcm\":" + std::string(stats_.rawPcm ? "true" : "false") + ",";
    s += "\"voiceQos\":" + std::string(stats_.voiceQos ? "true" : "false") + ",";
    s += "\"kernelTap\":" + std::string(stats_.kernelTap ? "true" : "false") + ",";
    s += "\"captureReady\":" + std::string(stats_.captureReady ? "true" : "false") + ",";
    s += "\"outputReady\":" + std::string(stats_.outputReady ? "true" : "false") + ",";
    if (stats_.videoSharingSupported)
        s += "\"videoSharing\":" + std::string(stats_.videoSharing ? "true" : "false") + ",";
    s += "\"remoteControl\":" + std::string(stats_.remoteControl ? "true" : "false") + ",";
    s += "\"localMic\":" + std::string(stats_.localMic ? "true" : "false") + ",";
    s += "\"localMicEnabled\":" + std::string(stats_.localMicEnabled ? "true" : "false") + ",";
    s += "\"localMicId\":\"" + escapeJson(wideToUtf8(stats_.localMicId)) + "\",";
    s += "\"localMicName\":\"" + escapeJson(stats_.localMicName) + "\",";
    s += "\"localMicError\":\"" + escapeJson(stats_.localMicError) + "\",";
    s += "\"localInputs\":[";
    for (const auto& entry : stats_.localInputs) {
        if (s.back() != '[') s += ",";
        s += "[\"" + escapeJson(wideToUtf8(entry.first)) + "\",\"" + escapeJson(wideToUtf8(entry.second)) + "\"]";
    }
    s += "],";
    s += "\"captureMode\":\"" + std::string(stats_.captureLoopback ? "loopback" : "recording") + "\",";
    s += "\"jitterBufferMs\":" + std::to_string(stats_.jitterBufferMs) + ",";
    s += "\"frameSizeMs\":" + std::to_string(stats_.frameSizeMs) + ",";
    s += "\"sequenceNum\":" + std::to_string(stats_.sequenceNum) + ",";
    s += "\"uptimeSeconds\":" + jsonFloat(stats_.uptimeSeconds) + ",";
    s += "\"serverName\":\"" + escapeJson(stats_.serverName) + "\",";
    s += "\"serverMac\":\"" + escapeJson(stats_.serverMac) + "\",";
    s += "\"clientRttMs\":" + jsonFloat(stats_.clientRttMs) + ",";

    // Pair request
    s += "\"pairRequest\":{";
    s += "\"pending\":" + std::string(pairRequest_.pending ? "true" : "false") + ",";
    s += "\"clientId\":\"" + escapeJson(pairRequest_.clientId) + "\",";
    s += "\"code\":\"" + escapeJson(pairRequest_.code) + "\",";
    s += "\"clientName\":\"" + escapeJson(pairRequest_.clientName) + "\"";
    s += "},";

    // Peers
    s += "\"peers\":[";
    for (size_t i = 0; i < approvedPeers_.size(); i++) {
        if (i > 0) s += ",";
        int64_t ts = (i < peerTimestamps_.size()) ? peerTimestamps_[i] : 0;
        s += "{\"id\":\"" + escapeJson(approvedPeers_[i].first) + "\",";
        s += "\"name\":\"" + escapeJson(approvedPeers_[i].second) + "\",";
        s += "\"lastConnected\":" + std::to_string(ts) + ",\"role\":\"" +
            (peerAdmins_[i] ? "admin" : "reader") + "\"}";
    }
    s += "],";

    // Logs
    s += "\"logs\":[";
    for (size_t i = 0; i < logMessages_.size(); i++) {
        if (i > 0) s += ",";
        s += "\"" + escapeJson(logMessages_[i]) + "\"";
    }
    s += "],";

    // Device lists - always include
    bool devChanged = devicesChanged_;
    if (devicesChanged_) devicesChanged_ = false;
    s += "\"devicesChanged\":" + std::string(devChanged ? "true" : "false") + ",";
    s += "\"defaultDeviceName\":\"" + escapeJson(defaultDeviceName_) + "\",";
    s += "\"defaultOutDeviceName\":\"" + escapeJson(defaultOutDeviceName_) + "\",";
    s += "\"devices\":[";
    for (size_t i = 0; i < audioDevices_.size(); i++) {
        if (i > 0) s += ",";
        s += "\"" + escapeJson(audioDevices_[i].name) + "\"";
    }
    s += "],\"currentDeviceIndex\":" + std::to_string(getCurrentDeviceIndex()) + ",";

    bool outDevChanged = outDevicesChanged_;
    if (outDevicesChanged_) outDevicesChanged_ = false;
    s += "\"outDevicesChanged\":" + std::string(outDevChanged ? "true" : "false") + ",";
    s += "\"outDevices\":[";
    for (size_t i = 0; i < outAudioDevices_.size(); i++) {
        if (i > 0) s += ",";
        s += "\"" + escapeJson(outAudioDevices_[i].name) + "\"";
    }
    s += "],\"currentOutDeviceIndex\":" + std::to_string(getCurrentOutDeviceIndex());

    s += "}";
    return s;
}

// ---- Thread-safe update methods ----

void ServerGui::updateStats(const ServerStats& stats) {
    std::lock_guard<std::mutex> lock(dataMutex_);
    stats_ = stats;
}

void ServerGui::updateApprovedPeers(const std::map<std::string, ApprovedPeer>& peers) {
    std::lock_guard<std::mutex> lock(dataMutex_);
    approvedPeers_.clear();
    peerTimestamps_.clear();
    peerAdmins_.clear();
    for (const auto& [id, peer] : peers) {
        approvedPeers_.push_back({peer.clientId, peer.clientName});
        peerTimestamps_.push_back(peer.lastConnected);
        peerAdmins_.push_back(peer.admin);
    }
}

std::string ServerGui::remoteDevicesJson() const {
    std::lock_guard<std::mutex> lock(dataMutex_);
    auto names = [&](const std::vector<DeviceEntry>& devices) {
        std::string json = "[\"System default\"";
        for (size_t index = 0; index < devices.size() && index < 8; ++index) {
            json += ",\"" + remoteLabel(devices[index].name, 36) + "\"";
        }
        return json + "]";
    };
    auto selectedName = [&](const std::vector<DeviceEntry>& devices, const std::wstring& selected, const std::string& defaultName) {
        std::string source = defaultName;
        if (!selected.empty()) {
            source = "Unavailable selected endpoint";
            for (const auto& entry : devices) {
                if (entry.id == selected) { source = entry.name; break; }
            }
        }
        return remoteLabel(source.empty() ? "System default unavailable" : source, 36);
    };
    return "\"inputs\":" + names(audioDevices_) + ",\"outputs\":" + names(outAudioDevices_) +
        ",\"inputName\":\"" + selectedName(audioDevices_, currentDeviceId_, defaultDeviceName_) + "\"" +
        ",\"outputName\":\"" + selectedName(outAudioDevices_, currentOutDeviceId_, defaultOutDeviceName_) + "\"" +
        ",\"deviceGeneration\":" + std::to_string(remoteDeviceGeneration_) +
        ",\"input\":" + std::to_string(getCurrentDeviceIndex()) +
        ",\"output\":" + std::to_string(getCurrentOutDeviceIndex());
}

// Bound escaped JSON by wire bytes so the periodic permission snapshot fits
// its datagram even with many endpoints. Keep complete UTF-8 code points.
std::string ServerGui::remoteLabel(const std::string& text, size_t maxBytes) {
    auto end = std::min(text.size(), maxBytes);
    for (;;) {
        while (end && end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
        const auto escaped = escapeJson(text.substr(0, end));
        if (escaped.size() <= maxBytes) return escaped;
        --end;
    }
}

std::string ServerGui::applyRemoteAudio(uint32_t command, int value) {
    if (!RemoteControl::valid({0,0,command,value})) return "Invalid setting value";
    if (command == 1 && onJitterChange_) { jitterBufferMs_ = value; onJitterChange_(value); return ""; }
    if (command == 2 && onFrameSizeChange_) { frameSizeMs_ = value; onFrameSizeChange_(value); return ""; }
    if (command == 3 && onCodecChange_) { rawPcm_ = value != 0; onCodecChange_(rawPcm_); return ""; }
    if (command == 4 && onCaptureMode_) return onCaptureMode_(value != 0) ? "" : "Capture mode failed; previous route restored";
    if (command == 5 || command == 6) {
        std::wstring device;
        {
            std::lock_guard<std::mutex> lock(dataMutex_);
            const auto& devices = command == 5 ? audioDevices_ : outAudioDevices_;
            if (value < 0 || value > 8 || value > static_cast<int>(devices.size())) return "Device no longer available";
            if (value) device = devices[value - 1].id;
        }
        const auto& callback = command == 5 ? onDeviceChange_ : onOutDeviceChange_;
        return callback && callback(device) ? "" : "Device change failed; check the desktop route";
    }
    return "Unsupported setting";
}

void ServerGui::showPairRequest(const std::string& clientId, const std::string& name, const std::string& code) {
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        pairRequest_ = {clientId, name, code, true};
    }
    // Push immediately via dispatch for responsiveness
    if (webview_) {
        // Use JSON-encoded strings with double quotes for safe JS embedding
        webview_->dispatch([this, clientId, name, code] {
            webview_->eval("showPairRequest(\"" + escapeJson(clientId) +
                          "\",\"" + escapeJson(name) + "\",\"" + escapeJson(code) + "\")");
        });
    }
}

void ServerGui::clearPairRequest() {
    std::lock_guard<std::mutex> lock(dataMutex_);
    pairRequest_.pending = false;
}

void ServerGui::addLogMessage(const std::string& msg) {
    std::lock_guard<std::mutex> lock(dataMutex_);
    time_t now = std::time(nullptr);
    struct tm t;
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    char timeBuf[16];
    snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
    logMessages_.push_back(std::string(timeBuf) + "  " + msg);
    if (logMessages_.size() > MAX_LOG_MESSAGES) {
        logMessages_.erase(logMessages_.begin());
    }
}

void ServerGui::updateDevices(const std::vector<std::pair<std::wstring, std::wstring>>& devices,
                              const std::wstring& currentId, const std::wstring& defaultName) {
    std::lock_guard<std::mutex> lock(dataMutex_);
    audioDevices_.clear();
    for (const auto& [id, name] : devices) {
        audioDevices_.push_back({id, wideToUtf8(name)});
    }
    currentDeviceId_ = currentId;
    defaultDeviceName_ = wideToUtf8(defaultName);
    devicesChanged_ = true;
    ++remoteDeviceGeneration_;
}

void ServerGui::updateOutDevices(const std::vector<std::pair<std::wstring, std::wstring>>& devices,
                               const std::wstring& currentId, const std::wstring& defaultName) {
    std::lock_guard<std::mutex> lock(dataMutex_);
    std::string retainedName = "Selected microphone destination";
    for (const auto& entry : outAudioDevices_) {
        if (entry.id == currentId) retainedName = entry.name;
    }
    outAudioDevices_.clear();
    bool selectionFound = currentId.empty();
    for (const auto& [id, name] : devices) {
        outAudioDevices_.push_back({id, wideToUtf8(name)});
        if (id == currentId) selectionFound = true;
    }
    if (!selectionFound) {
        if (retainedName.find(" (unavailable)") == std::string::npos) retainedName += " (unavailable)";
        outAudioDevices_.push_back({currentId, retainedName});
    }
    currentOutDeviceId_ = currentId;
    defaultOutDeviceName_ = wideToUtf8(defaultName);
    outDevicesChanged_ = true;
    ++remoteDeviceGeneration_;
}
