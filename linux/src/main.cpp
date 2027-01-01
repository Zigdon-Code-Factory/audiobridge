// Linux server orchestration adapted from the Windows 0.2.9 server.
#include <cstdio>
#include <cstring>
#include <ctime>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <cstdarg>
#include <cwctype>
#include <unistd.h>
#include <sys/stat.h>
#include "audio_capture.h"
#include "audio_render.h"
#include "virtual_microphone.h"
#include "voice_effects.h"
#include "opus_encoder.h"
#include "opus_decoder.h"
#include "network.h"
#include "window_stream.h"
#include "remote_input.h"
#include "gui.h"
#include "linux_platform.h"
#include "app_version.h"
#include "app_updater.h"

static std::string getExeDir() { return LinuxPlatform::exeDir(); }
static std::string applyRemoteMedia(int command) { return LinuxPlatform::mediaAction(command); }
static void logPrintf(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
}
static int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// --- Settings persistence ---

struct AppSettings {
    VoiceSettings voice;
    int jitterBufferMs = 10;
    int frameSizeMs = 2;           // 2 => 2.5ms (120 samples), 5, 10, or 20 ms
    bool rawPcm = true;            // true = zero-lookahead 16-bit PCM, false = Opus
    bool loopbackMode = true;
    std::string localMicSource = "off";   // "off" or a recording endpoint ID (UTF-8)
    std::string preferredLocalMic;        // selected endpoint even while passthrough is off
    std::string localMicName;             // display name of the selected PC microphone
    bool preferNativeMic = true;
    bool videoSharing = true;             // Admin devices may watch windows/displays
    bool remoteControl = false;           // Admin devices may use the mouse and a controller
    std::string inputDeviceName;   // empty = default
    std::string outputDeviceName;  // empty = default
};

static uint32_t samplesForFrameSetting(int frameSettingMs) {
    if (frameSettingMs == 2) return 120; // 2.5 ms @ 48 kHz
    if (frameSettingMs == 5) return 240;
    if (frameSettingMs == 10) return 480;
    if (frameSettingMs == 20) return 960;
    return 120;
}

static std::string labelForFrameSetting(int frameSettingMs) {
    return (frameSettingMs == 2) ? "2.5" : std::to_string(frameSettingMs);
}

static std::string getSettingsPath() {
    return LinuxPlatform::dataDir() + "/audiobridge_settings.txt";
}

static AppSettings loadSettings() {
    AppSettings s;
    std::ifstream file(getSettingsPath());
    if (!file.is_open()) return s;

    std::string line;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        if (key == "jitter") { try { s.jitterBufferMs = std::clamp(std::stoi(val), 0, 150); } catch (...) {} }
        else if (key == "frame") { try { int v = std::stoi(val); if (v==2||v==5||v==10||v==20) s.frameSizeMs = v; } catch (...) {} }
        else if (key == "codec") { s.rawPcm = (val != "opus"); }
        else if (key == "mode") { s.loopbackMode = (val != "recording"); }
        else if (key == "input") { s.inputDeviceName = val; }
        else if (key == "output") { s.outputDeviceName = val; }
        else if (key == "local_mic") s.localMicSource = val.empty() ? "off" : val;
        else if (key == "local_mic_name") s.localMicName = val;
        else if (key == "local_mic_preferred") s.preferredLocalMic = val;
        else if (key == "native_mic") { s.preferNativeMic = (val != "0"); }
        else if (key == "video_sharing") { s.videoSharing = (val != "0" && val != "false"); }
        else if (key == "remote_control") { s.remoteControl = (val == "1"); }
        else if (key == "voice") { s.voice = VoiceSettings::parse(val); }
    }
    return s;
}

static bool saveSettings(const AppSettings& s) {
    std::ostringstream file;
    file << "# AudioBridge settings\n";
    file << "jitter=" << s.jitterBufferMs << "\n";
    file << "frame=" << s.frameSizeMs << "\n";
    file << "codec=" << (s.rawPcm ? "pcm" : "opus") << "\n";
    file << "mode=" << (s.loopbackMode ? "loopback" : "recording") << "\n";
    file << "input=" << s.inputDeviceName << "\n";
    file << "output=" << s.outputDeviceName << "\n";
    file << "local_mic=" << s.localMicSource << "\n";
    auto name = s.localMicName;
    std::replace(name.begin(),name.end(),'\n',' ');
    std::replace(name.begin(),name.end(),'\r',' ');
    file << "local_mic_name=" << name << "\n";
    file << "local_mic_preferred=" << s.preferredLocalMic << "\n";
    file << "native_mic=" << (s.preferNativeMic ? "1" : "0") << "\n";
    file << "video_sharing=" << (s.videoSharing ? "1" : "0") << "\n";
    file << "remote_control=" << (s.remoteControl ? "1" : "0") << "\n";
    file << "voice=" << s.voice.serialize() << "\n";
    if (LinuxPlatform::atomicWrite(getSettingsPath(), file.str())) return true;
    logPrintf("[SETTINGS] Save failed\n");
    return false;
}


