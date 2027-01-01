#include <cstdio>
#include <cstring>
#include <ctime>
#include <atomic>
#include <chrono>
#include <fstream>
#include <string>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>
#include <mach-o/dyld.h>

#include "audio_capture.h"
#include "audio_render.h"
#include "opus_encoder.h"
#include "opus_decoder.h"
#include "network.h"
#include "window_stream.h"
#include "remote_input.h"
#include "gui.h"

// --- Settings persistence (audiobridge_settings.ini beside the executable) ---

static std::string getExeDir() {
    char exePath[4096];
    uint32_t size = sizeof(exePath);
    if (_NSGetExecutablePath(exePath, &size) != 0) return "";
    std::string path(exePath);
    size_t lastSlash = path.find_last_of('/');
    if (lastSlash != std::string::npos) path = path.substr(0, lastSlash + 1);
    return path;
}

static std::string getSettingsPath() {
    return getExeDir() + "audiobridge_settings.ini";
}

struct AppSettings {
    int jitterBufferMs = 10;
    bool videoSharing = true;
    bool remoteControl = false; // off by default
};

static AppSettings loadSettings() {
    AppSettings s;
    std::ifstream file(getSettingsPath());
    if (!file.is_open()) return s;
    std::string line;
    while (std::getline(file, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        if (key == "jitter") {
            try {
                int v = std::stoi(val);
                if (v >= 0 && v <= 50) s.jitterBufferMs = v;
            } catch (...) {}
        } else if (key == "video_sharing") {
            s.videoSharing = (val != "0" && val != "false");
        } else if (key == "remote_control") {
            s.remoteControl = (val == "1" || val == "true");
        }
    }
    return s;
}

static bool saveSettings(const AppSettings& s) {
    const std::string path = getSettingsPath();
    const std::string tmp = path + ".tmp";
    std::ofstream file(tmp, std::ios::trunc);
    if (!file.is_open()) return false;
    file << "# AudioBridge macOS server settings\n";
    file << "jitter=" << s.jitterBufferMs << "\n";
    file << "video_sharing=" << (s.videoSharing ? "1" : "0") << "\n";
    file << "remote_control=" << (s.remoteControl ? "1" : "0") << "\n";
    file.flush();
    bool ok = file.good();
    file.close();
    return ok && std::rename(tmp.c_str(), path.c_str()) == 0;
}

// --- macOS media control via osascript ---

static bool osascriptRun(const std::string& script) {
    std::string cmd = "osascript -e '" + script + "' 2>/dev/null";
    return system(cmd.c_str()) == 0;
}

static std::string osascriptGet(const std::string& script) {
    std::string cmd = "osascript -e '" + script + "' 2>/dev/null";
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) return "";
    char buf[1024];
    std::string result;
    while (fgets(buf, sizeof(buf), pipe)) result += buf;
    pclose(pipe);
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r'))
        result.pop_back();
    return result;
}

static bool mediaPlayPause() {
    if (system("pgrep -x Spotify >/dev/null 2>&1") == 0) {
        return osascriptRun("tell application \"Spotify\" to playpause");
    } else if (system("pgrep -x Music >/dev/null 2>&1") == 0) {
        return osascriptRun("tell application \"Music\" to playpause");
    }
    return false;
}

static bool mediaNext() {
    if (system("pgrep -x Spotify >/dev/null 2>&1") == 0) {
        return osascriptRun("tell application \"Spotify\" to next track");
    } else if (system("pgrep -x Music >/dev/null 2>&1") == 0) {
        return osascriptRun("tell application \"Music\" to next track");
    }
    return false;
}

static bool mediaPrev() {
    if (system("pgrep -x Spotify >/dev/null 2>&1") == 0) {
        return osascriptRun("tell application \"Spotify\" to previous track");
    } else if (system("pgrep -x Music >/dev/null 2>&1") == 0) {
        return osascriptRun("tell application \"Music\" to previous track");
    }
    return false;
}