int main(int argc,char** argv) {
    if(argc==4 && std::string(argv[1])=="--apply-update") return linux_update::applyUpdate(argv[2],argv[3]);
    const bool integration=argc==2&&std::string(argv[1])=="--integration-test";
    const bool smoke = integration||(argc==2&&std::string(argv[1])=="--smoke-test");
    if(smoke){
        auto devices=PulseConnection::devices();
        if(devices.defaultSink!="ab_test_output"||devices.defaultSource!="ab_test_mic"||!std::getenv("XDG_DATA_HOME")){
            fprintf(stderr,"Smoke test requires the isolated synthetic audio fixture\n");return 2;
        }
    }
    // Private pairing secrets and settings, independent of the installed bundle.
    umask(0077);
    try { (void)LinuxPlatform::dataDir(); }
    catch (const std::exception& e) { fprintf(stderr, "%s\n",e.what()); return 1; }
    char computerName[256] = "AudioBridge";
    if (gethostname(computerName, sizeof(computerName)-1) != 0) strcpy(computerName,"AudioBridge");
    computerName[sizeof(computerName)-1] = 0;
    for (char* c=computerName;*c;++c) if (*c=='|' || (unsigned char)*c<32) *c='-';

    // Initialize GUI
    ServerGui gui;
    if (!gui.initialize(computerName)) {
        fprintf(stderr, "%s\n", "Failed to create GUI window.\nEnsure GTK 3 and WebKitGTK are installed.");
        return 1;
    }

    gui.addLogMessage("AudioBridge Server v" AUDIOBRIDGE_VERSION " starting (Linux)...");

    // Load saved settings
    AppSettings settings = loadSettings();
    logPrintf("[SETTINGS] Loaded: jitter=%d, frame=%sms (%u samples), codec=%s, mode=%s, input='%s', output='%s'\n",
             settings.jitterBufferMs, labelForFrameSetting(settings.frameSizeMs).c_str(),
             samplesForFrameSetting(settings.frameSizeMs),
             settings.rawPcm ? "pcm" : "opus",
             settings.loopbackMode ? "loopback" : "recording",
             settings.inputDeviceName.c_str(), settings.outputDeviceName.c_str());

    // Initialize components — use saved capture mode from settings
    AudioCapture capture;
    std::wstring initDeviceId;
    {
        // Find saved input device ID if set
        if (!settings.inputDeviceName.empty()) {
            for (const auto& d : AudioCapture::getDevices(settings.loopbackMode)) {
                std::string name=LinuxPlatform::utf8(d.name);
                if (name == settings.inputDeviceName || LinuxPlatform::utf8(d.id)==settings.inputDeviceName) { initDeviceId = d.id; break; }
            }
        }
        if (!capture.initialize(initDeviceId, settings.loopbackMode)) {
            // Fallback to default loopback
            logPrintf("[SETTINGS] Saved device failed, falling back to default loopback\n");
            settings.loopbackMode = true;
            settings.inputDeviceName.clear();
            initDeviceId.clear();
            if (!capture.initialize(L"", true)) {
                gui.addLogMessage("No current audio source. Select a device or wait for the audio service.");
            }
        }
    }
    capture.setFrameSize(samplesForFrameSetting(settings.frameSizeMs));
    gui.addLogMessage(std::string("Audio capture: ") + std::to_string(capture.getSampleRate()) + " Hz, " +
                      std::to_string(capture.getChannels()) + " ch" +
                      " [PulseAudio/PipeWire]");

    OpusEncoderWrapper encoder;
    if (!encoder.initialize()) {
        fprintf(stderr, "%s\n", "Failed to initialize Opus encoder");

        return 1;
    }
    gui.addLogMessage("Opus encoder: 48kHz stereo, 128kbps, low-delay");

    OpusDecoderWrapper decoder;
    if (!decoder.initialize()) {
        fprintf(stderr, "%s\n", "Failed to initialize Opus decoder");

        return 1;
    }

    AudioRender render;
    if (settings.preferNativeMic) {
        gui.addLogMessage("Waiting for the native virtual microphone destination.");
    } else if (!render.initialize()) {
        gui.addLogMessage("Warning: Default receiving device init failed");
    } else {
        render.start();
    }

    // The service lease lasts for the app lifetime, independently of phone pairing.
    VirtualMicrophone virtualMic;
    virtualMic.start();
    std::atomic<bool> useVirtualMic{settings.preferNativeMic};
    const std::wstring nativeMicId = L"audiobridge:microphone";
    std::mutex micRouteMutex;
    const auto voiceModelDir = LinuxPlatform::wide(getExeDir()+"voice-models");
    VoiceEffects voiceEffects(voiceModelDir, settings.voice, [&](const float* data, unsigned frames) {
        std::unique_lock<std::mutex> routeLock(micRouteMutex, std::try_to_lock);
        if (!routeLock.owns_lock()) return;
        if (useVirtualMic.load()) virtualMic.pushAudio(data, frames);
        else render.pushAudio(data, frames);
    });
    gui.setVoiceChangeCallback([&](const std::string& value) {
        settings.voice = VoiceSettings::parse(value);
        voiceEffects.setSettings(settings.voice);
        saveSettings(settings);
    });
    gui.setVoiceRecordCallback([&](bool enabled) { voiceEffects.record(enabled); });
    gui.setVoiceClipCallback([&](bool processed) { return voiceEffects.clipJson(processed); });

    Network network;
    std::atomic<bool> permissionStateDirty{true};
    std::atomic<bool> clientSettingsDirty{false};
    std::atomic<uint64_t> packetsSent{0};
    std::atomic<uint64_t> bytesSent{0};
    std::atomic<float> peakLevel{0.0f};
    std::atomic<float> micPeakLevel{0.0f};
    std::string clientName;

    // Media info refresh signaling
    std::atomic<bool> mediaInfoRequested{false};
    std::mutex mediaWakeMutex;
    std::condition_variable mediaWakeCv;

    std::atomic<bool> useRawPcm{settings.rawPcm};

    // Set up GUI callbacks
    gui.setJitterBufferMs(settings.jitterBufferMs);
    gui.setFrameSizeMs(settings.frameSizeMs);
    gui.setRawPcm(settings.rawPcm);

    auto syncClientSettings = [&]() {
        network.sendSettings(settings.jitterBufferMs, settings.frameSizeMs,
                             (uint16_t)samplesForFrameSetting(settings.frameSizeMs),
                             settings.rawPcm);
    };

    gui.setJitterChangeCallback([&](int bufferMs) {
        gui.addLogMessage("Jitter buffer target: " + std::to_string(bufferMs) + " ms");
        settings.jitterBufferMs = bufferMs;
        saveSettings(settings);
        syncClientSettings();
    });

    gui.setFrameSizeChangeCallback([&](int frameSizeMs) {
        uint32_t samples = samplesForFrameSetting(frameSizeMs);
        gui.addLogMessage("Frame size: " + labelForFrameSetting(frameSizeMs) + " ms (" + std::to_string(samples) + " samples)");
        settings.frameSizeMs = frameSizeMs;
        saveSettings(settings);
        capture.setFrameSize(samples);
        syncClientSettings();
    });

    gui.setCodecChangeCallback([&](bool rawPcm) {
        settings.rawPcm = rawPcm;
        useRawPcm.store(rawPcm, std::memory_order_relaxed);
        saveSettings(settings);
        gui.addLogMessage(rawPcm ? "Streaming codec: Raw 16-bit PCM (0ms lookahead)" : "Streaming codec: Opus Low-Delay");
        syncClientSettings();
    });

    gui.setPairApproveCallback([&](const std::string& clientId) {
        network.approvePeer(clientId);
        gui.addLogMessage("Approved peer: " + clientId);
        gui.updateApprovedPeers(network.getApprovedPeers());
    });

    gui.setPairDenyCallback([&](const std::string& clientId) {
        network.rejectPeer(clientId);
        gui.addLogMessage("Denied peer: " + clientId);
    });

    gui.setRevokeCallback([&](const std::string& clientId) {
        const bool applied = network.revokePeer(clientId);
        gui.addLogMessage((applied ? "Revoked peer: " : "Could not save pairing removal: ") + clientId);
        gui.updateApprovedPeers(network.getApprovedPeers());
        return applied;
    });
    gui.setPeerRoleCallback([&](const std::string& clientId, bool admin) {
        const bool applied = network.setPeerAdmin(clientId, admin);
        gui.updateApprovedPeers(network.getApprovedPeers());
        permissionStateDirty = true;
        return applied;
    });

    // Local microphone passthrough: capture state shared with the network/capture threads.
    std::mutex sourceMutex;
    AudioCapture* activeLocal = nullptr;   // guarded by sourceMutex
    std::atomic<bool> localLost{false};
    network.setCallbacks(
        [&](const std::string& name) {
            packetsSent = 0;
            bytesSent = 0;
            gui.addLogMessage("Client connected: " + name + " (" + network.getClientAddress() + ")" +
                              (network.isVoiceQosActive() ? " [DSCP EF voice priority]" : ""));
            gui.updateApprovedPeers(network.getApprovedPeers());
            // Send current settings to client
            clientSettingsDirty = true;
            mediaInfoRequested = true; mediaWakeCv.notify_one();
        },
        [&]() {
            gui.addLogMessage("Connected phones: " + std::to_string(network.getClientCount()));
        },
        [&](bool paused) {
            gui.addLogMessage(std::string("Stream ") + (paused ? "PAUSED" : "RESUMED"));
        },
        [&](const uint8_t* opusData, int opusLen) {
            std::lock_guard<std::mutex> lock(sourceMutex);
            if (activeLocal) {
                if (!opusData && opusLen == 0) decoder.reset();
                return;
            }
            if (!opusData && opusLen == 0) { decoder.reset(); voiceEffects.reset(); return; }
            float pcmOutput[960];
            int frames = decoder.decode(opusData, opusLen, pcmOutput, 960);
            if (frames > 0) {
                voiceEffects.push(pcmOutput, frames);
                // Track mic peak level for UI meter
                float peak = 0.0f;
                for (int i = 0; i < frames; i++) {
                    float abs = pcmOutput[i] < 0 ? -pcmOutput[i] : pcmOutput[i];
                    if (abs > peak) peak = abs;
                }
                float prev = micPeakLevel.load();
                micPeakLevel.store(peak > prev ? peak : prev * 0.85f + peak * 0.15f);
            }
        },
        [&](const std::string& clientId, const std::string& name, const std::string& code) {
            if (clientId.empty()) { gui.clearPairRequest(); return; }
            gui.addLogMessage("Pair request from: " + name + " (ID: " + clientId + ")");
            gui.showPairRequest(clientId, name, code);
        },
        [&](uint8_t cmd) {
            const auto error=LinuxPlatform::mediaAction(cmd);
            gui.addLogMessage(error.empty()?"Media action applied":error);
        },
        [&]() {
            mediaInfoRequested.store(true);
            mediaWakeCv.notify_one();
        }
    );

    // Declared after network and gui: they stop before either goes away.
    const bool windowVideo = WindowStreamHost::supported();
    WindowStreamHost windowStream(
        [&](uint64_t session, uint8_t type, const uint8_t* data, size_t length) {
            return network.sendVideo(session, type, data, length);
        },
        [&](const std::string& message) { gui.addLogMessage(message); });
    windowStream.allow(windowVideo && settings.videoSharing);
    if (windowVideo)
        network.setVideoCallback([&](uint64_t session, const std::string& name, const VideoProtocol::Request& request) {
            windowStream.request(session, name, request);
        });
    RemoteInput remoteInput(
        [&](uint64_t session, uint32_t stream, WindowStreamHost::Target& target) {
            return windowStream.target(session, stream, target);
        },
        [&](uint64_t session, uint32_t stream, const std::string& message) {
            const auto json = RemoteInput::noticeJson(stream, message);
            network.sendVideo(session, VideoProtocol::controlType,
                              reinterpret_cast<const uint8_t*>(json.data()), json.size());
        },
        [&](const std::string& message) { gui.addLogMessage(message); });
    remoteInput.allow(windowVideo && settings.videoSharing && settings.remoteControl);
    network.setInputCallback([&](uint64_t session, const std::string& name, const InputProtocol::State& state) {
        remoteInput.receive(session, name, state);
    });
    network.setSessionEndCallback([&](uint64_t session) { remoteInput.end(session); });
    gui.setVideoSharingCallback([&](bool allowed) {
        settings.videoSharing = allowed;
        const bool saved = saveSettings(settings);
        // Never leave it on without a record; switching it off always takes effect.
        if (allowed && !saved) settings.videoSharing = false;
        const bool active = windowVideo && settings.videoSharing;
        windowStream.allow(active);
        remoteInput.allow(active && settings.remoteControl);
        permissionStateDirty = true;
        gui.addLogMessage(!saved ? "The video sharing setting could not be saved"
                          : active ? "Video sharing is on for Admin devices" : "Video sharing is off");
        return saved;
    });
    gui.setRemoteControlCallback([&](bool allowed) {
        settings.remoteControl = allowed;
        const bool saved = saveSettings(settings);
        // Never leave it on without a record; switching it off always takes effect.
        if (allowed && !saved) settings.remoteControl = false;
        remoteInput.allow(windowVideo && settings.videoSharing && settings.remoteControl);
        permissionStateDirty = true;
        gui.addLogMessage(!saved ? "The remote control setting could not be saved"
                          : allowed ? "Remote control is allowed for Admin devices" : "Remote control is off");
        return saved;
    });

    if (!network.initialize(computerName,smoke?0:4011,smoke?0:4012)) {
        fprintf(stderr, "%s\n", "Failed to initialize network");

        return 1;
    }
    gui.addLogMessage(smoke?"Network ready: isolated loopback test":"Network ready: discovery :4011, stream :4012");
    if(smoke) LinuxPlatform::atomicWrite(LinuxPlatform::dataDir()+"/smoke-port",std::to_string(network.getStreamPort()));
    gui.addLogMessage("Server MAC: " + network.getServerMac());

    gui.updateApprovedPeers(network.getApprovedPeers());

    // Device management state
    std::wstring currentDeviceId = initDeviceId;
    std::atomic<bool> deviceInvalidated{false};
    std::wstring currentOutDeviceId = settings.preferNativeMic ? nativeMicId : L"";
    std::atomic<bool> outDeviceInvalidated{false};
    bool loopbackMode = settings.loopbackMode;

    // Capture callback
    uint8_t opusBuf[2032];
    int16_t pcmBuf[960 * 2];
    std::atomic<int64_t> lastAudioSent{nowMs()};

    AudioCapture::FrameCallback captureCallback = [&](const float* data, uint32_t frameCount) {
        if (!network.isConnected() || network.isPaused()) return;

        // Track peak level
        for (uint32_t i = 0; i < frameCount * 2; i++) {
            float abs = data[i] < 0 ? -data[i] : data[i];
            float current = peakLevel.load(std::memory_order_relaxed);
            if (abs > current) peakLevel.store(abs, std::memory_order_relaxed);
        }

        if (useRawPcm.load(std::memory_order_relaxed)) {
            // Zero-lookahead Raw 16-bit Stereo PCM mode.
            // Sub-slice into <= 240-frame (960-byte) packets so UDP datagrams never fragment over Wi-Fi MTU.
            const uint32_t totalSamples = frameCount * 2;
            for (uint32_t i = 0; i < totalSamples; ++i) {
                float s = data[i];
                if (s > 1.0f) s = 1.0f;
                else if (s < -1.0f) s = -1.0f;
                int32_t v = static_cast<int32_t>(std::lrintf(s * 32767.0f));
                if (v > 32767) v = 32767;
                else if (v < -32768) v = -32768;
                pcmBuf[i] = static_cast<int16_t>(v);
            }

            uint32_t offsetFrames = 0;
            while (offsetFrames < frameCount) {
                uint32_t subFrames = frameCount - offsetFrames;
                if (subFrames > 240) subFrames = 240;
                network.sendAudioPcm(pcmBuf + offsetFrames * 2, (int)subFrames);
                offsetFrames += subFrames;
                packetsSent++;
                bytesSent += subFrames * 4 + 16;
            }
            lastAudioSent = nowMs();
        } else {
            int encoded = encoder.encode(data, frameCount, opusBuf, sizeof(opusBuf));
            if (encoded > 0) {
                network.sendAudio(opusBuf, encoded);
                lastAudioSent = nowMs();
                packetsSent++;
                bytesSent += encoded + 16;
            }
        }
    };

    // PC microphone passthrough (UI thread only below; audio callbacks use sourceMutex).
    std::unique_ptr<AudioCapture> localMic;
    std::wstring localMicId;                 // endpoint actually opened
    std::vector<std::pair<std::wstring, std::wstring>> localInputs;
    std::vector<std::wstring> hiddenLocalInputs;   // present, but would record our own output
    std::string localMicError, loggedLocalMicError;
    int localRetrySeconds = 5;
    auto nextLocalRetry = std::chrono::steady_clock::now();
    auto localOpenedAt = nextLocalRetry;
    auto lowerText = [](std::wstring text) {
        for (auto& c : text) c = static_cast<wchar_t>(towlower(c));
        return text;
    };
    auto adapterOf = [&](const std::wstring& name) {
        const auto open = name.rfind(L'(');
        return open == std::wstring::npos ? std::wstring() : lowerText(name.substr(open));
    };
    // Lists recording endpoints, hiding ones that would record AudioBridge's own output and
    // feed it back in: AudioBridge endpoints, and the recording side of the virtual cable
    // the microphone destination plays into.
    auto refreshLocalInputs = [&] {
        std::wstring outAdapter;
        if (currentOutDeviceId != nativeMicId) {
            std::wstring outName = currentOutDeviceId.empty() ? AudioCapture::getDefaultDeviceName(true) : L"";
            if (!currentOutDeviceId.empty())
                for (const auto& [id, name] : AudioRender::getDevices()) if (id == currentOutDeviceId) outName = name;
            const auto adapter = adapterOf(outName);
            for (const wchar_t* marker : {L"virtual", L"vb-audio", L"voicemeeter", L"cable"})
                if (adapter.find(marker) != std::wstring::npos) { outAdapter = adapter; break; }
        }
        localInputs.clear();
        hiddenLocalInputs.clear();
        for (const auto& device : AudioCapture::getDevices(false)) {
            const auto lowered = lowerText(device.name);
            // Stereo Mix-style endpoints record the PC's playback, which can include the destination.
            const bool feedback = lowered.find(L"audiobridge") != std::wstring::npos ||
                lowered.find(L"stereo mix") != std::wstring::npos || lowered.find(L"what u hear") != std::wstring::npos ||
                (!outAdapter.empty() && adapterOf(device.name) == outAdapter);
            if (feedback) hiddenLocalInputs.push_back(device.id);
            else localInputs.emplace_back(device.id, device.name);
        }
    };
    auto utf8ToWide = [](const std::string& text) { return LinuxPlatform::wide(text); };
    // Resolves a saved endpoint ID to an allowed, present endpoint; empty if unavailable.
    auto resolveLocalSource = [&](const std::string& source) {
        const auto wanted = utf8ToWide(source);
        for (const auto& [id, name] : localInputs) if (id == wanted) return id;
        return std::wstring();
    };
    auto unavailableReason = [&](const std::string& source) {
        const auto wanted = utf8ToWide(source);
        for (const auto& id : hiddenLocalInputs)
            if (id == wanted) return std::string("This microphone records AudioBridge's own output, so it is not used (it would cause feedback).");
        return std::string("The selected microphone is not connected.");
    };
    auto openErrorText = [](long error) {
        return std::string("Could not open this microphone: ") + pa_strerror(static_cast<int>(error));
    };
    auto closeLocalMic = [&] {
        {
            std::lock_guard<std::mutex> lock(sourceMutex);
            activeLocal = nullptr;
            localLost = false;
            decoder.reset();       // phone audio restarts from a clean decoder state
            voiceEffects.reset();
            micPeakLevel = 0;
        }
        localMic.reset();          // joins the capture thread outside sourceMutex
        localMicId.clear();
    };
    auto openLocalMic = [&](const std::wstring& id) {
        auto next = std::make_unique<AudioCapture>();
        bool ok = next->initialize(id, false);
        if (ok) {
            next->setFrameSize(480);
            next->setOnDeviceInvalidated([&, device = next.get()] {
                std::lock_guard<std::mutex> lock(sourceMutex);
                if (activeLocal == device) localLost = true;
            });
            ok = next->start([&, device = next.get(), energyL = 0.0, energyR = 0.0, mode = 0, weight = .5f]
                             (const float* stereo, uint32_t frames) mutable {
            std::lock_guard<std::mutex> lock(sourceMutex);
            if (activeLocal != device) return;
            float mono[960];
            float peak = 0;
            while (frames) {
                const uint32_t count = std::min<uint32_t>(frames, 960);
                // A mic on one input of a 2-channel interface leaves the other side (nearly)
                // silent; use the live side alone instead of averaging it down by 6 dB. The
                // choice follows slow energy averages with hysteresis and crossfades, so it
                // does not flip at speech onsets.
                double left = 0, right = 0;
                for (uint32_t i = 0; i < count; ++i) {
                    left += stereo[2*i] * stereo[2*i];
                    right += stereo[2*i+1] * stereo[2*i+1];
                }
                energyL += (left / count - energyL) * 0.02;
                energyR += (right / count - energyR) * 0.02;
                if (std::max(energyL, energyR) > 1e-6) {   // ignore near-silence (below ~-60 dBFS)
                    if (mode == 0 && energyR < energyL / 16) mode = 1;
                    else if (mode == 0 && energyL < energyR / 16) mode = 2;
                    else if ((mode == 1 && energyR > energyL / 4) || (mode == 2 && energyL > energyR / 4)) mode = 0;
                }
                const float target = mode == 1 ? 1.f : mode == 2 ? 0.f : .5f;
                for (uint32_t i = 0; i < count; ++i) {
                    const float w = weight + (target - weight) * (i + 1) / count;
                    mono[i] = stereo[2*i] * w + stereo[2*i+1] * (1.f - w);
                    peak = std::max(peak, std::abs(mono[i]));
                }
                weight = target;
                voiceEffects.push(mono, count);
                stereo += 2 * count;
                frames -= count;
            }
            micPeakLevel.store(std::max(peak, micPeakLevel.load() * 0.85f));
            });
        }
        if (!ok) {
            localMicError = openErrorText(next->lastError() ? next->lastError() : PA_ERR_INTERNAL);
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(sourceMutex);
            activeLocal = next.get();
            localLost = false;
            voiceEffects.reset();
            micPeakLevel = 0;
        }
        localMic = std::move(next);   // the previous capture (if any) stops here, outside the lock
        localMicId = id;
        localMicError.clear();
        localOpenedAt = std::chrono::steady_clock::now();
        return true;
    };
    // Returns an empty string on success, otherwise the reason shown to the user.
    auto setLocalMic = [&](const std::string& source, bool selectOnly) -> std::string {
        if (selectOnly && settings.localMicSource != "off") return "The PC microphone changed. Select it again.";
        if (source == "off") {
            if (settings.localMicSource != "off") settings.preferredLocalMic = settings.localMicSource;
            closeLocalMic();
        } else {
            refreshLocalInputs();
            const auto id = resolveLocalSource(source);
            if (id.empty()) return unavailableReason(source);
            if (!selectOnly && id != localMicId && !openLocalMic(id)) return localMicError;
            settings.preferredLocalMic = source;
            for (const auto& [inputId, name] : localInputs) if (inputId == id) settings.localMicName = ServerGui::wideToUtf8(name);
        }
        localMicError.clear();
        loggedLocalMicError.clear();
        localRetrySeconds = 5;
        if (!selectOnly) settings.localMicSource = source;
        saveSettings(settings);
        return std::string();
    };
    gui.setLocalMicCallback(setLocalMic);
    refreshLocalInputs();
    auto nextInputRefresh = std::chrono::steady_clock::now() + std::chrono::seconds(5);

    // Helper: refresh device lists in GUI
    auto refreshDeviceList = [&]() {
        auto devs = AudioCapture::getDevices(loopbackMode);
        std::vector<std::pair<std::wstring, std::wstring>> devList;
        for (const auto& d : devs) {
            devList.push_back({d.id, d.name});
        }
        gui.updateDevices(devList, currentDeviceId, AudioCapture::getDefaultDeviceName(loopbackMode));
    };

    auto refreshOutDeviceList = [&]() {
        auto devs = AudioRender::getDevices();
        std::vector<std::pair<std::wstring, std::wstring>> devList;
        devList.push_back({nativeMicId, virtualMic.status() == VirtualMicrophone::State::Ready
            ? L"AudioBridge Microphone" : L"AudioBridge Microphone (unavailable)"});
        for (const auto& d : devs) {
            devList.push_back({d.first, d.second});
        }
        gui.updateOutDevices(devList, currentOutDeviceId, AudioCapture::getDefaultDeviceName(true));
        nextInputRefresh = std::chrono::steady_clock::now();   // destination changed: re-check feedback sources
    };

    // Helper: reinitialize audio capture with error recovery
    auto reinitAudio = [&](const std::wstring& deviceId) -> bool {
        logPrintf("[REINIT] stop+cleanup\n");
        capture.stop();
        capture.cleanup();

        logPrintf("[REINIT] initialize(loopback=%d)\n", loopbackMode);
        if (!capture.initialize(deviceId, loopbackMode)) {
            gui.addLogMessage("ERROR: Failed to init device, trying default...");
            if (!deviceId.empty() && capture.initialize(L"", loopbackMode)) {
                currentDeviceId = L"";
                gui.addLogMessage("Fell back to default audio device");
            } else {
                gui.addLogMessage("ERROR: No audio device available");
                refreshDeviceList();
                return false;
            }
        }

        logPrintf("[REINIT] initialized OK: %u Hz, %u ch (kernelTap=%d)\n",
                  capture.getSampleRate(), capture.getChannels(), capture.isUsingKernelTap() ? 1 : 0);
        gui.addLogMessage(std::string("Audio device: ") + std::to_string(capture.getSampleRate()) + " Hz, " +
                          std::to_string(capture.getChannels()) + " ch" +
                          " [PulseAudio/PipeWire]");

        capture.setFrameSize(samplesForFrameSetting(settings.frameSizeMs));
        logPrintf("[REINIT] starting capture...\n");
        if (!capture.start(captureCallback)) {
            logPrintf("[REINIT] start FAILED\n");
            gui.addLogMessage("ERROR: Failed to start audio capture");
            refreshDeviceList();
            return false;
        }

        logPrintf("[REINIT] capture started OK\n");
        refreshDeviceList();
        return true;
    };

    // Helper: reinitialize audio render with error recovery
    auto reinitOutAudio = [&](const std::wstring& deviceId) -> bool {
        std::lock_guard<std::mutex> routeLock(micRouteMutex);
        useVirtualMic = deviceId == nativeMicId;
        render.stop();
        render.cleanup();

        if (useVirtualMic.load()) {
            gui.addLogMessage(virtualMic.status() == VirtualMicrophone::State::Ready
                ? "Phone mic routes directly to AudioBridge Microphone. Select it as the input in your other apps."
                : "AudioBridge Microphone unavailable. Check your PulseAudio/PipeWire service or select a receiving device.");
            refreshOutDeviceList();
            return virtualMic.status() == VirtualMicrophone::State::Ready;
        }

        if (!render.initialize(deviceId)) {
            gui.addLogMessage("ERROR: Failed to init receiving device, trying default...");
            if (!deviceId.empty() && render.initialize(L"")) {
                currentOutDeviceId = L"";
                gui.addLogMessage("Fell back to default receiving device");
            } else {
                gui.addLogMessage("ERROR: No receiving device available");
                refreshOutDeviceList();
                return false;
            }
        }

        gui.addLogMessage("Receiving device switched");

        if (!render.start()) {
            gui.addLogMessage("ERROR: Failed to start receiving device");
            refreshOutDeviceList();
            return false;
        }

        refreshOutDeviceList();
        return true;
    };

    // Set device invalidation callbacks
    capture.setOnDeviceInvalidated([&]() {
        deviceInvalidated.store(true);
    });

    render.setOnDeviceInvalidated([&]() {
        outDeviceInvalidated.store(true);
    });

    // Wire GUI device change callbacks
    gui.setDeviceChangeCallback([&](const std::wstring& deviceId) {
        const auto previous = currentDeviceId;
        currentDeviceId = deviceId;
        gui.addLogMessage("Switching sending device...");
        if (!reinitAudio(deviceId) || currentDeviceId != deviceId) {
            currentDeviceId = previous;
            reinitAudio(previous);
            return false;
        }
        settings.inputDeviceName.clear();
        for (const auto& d : AudioCapture::getDevices(loopbackMode)) {
            if (d.id == deviceId) {
                settings.inputDeviceName=LinuxPlatform::utf8(d.id);
                break;
            }
        }
        saveSettings(settings);
        return true;
    });

    gui.setOutDeviceChangeCallback([&](const std::wstring& deviceId) {
        const auto previous = currentOutDeviceId;
        currentOutDeviceId = deviceId;
        gui.addLogMessage("Switching receiving device...");
        if (!reinitOutAudio(deviceId) || currentOutDeviceId != deviceId) {
            currentOutDeviceId = previous;
            reinitOutAudio(previous);
            return false;
        }
        settings.preferNativeMic = deviceId == nativeMicId;
        if (deviceId != nativeMicId) settings.outputDeviceName.clear();
        for (const auto& [devId, devName] : AudioRender::getDevices()) {
            if (devId == deviceId) {
                settings.outputDeviceName=LinuxPlatform::utf8(devId);
                break;
            }
        }
        saveSettings(settings);
        return true;
    });

    gui.setCaptureModeCallback([&](bool loopback) {
        logPrintf("[MODE] Switching capture mode to %s\n", loopback ? "loopback" : "recording");
        const bool previousMode = loopbackMode;
        const std::wstring previousDeviceId = currentDeviceId;
        loopbackMode = loopback;
        currentDeviceId = L"";
        logPrintf("[MODE] Calling reinitAudio...\n");
        bool ok = reinitAudio(L"");
        logPrintf("[MODE] reinitAudio returned %s\n", ok ? "true" : "false");
        if (!ok) {
            loopbackMode = previousMode;
            currentDeviceId = previousDeviceId;
            gui.addLogMessage("Capture mode change failed. Restoring the previous source...");
            reinitAudio(previousDeviceId);
            return false;
        }
        settings.loopbackMode = loopback;
        settings.inputDeviceName.clear();
        saveSettings(settings);
        gui.addLogMessage(loopback ? "Switched to loopback mode" : "Switched to recording device mode");
        return true;
    });

    // Apply saved jitter buffer
    gui.setJitterBufferMs(settings.jitterBufferMs);

    // Populate device lists
    refreshDeviceList();
    refreshOutDeviceList();

    // Restore saved output device
    if (!settings.preferNativeMic && !settings.outputDeviceName.empty()) {
        for (const auto& [devId, devName] : AudioRender::getDevices()) {
            std::string name=LinuxPlatform::utf8(devName);
            if (name == settings.outputDeviceName || LinuxPlatform::utf8(devId)==settings.outputDeviceName) {
                currentOutDeviceId = devId;
                reinitOutAudio(devId);
                logPrintf("[SETTINGS] Restored output device: %s\n", settings.outputDeviceName.c_str());
                break;
            }
        }
    }

    bool captureStarted = capture.start(captureCallback);

    if (!captureStarted) {
        gui.addLogMessage("Capture unavailable; will retry when audio returns.");
    }

    if (captureStarted) gui.addLogMessage("Audio capture started. Waiting for clients...");

    if (settings.localMicSource == "default") {
        // Pre-release builds saved "default"; pin it to the current default recording endpoint.
        refreshLocalInputs();
        const auto defaultName = AudioCapture::getDefaultDeviceName(false);
        settings.localMicSource = "off";
        for (const auto& [id, name] : localInputs)
            if (name == defaultName) { settings.localMicSource = ServerGui::wideToUtf8(id); settings.localMicName = ServerGui::wideToUtf8(name); }
        saveSettings(settings);
    }

    // Timing state for tick callback
    auto startTime = std::chrono::steady_clock::now();
    auto lastKeepalive = startTime;
    auto lastPeakReset = startTime;
    auto lastPing = startTime;
    auto lastRateTime = startTime;
    uint64_t lastRateBytes = 0;
    double rollingKbps = 0.0;
    auto lastMicStatus = VirtualMicrophone::State::Starting;
    auto nextAudioRefresh = startTime + std::chrono::seconds(5);
    uint32_t controlRevision = 0;
    std::string previousControlState;
    std::string previousSelectedMic;
    auto selectedLocalMic = [&]() -> std::string {
        if (settings.localMicSource != "off") return settings.localMicSource;
        if (!settings.preferredLocalMic.empty()) return settings.preferredLocalMic;
        // Older settings kept just the display name when switching off.
        for (const auto& [id, name] : localInputs)
            if (ServerGui::wideToUtf8(name) == settings.localMicName) return ServerGui::wideToUtf8(id);
        return localInputs.empty() ? std::string() : ServerGui::wideToUtf8(localInputs.front().first);
    };
    auto lastControlState = startTime - std::chrono::seconds(1);
    auto controlSnapshot = [&]() {
        const auto selected = selectedLocalMic();
        const auto endpointId = utf8ToWide(selected);
        const auto input = std::find_if(localInputs.begin(), localInputs.end(), [&](const auto& item) {
            return item.first == endpointId;
        });
        const auto micName = input == localInputs.end() ? settings.localMicName : ServerGui::wideToUtf8(input->second);
        const auto& voice = settings.voice;
        const bool voiceReady = voiceEffects.stateJson().find("\"ready\":true") != std::string::npos;
        const std::string state = "{\"jitter\":" + std::to_string(settings.jitterBufferMs) +
            ",\"frame\":" + std::to_string(settings.frameSizeMs) + ",\"pcm\":" + (settings.rawPcm ? "true" : "false") +
            ",\"loopback\":" + (loopbackMode ? "true" : "false") + ",\"captureReady\":" + (capture.isRunning() ? "true" : "false") +
            ",\"outputReady\":" + ((useVirtualMic.load() ? virtualMic.status() == VirtualMicrophone::State::Ready : render.isRunning()) ? "true" : "false") +
            ",\"voiceReady\":" + (voiceReady ? "true" : "false") +
            ",\"windowVideo\":" + (windowVideo && settings.videoSharing ? "true" : "false") +
            ",\"windowInput\":" + (windowVideo && settings.videoSharing && settings.remoteControl ? "true" : "false") +
            ",\"localMicEnabled\":" + (settings.localMicSource != "off" ? "true" : "false") +
            ",\"localMicRunning\":" + (localMic && localMic->isRunning() && !localMic->hasFailed() ? "true" : "false") +
            ",\"localMicAvailable\":" + (input != localInputs.end() ? "true" : "false") +
            ",\"localMicName\":\"" + ServerGui::remoteLabel(micName, 80) + "\"" +
            ",\"localMicError\":\"" + ServerGui::remoteLabel(settings.localMicSource == "off" ? "" : localMicError, 160) + "\"" +
            ",\"noise\":" + std::to_string(voice.noise) + ",\"strength\":" + std::to_string(voice.strength) +
            ",\"gate\":" + std::to_string(voice.gate) + ",\"threshold\":" + std::to_string(voice.threshold) +
            ",\"hold\":" + std::to_string(voice.holdMs) + ",\"lowCut\":" + std::to_string(voice.lowCut) +
            ",\"makeup\":" + std::to_string(voice.makeupDb) + "," +
            gui.remoteDevicesJson();
        if (state != previousControlState || selected != previousSelectedMic) {
            previousControlState = state;
            previousSelectedMic = selected;
            ++controlRevision;
        }
        return state + ",\"revision\":" + std::to_string(controlRevision) + "}";
    };

    // Tick callback: performs all periodic work previously in the main loop
    unsigned ticks=0;
    gui.setTickCallback([&]() {
        ++ticks;
        auto now = std::chrono::steady_clock::now();
        if (clientSettingsDirty.exchange(false)) syncClientSettings();
        controlSnapshot();
        network.processControls([&](const RemoteControl::Request& request) -> std::string {
            if (!request.command) { permissionStateDirty = true; return ""; }
            if (request.revision && request.revision != controlRevision) return "Settings changed; refresh and retry";
            if (request.command != 16 && !request.revision) return "A current settings revision is required";
            std::string error;
            if (request.command <= 6) error = gui.applyRemoteAudio(request.command, request.value);
            else if (request.command == RemoteControl::setLocalMicEnabled) {
                const auto source = selectedLocalMic();
                if (request.value && source.empty()) return "No usable PC microphone is connected.";
                if ((settings.localMicSource != "off") != (request.value != 0))
                    error = setLocalMic(request.value ? source : "off", false);
            }
            else if (request.command == 16) error = applyRemoteMedia(request.value);
            else {
                if (voiceEffects.stateJson().find("\"ready\":true") == std::string::npos)
                    return "Voice cleanup unavailable; check the desktop model status";
                auto voice = settings.voice;
                switch (request.command) {
                case 7: voice.noise = request.value != 0; break;
                case 8: voice.strength = request.value; break;
                case 9: voice.gate = request.value != 0; break;
                case 10: voice.threshold = request.value; break;
                case 11: voice.holdMs = request.value; break;
                case 12: voice.lowCut = request.value != 0; break;
                default: return "Unsupported setting";
                }
                settings.voice = voice;
                voiceEffects.setSettings(voice);
                saveSettings(settings);
            }
            controlSnapshot();
            permissionStateDirty = true;
            return error;
        });

        const auto micStatus = virtualMic.status();
        if (micStatus != lastMicStatus) {
            lastMicStatus = micStatus;
            if (micStatus == VirtualMicrophone::State::Ready && settings.preferNativeMic) {
                currentOutDeviceId = nativeMicId;
                reinitOutAudio(nativeMicId);
            } else if (micStatus == VirtualMicrophone::State::Unavailable) {
                gui.addLogMessage("AudioBridge Microphone unavailable (audio service error " +
                    std::to_string(virtualMic.error()) + "). " +
                    (useVirtualMic.load() ? "Mic output is silent until it reconnects." :
                     "Current receiving device remains active; the native microphone needs a sound server with virtual-source support."));
            }
            refreshOutDeviceList();
        }

        // Handle sending device invalidation
        if (deviceInvalidated.exchange(false)) {
            if (currentDeviceId.empty()) {
                gui.addLogMessage("Default sending device changed, reinitializing...");
                reinitAudio(L"");
            } else {
                gui.addLogMessage("Sending device disconnected. Select a new device.");
                capture.stop();
                capture.cleanup();
                refreshDeviceList();
            }
        }

        // Handle receiving device invalidation
        if (outDeviceInvalidated.exchange(false) && !useVirtualMic.load()) {
            if (currentOutDeviceId.empty()) {
                gui.addLogMessage("Default receiving device changed, reinitializing...");
                reinitOutAudio(L"");
            } else {
                gui.addLogMessage("Receiving device disconnected. Select a new device.");
                std::lock_guard<std::mutex> routeLock(micRouteMutex);
                render.stop();
                render.cleanup();
                refreshOutDeviceList();
            }
        }

        if (now >= nextAudioRefresh) {
            nextAudioRefresh = now + std::chrono::seconds(5);
            if (!capture.isRunning()) {
                if (currentDeviceId.empty()) reinitAudio(currentDeviceId);
                else {
                    auto ds=AudioCapture::getDevices(loopbackMode);
                    if(std::any_of(ds.begin(),ds.end(),[&](const auto& d){return d.id==currentDeviceId;}))reinitAudio(currentDeviceId);
                    else refreshDeviceList();
                }
            }
            else refreshDeviceList();
            if (!useVirtualMic.load() && !render.isRunning()) {
                if(currentOutDeviceId.empty())reinitOutAudio(currentOutDeviceId);
                else {
                    auto ds=AudioRender::getDevices();
                    if(std::any_of(ds.begin(),ds.end(),[&](const auto& d){return d.first==currentOutDeviceId;}))reinitOutAudio(currentOutDeviceId);
                    else refreshOutDeviceList();
                }
            }
            else refreshOutDeviceList();
        }

        // Send keepalive every 500ms
        auto keepaliveElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - lastKeepalive).count();
        auto sinceAudio = nowMs() - lastAudioSent.load();
        if (keepaliveElapsed >= 500 && network.isConnected() && sinceAudio >= 100) {
            network.sendKeepalive();
            lastKeepalive = now;
        }

        // Send ping every 2 seconds for RTT measurement
        auto pingElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - lastPing).count();
        if (pingElapsed >= 2000 && network.isConnected()) {
            network.sendPing();
            lastPing = now;
        }

        // Reset peak level every 2 seconds
        auto peakElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - lastPeakReset).count();
        if (peakElapsed >= 2000) {
            peakLevel.store(0.0f);
            micPeakLevel.store(0.0f);
            lastPeakReset = now;
        }

        // Compute real-time rolling bitrate every 500ms
        double rateElapsedSec = std::chrono::duration<double>(now - lastRateTime).count();
        if (rateElapsedSec >= 0.5) {
            uint64_t curBytes = bytesSent.load(std::memory_order_relaxed);
            if (curBytes >= lastRateBytes) {
                rollingKbps = ((double)(curBytes - lastRateBytes) * 8.0) / (rateElapsedSec * 1000.0);
            } else {
                rollingKbps = 0.0;
            }
            lastRateBytes = curBytes;
            lastRateTime = now;
        }

        // Update GUI stats
        ServerStats stats;
        if (localMic && localMic->hasFailed()) localLost = true;   // stream ended without an unplug event
        if (localLost.exchange(false)) {
            // A stream that dies right after opening is treated like a failed open (backoff,
            // logged once) so a misbehaving device cannot cause a reopen loop.
            const bool shortLived = now - localOpenedAt < std::chrono::seconds(5);
            closeLocalMic();
            nextInputRefresh = now;
            if (shortLived) {
                localMicError = "The microphone stopped right after opening.";
                if (localMicError != loggedLocalMicError) {
                    gui.addLogMessage("PC microphone unavailable: " + localMicError);
                    loggedLocalMicError = localMicError;
                }
                nextLocalRetry = now + std::chrono::seconds(localRetrySeconds);
                localRetrySeconds = std::min(localRetrySeconds * 2, 30);
            } else {
                gui.addLogMessage("PC microphone stopped. Phone microphone audio is used until it reconnects.");
                loggedLocalMicError.clear();
                localRetrySeconds = 5;
                nextLocalRetry = now;
            }
        }
        if (now >= nextInputRefresh) {
            const auto previousInputs = localInputs;
            refreshLocalInputs();
            if (localInputs != previousInputs) { localRetrySeconds = 5; nextLocalRetry = std::min(nextLocalRetry, now); }
            nextInputRefresh = now + std::chrono::seconds(5);
            if (localMic && resolveLocalSource(settings.localMicSource) != localMicId) {
                // Removed, or now records the microphone destination (feedback risk).
                closeLocalMic();
                gui.addLogMessage("PC microphone paused. Phone microphone audio is used until it is available.");
                nextLocalRetry = now;
            }
        }
        if (settings.localMicSource != "off" && !localMic && now >= nextLocalRetry) {
            const auto id = resolveLocalSource(settings.localMicSource);
            if (id.empty()) {
                localMicError = unavailableReason(settings.localMicSource);
                nextLocalRetry = now + std::chrono::seconds(5);
            } else if (openLocalMic(id)) {
                gui.addLogMessage("PC microphone connected.");
            } else {
                // Connected but cannot be opened (privacy, exclusive use): back off and log once.
                if (localMicError != loggedLocalMicError) {
                    gui.addLogMessage("PC microphone unavailable: " + localMicError);
                    loggedLocalMicError = localMicError;
                }
                nextLocalRetry = now + std::chrono::seconds(localRetrySeconds);
                localRetrySeconds = std::min(localRetrySeconds * 2, 30);
            }
        }
        stats.localMicEnabled = settings.localMicSource != "off";
        stats.localMic = localMic != nullptr;
        stats.videoSharingSupported = windowVideo;
        stats.videoSharing = settings.videoSharing;
        stats.remoteControl = settings.remoteControl;
        stats.localMicId = utf8ToWide(selectedLocalMic());
        stats.localMicName = settings.localMicName;
        stats.localMicError = localMic ? std::string() : localMicError;
        stats.localInputs = localInputs;
        stats.voiceJson = voiceEffects.stateJson();
        stats.connected = network.isConnected();
        stats.clientCount = static_cast<int>(network.getClientCount());
        stats.micOwner = network.getMicOwnerName();
        stats.paused = network.isPaused();
        stats.clientName = network.getClientNames();
        stats.clientAddress = network.getClientAddress();
        stats.packetsSent = packetsSent;
        stats.bytesSent = bytesSent;
        stats.kbps = network.isConnected() ? rollingKbps : 0.0;
        stats.peakLevel = peakLevel.load();
        stats.micPeakLevel = micPeakLevel.load();
        stats.encrypted = network.isDtlsActive();
        stats.rawPcm = gui.getRawPcm();
        stats.voiceQos = network.isVoiceQosActive();
        stats.kernelTap = capture.isUsingKernelTap();
        stats.captureReady = capture.isRunning();
        stats.outputReady = useVirtualMic.load() ? virtualMic.status() == VirtualMicrophone::State::Ready : render.isRunning();
        stats.captureLoopback = capture.isLoopback();
        stats.jitterBufferMs = gui.getJitterBufferMs();
        stats.frameSizeMs = gui.getFrameSizeMs();
        stats.sequenceNum = (uint32_t)packetsSent.load();
        stats.uptimeSeconds = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - startTime).count() / 1000.0;
        stats.serverName = computerName;
        stats.serverMac = network.getServerMac();
        stats.clientRttMs = network.getClientRtt();

        gui.updateStats(stats);
        const auto snapshot = controlSnapshot();
        if (permissionStateDirty.exchange(false) || now - lastControlState >= std::chrono::milliseconds(500)) {
            network.sendControlState(snapshot);
            lastControlState = now;
        }
    });

    // MPRIS media polling stays off GTK and the audio/network callbacks.
    std::atomic<bool> mediaThreadRunning{true};
    std::thread mediaInfoThread([&]() {
        std::string lastJson;
        while (mediaThreadRunning) {
            const bool forced=mediaInfoRequested.exchange(false);
            if(network.isConnected()){
                auto json=LinuxPlatform::mediaInfo();
                if(forced||json!=lastJson){lastJson=json;network.sendMediaInfo(json);}
            }
            std::unique_lock<std::mutex> lock(mediaWakeMutex);
            mediaWakeCv.wait_for(lock,std::chrono::seconds(2),[&]{return mediaInfoRequested.load()||!mediaThreadRunning.load();});
        }
    });

    // Run webview event loop (blocks until window closed)
    if(smoke)gui.runForTest(integration?18000:6500);else gui.run();
    const bool smokePassed = !smoke || (ticks>5 && capture.isRunning() &&
        virtualMic.status()==VirtualMicrophone::State::Ready &&
        voiceEffects.stateJson().find("\"ready\":true")!=std::string::npos);
    if(smoke)fprintf(stderr,"WebKit smoke: %u ticks, %s\n",ticks,smokePassed?"PASS":"FAIL");

    // Cleanup
    mediaThreadRunning = false;
    mediaWakeCv.notify_one();
    mediaInfoThread.join();
    capture.stop();
    remoteInput.stop();
    windowStream.stop();
    network.shutdown();
    closeLocalMic();
    voiceEffects.stop();
    render.stop();
    virtualMic.stop();


    return smokePassed?0:1;
}