static std::string getMediaInfo() {
    auto escJson = [](const std::string& s) -> std::string {
        std::string out;
        for (char c : s) {
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else if (c == '\n') out += "\\n";
            else out += c;
        }
        return out;
    };

    std::string title, artist, album;
    int status = 0; // 0=stopped, 1=playing, 2=paused
    long long posMs = 0, durMs = 0;

    if (system("pgrep -x Spotify >/dev/null 2>&1") == 0) {
        std::string state = osascriptGet("tell application \"Spotify\" to player state as string");
        if (state == "playing") status = 1;
        else if (state == "paused") status = 2;

        if (status > 0) {
            title = osascriptGet("tell application \"Spotify\" to name of current track");
            artist = osascriptGet("tell application \"Spotify\" to artist of current track");
            album = osascriptGet("tell application \"Spotify\" to album of current track");
            std::string pos = osascriptGet("tell application \"Spotify\" to player position");
            std::string dur = osascriptGet("tell application \"Spotify\" to duration of current track");
            try { posMs = (long long)(std::stod(pos) * 1000); } catch (...) {}
            try { durMs = std::stoll(dur); } catch (...) {}
        }
    } else if (system("pgrep -x Music >/dev/null 2>&1") == 0) {
        std::string state = osascriptGet("tell application \"Music\" to player state as string");
        if (state == "playing") status = 1;
        else if (state == "paused") status = 2;

        if (status > 0) {
            title = osascriptGet("tell application \"Music\" to name of current track");
            artist = osascriptGet("tell application \"Music\" to artist of current track");
            album = osascriptGet("tell application \"Music\" to album of current track");
            std::string pos = osascriptGet("tell application \"Music\" to player position");
            std::string dur = osascriptGet("tell application \"Music\" to duration of current track");
            try { posMs = (long long)(std::stod(pos) * 1000); } catch (...) {}
            try { durMs = (long long)(std::stod(dur) * 1000); } catch (...) {}
        }
    }

    return "{\"t\":\"" + escJson(title) +
           "\",\"a\":\"" + escJson(artist) +
           "\",\"al\":\"" + escJson(album) +
           "\",\"s\":" + std::to_string(status) +
           ",\"p\":" + std::to_string(posMs) +
           ",\"d\":" + std::to_string(durMs) + "}";
}

// --- Main ---

int main(int /*argc*/, char* /*argv*/[]) {
    signal(SIGINT, [](int) { _exit(0); });
    signal(SIGTERM, [](int) { _exit(0); });

    // The pairing keys beside the program are nobody else's business.
    umask(0077);
    chmod((getExeDir() + "approved_peers.txt").c_str(), 0600);
    printf("AudioBridge macOS Server starting...\n");

    char hostname[256];
    gethostname(hostname, sizeof(hostname));
    std::string computerName(hostname);
    size_t dotLocal = computerName.find(".local");
    if (dotLocal != std::string::npos) computerName = computerName.substr(0, dotLocal);
    printf("Server name: %s\n", computerName.c_str());

    ServerGui gui;
    if (!gui.initialize(computerName)) {
        fprintf(stderr, "Failed to initialize GUI\n");
        return 1;
    }

    std::mutex settingsMutex;
    AppSettings settings = loadSettings();
    gui.setJitterBufferMs(settings.jitterBufferMs);

    AudioCapture capture;
    AudioRender render;
    OpusEncoderWrapper encoder;
    OpusDecoderWrapper decoder;
    Network network;

    if (!encoder.initialize()) { fprintf(stderr, "Failed to init encoder\n"); return 1; }
    if (!decoder.initialize()) { fprintf(stderr, "Failed to init decoder\n"); return 1; }
    if (!capture.initialize()) { fprintf(stderr, "Failed to init capture\n"); return 1; }

    bool renderReady = false;
    if (!render.initialize()) {
        fprintf(stderr, "Warning: failed to initialize audio render (phone mic return unavailable)\n");
        gui.addLogMessage("Warning: no output device available for phone mic return");
    } else if (!render.start()) {
        fprintf(stderr, "Warning: failed to start audio render (phone mic return unavailable)\n");
        gui.addLogMessage("Warning: failed to start output device (phone mic return unavailable)");
    } else {
        renderReady = true;
    }

    std::atomic<uint64_t> packetsSent{0};
    std::atomic<uint64_t> bytesSent{0};
    std::atomic<float> peakLevel{0.0f};
    std::atomic<bool> permissionStateDirty{true};
    std::atomic<bool> mediaInfoRequested{false};
    std::mutex mediaWakeMutex;
    std::condition_variable mediaWakeCv;

    const bool windowVideo = WindowStreamHost::supported();
    WindowStreamHost windowStream(
        [&](uint64_t session, uint8_t type, const uint8_t* data, size_t length) {
            return network.sendVideo(session, type, data, length);
        },
        [&](const std::string& message) { gui.addLogMessage(message); });
    windowStream.allow(windowVideo && settings.videoSharing);
    if (windowVideo) {
        network.setVideoCallback([&](uint64_t session, const std::string& name, const VideoProtocol::Request& request) {
            windowStream.request(session, name, request);
        });
    }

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

    gui.setJitterChangeCallback([&](int bufferMs) {
        {
            std::lock_guard<std::mutex> lock(settingsMutex);
            settings.jitterBufferMs = bufferMs;
            saveSettings(settings);
        }
        network.sendSettings(bufferMs, 10, 480, false);
        permissionStateDirty = true;
        gui.addLogMessage("Jitter buffer target: " + std::to_string(bufferMs) + " ms");
    });
    gui.setPairApproveCallback([&](const std::string& clientId) {
        network.approvePeer(clientId);
        gui.updateApprovedPeers(network.getApprovedPeers());
    });
    gui.setPairDenyCallback([&](const std::string& clientId) {
        network.rejectPeer(clientId);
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
        if (applied) {
            gui.addLogMessage(std::string("Role updated for ") + network.getPeerName(clientId) +
                              ": " + (admin ? "Admin" : "Read only"));
        } else {
            gui.addLogMessage("The role of " + network.getPeerName(clientId) + " could not be saved");
        }
        return applied;
    });
    gui.setVideoSharingCallback([&](bool allowed) {
        bool saved = false;
        bool videoActive = false;
        bool rcAllowed = false;
        {
            std::lock_guard<std::mutex> lock(settingsMutex);
            settings.videoSharing = allowed;
            saved = saveSettings(settings);
            // Never leave it on without a record; switching it off always takes effect.
            if (allowed && !saved) settings.videoSharing = false;
            videoActive = windowVideo && settings.videoSharing;
            rcAllowed = settings.remoteControl;
        }
        windowStream.allow(videoActive);
        remoteInput.allow(videoActive && rcAllowed);
        permissionStateDirty = true;
        gui.addLogMessage(!saved ? "The video sharing setting could not be saved"
                          : videoActive ? "Video sharing is on for Admin devices" : "Video sharing is off");
        return saved;
    });
    gui.setRemoteControlCallback([&](bool allowed) {
        bool saved = false;
        bool videoActive = false;
        bool rcActive = false;
        {
            std::lock_guard<std::mutex> lock(settingsMutex);
            settings.remoteControl = allowed;
            saved = saveSettings(settings);
            // Never leave it on without a record; switching it off always takes effect.
            if (allowed && !saved) settings.remoteControl = false;
            videoActive = windowVideo && settings.videoSharing;
            rcActive = settings.remoteControl;
        }
        remoteInput.allow(videoActive && rcActive);
        permissionStateDirty = true;
        gui.addLogMessage(!saved ? "The remote control setting could not be saved"
                          : allowed ? "Remote control is allowed for Admin devices" : "Remote control is off");
        return saved;
    });

    network.setCallbacks(
        [&](const std::string& name) {
            packetsSent = 0;
            bytesSent = 0;
            gui.addLogMessage("Client connected: " + name + " (" + network.getClientAddress() + ")");
            gui.updateApprovedPeers(network.getApprovedPeers());
            int jitterMs = 10;
            {
                std::lock_guard<std::mutex> lock(settingsMutex);
                jitterMs = settings.jitterBufferMs;
            }
            network.sendSettings(jitterMs, 10, 480, false);
            permissionStateDirty = true;
        },
        [&]() {
            gui.addLogMessage("Connected phones: " + std::to_string(network.getClientCount()));
        },
        [&](bool paused) {
            gui.addLogMessage(std::string("Stream ") + (paused ? "PAUSED" : "RESUMED"));
        },
        [&](const uint8_t* opusData, int opusLen) {
            if (!opusData && opusLen == 0) { decoder.reset(); return; }
            float pcmOutput[960];
            int frames = decoder.decode(opusData, opusLen, pcmOutput, 960);
            if (frames > 0) render.pushAudio(pcmOutput, frames);
        },
        [&](const std::string& clientId, const std::string& name, const std::string& code) {
            if (clientId.empty()) { gui.clearPairRequest(); return; }
            gui.addLogMessage("Pair request from: " + name + " (ID: " + clientId + ")");
            gui.showPairRequest(clientId, name, code);
        },
        [&](uint8_t cmd) {
            const char* cmdName = "";
            switch (cmd) {
                case CTRL_MEDIA_PLAY_PAUSE: cmdName = "Play/Pause"; mediaPlayPause(); break;
                case CTRL_MEDIA_NEXT:       cmdName = "Next Track"; mediaNext(); break;
                case CTRL_MEDIA_PREV:       cmdName = "Prev Track"; mediaPrev(); break;
            }
            gui.addLogMessage(std::string("Media: ") + cmdName);
        },
        [&]() {
            mediaInfoRequested.store(true);
            mediaWakeCv.notify_one();
        }
    );

    if (!network.initialize(computerName)) {
        fprintf(stderr, "Failed to initialize network\n");
        return 1;
    }
    gui.addLogMessage("Network ready: discovery :4011, stream :4012");
    gui.addLogMessage("Server MAC: " + network.getServerMac());
    gui.addLogMessage(windowVideo ? "Window streaming ready (ScreenCaptureKit + VideoToolbox)"
                                  : "Window streaming unavailable (requires macOS 12.3+)");
    gui.updateApprovedPeers(network.getApprovedPeers());

    // Audio capture
    uint8_t opusBuf[4000];
    std::atomic<int64_t> lastAudioSentMs{0};
    auto startTime = std::chrono::steady_clock::now();

    AudioCapture::FrameCallback captureCallback = [&](const float* data, uint32_t frameCount) {
        if (!network.isConnected() || network.isPaused()) return;

        for (uint32_t i = 0; i < frameCount * 2; i++) {
            float absVal = data[i] < 0 ? -data[i] : data[i];
            float current = peakLevel.load();
            if (absVal > current) peakLevel.store(absVal);
        }

        int encoded = encoder.encode(data, frameCount, opusBuf, sizeof(opusBuf));
        if (encoded > 0) {
            network.sendAudio(opusBuf, encoded);
            lastAudioSentMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - startTime).count());
            packetsSent++;
            bytesSent += encoded + 16;
        }
    };

    if (!capture.start(captureCallback)) {
        fprintf(stderr, "Failed to start audio capture\n");
        return 1;
    }
    gui.addLogMessage("Audio capture started. Waiting for clients...");

    // Control state snapshot builder (DesktopControlState expects revision > 0 and <= 3s heartbeat).
    uint32_t controlRevision = 0;
    std::string previousControlState;
    auto buildControlSnapshot = [&]() -> std::string {
        int jitterMs = 10;
        bool videoAllowed = false;
        bool rcAllowed = false;
        {
            std::lock_guard<std::mutex> lock(settingsMutex);
            jitterMs = settings.jitterBufferMs;
            videoAllowed = settings.videoSharing;
            rcAllowed = settings.remoteControl;
        }
        const std::string state =
            "{\"jitter\":" + std::to_string(jitterMs) +
            ",\"frame\":10,\"pcm\":false,\"loopback\":false"
            ",\"captureReady\":true"
            ",\"outputReady\":" + std::string(renderReady ? "true" : "false") +
            ",\"voiceReady\":false,\"settingsEditable\":false"
            ",\"windowVideo\":" + std::string(windowVideo && videoAllowed ? "true" : "false") +
            ",\"windowInput\":" + std::string(windowVideo && videoAllowed && rcAllowed ? "true" : "false") +
            ",\"inputs\":[\"System default\"],\"input\":0,\"inputName\":\"System default\""
            ",\"outputs\":[\"System default\"],\"output\":0,\"outputName\":\"System default\""
            ",\"noise\":false,\"strength\":0,\"gate\":false,\"threshold\":50,\"hold\":300,\"lowCut\":false,\"makeup\":0";
        if (state != previousControlState) {
            previousControlState = state;
            ++controlRevision;
        }
        return state + ",\"revision\":" + std::to_string(controlRevision) + "}";
    };

    // Native maintenance thread: keeps DesktopControlState heartbeats, remote commands,
    // keepalives, and RTT pings alive even when the macOS GUI window is minimized or covered.
    std::atomic<bool> maintenanceRunning{true};
    std::thread maintenanceThread([&]() {
        auto lastKeepalive = startTime;
        auto lastPing = startTime;
        auto lastPeakReset = startTime;
        auto lastControlState = startTime - std::chrono::seconds(1);

        while (maintenanceRunning) {
            const auto now = std::chrono::steady_clock::now();

            network.processControls([&](const RemoteControl::Request& request) -> std::string {
                if (!request.command) {
                    permissionStateDirty = true;
                    return "";
                }
                if (request.command == 16) {
                    bool ok = false;
                    const char* cmdName = "";
                    switch (request.value) {
                        case CTRL_MEDIA_PLAY_PAUSE: cmdName = "Play/Pause"; ok = mediaPlayPause(); break;
                        case CTRL_MEDIA_NEXT:       cmdName = "Next Track"; ok = mediaNext(); break;
                        case CTRL_MEDIA_PREV:       cmdName = "Prev Track"; ok = mediaPrev(); break;
                        default: return "Unsupported media command";
                    }
                    gui.addLogMessage(std::string("Media: ") + cmdName + (ok ? " OK" : " failed"));
                    return ok ? "" : "No active Spotify or Music playback session";
                }
                return "Desktop audio settings editing is not supported on macOS";
            });

            const auto snapshot = buildControlSnapshot();
            if (permissionStateDirty.exchange(false) || now - lastControlState >= std::chrono::milliseconds(500)) {
                network.sendControlState(snapshot);
                lastControlState = now;
            }

            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - startTime).count();
            const auto sinceAudio = elapsedMs - lastAudioSentMs.load();
            if (now - lastKeepalive >= std::chrono::milliseconds(500) && network.isConnected() && sinceAudio >= 100) {
                network.sendKeepalive();
                lastKeepalive = now;
            }

            if (now - lastPing >= std::chrono::seconds(2) && network.isConnected()) {
                network.sendPing();
                lastPing = now;
            }

            if (now - lastPeakReset >= std::chrono::seconds(2)) {
                peakLevel.store(0.0f);
                lastPeakReset = now;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });

    gui.setTickCallback([&]() {
        const auto now = std::chrono::steady_clock::now();
        bool videoAllowed = false;
        bool rcAllowed = false;
        int jitterMs = 10;
        {
            std::lock_guard<std::mutex> lock(settingsMutex);
            videoAllowed = settings.videoSharing;
            rcAllowed = settings.remoteControl;
            jitterMs = settings.jitterBufferMs;
        }
        const auto uptimeMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - startTime).count();

        ServerStats stats;
        stats.connected = network.isConnected();
        stats.clientCount = static_cast<int>(network.getClientCount());
        stats.micOwner = network.getMicOwnerName();
        stats.paused = network.isPaused();
        stats.clientName = network.getClientNames();
        stats.clientAddress = network.getClientAddress();
        stats.packetsSent = packetsSent;
        stats.bytesSent = bytesSent;
        stats.kbps = (bytesSent > 0 && uptimeMs > 0) ? (bytesSent * 8.0 / double(uptimeMs)) : 0.0;
        stats.peakLevel = peakLevel;
        stats.jitterBufferMs = jitterMs;
        stats.sequenceNum = static_cast<uint32_t>(packetsSent.load());
        stats.uptimeSeconds = uptimeMs / 1000.0;
        stats.serverName = computerName;
        stats.serverMac = network.getServerMac();
        stats.windowVideo = windowVideo;
        stats.videoSharing = videoAllowed;
        stats.remoteControl = rcAllowed;

        gui.updateStats(stats);
    });

    // Media info polling thread
    std::atomic<bool> mediaThreadRunning{true};
    std::thread mediaInfoThread([&]() {
        std::string lastJson;
        while (mediaThreadRunning) {
            bool forced = mediaInfoRequested.exchange(false);

            if (network.isConnected()) {
                try {
                    std::string json = getMediaInfo();
                    if (forced || json != lastJson) {
                        lastJson = json;
                        network.sendMediaInfo(json);
                    }
                } catch (...) {}
            }

            std::unique_lock<std::mutex> lock(mediaWakeMutex);
            mediaWakeCv.wait_for(lock, std::chrono::seconds(2), [&] {
                return mediaInfoRequested.load() || !mediaThreadRunning.load();
            });
        }
    });

    gui.run();

    maintenanceRunning = false;
    if (maintenanceThread.joinable()) maintenanceThread.join();
    mediaThreadRunning = false;
    mediaWakeCv.notify_one();
    if (mediaInfoThread.joinable()) mediaInfoThread.join();
    capture.stop();
    remoteInput.stop();
    windowStream.stop();
    network.shutdown();
    render.stop();

    printf("AudioBridge shutdown.\n");
    return 0;
}
