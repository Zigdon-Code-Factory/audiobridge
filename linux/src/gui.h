#pragma once
#include <string>
#include <vector>
#include <mutex>
#include <functional>
#include <map>
#include <memory>
#include <cstdint>

// Forward declarations
struct ApprovedPeer;
class AppUpdater;

#include "webview/webview.h"
#include "gui_tick_timer.h"

struct ServerStats {
    bool connected = false;
    int clientCount = 0;
    std::string micOwner;
    bool paused = false;
    std::string clientName;
    std::string clientAddress;
    uint64_t packetsSent = 0;
    uint64_t bytesSent = 0;
    double kbps = 0.0;
    float peakLevel = 0.0f;
    float micPeakLevel = 0.0f;
    bool encrypted = false;
    bool rawPcm = true;
    bool voiceQos = false;
    bool kernelTap = false;
    bool captureReady = false;
    bool outputReady = false;
    bool videoSharingSupported = false; // host supports window/display capture
    bool videoSharing = false;          // Admin devices may watch windows/displays
    bool remoteControl = false;     // Admin devices may control the watched window
    bool localMic = false;          // passthrough capture is running
    bool localMicEnabled = false;   // user turned passthrough on (may be waiting for the device)
    std::wstring localMicId;
    std::string localMicName;       // UTF-8 display name of the selected microphone
    std::string localMicError;      // why an enabled PC microphone is not running
    std::vector<std::pair<std::wstring, std::wstring>> localInputs;
    bool captureLoopback = true;
    int jitterBufferMs = 10;
    int frameSizeMs = 2; // 2 => 2.5ms (120 samples), 5, 10, 20
    uint32_t sequenceNum = 0;
    double uptimeSeconds = 0.0;
    std::string serverName;
    std::string serverMac;
    double clientRttMs = 0.0;
    std::string voiceJson = "{}";
};

struct PairRequest {
    std::string clientId;
    std::string clientName;
    std::string code;
    bool pending = false;
};

class ServerGui {
public:
    using JitterChangeCallback = std::function<void(int bufferMs)>;
    using FrameSizeChangeCallback = std::function<void(int frameSizeMs)>;
    using CodecChangeCallback = std::function<void(bool rawPcm)>;
    using PairApproveCallback = std::function<void(const std::string& clientId)>;
    using PairDenyCallback = std::function<void(const std::string& clientId)>;
    using RevokeCallback = std::function<bool(const std::string& clientId)>;
    using DeviceChangeCallback = std::function<bool(const std::wstring& deviceId)>;
    using PeerRoleCallback = std::function<bool(const std::string&, bool)>;
    using CaptureModeCallback = std::function<bool(bool loopback)>;
    using TickCallback = std::function<void()>;
    using VoiceChangeCallback = std::function<void(const std::string&)>;
    using VoiceRecordCallback = std::function<void(bool)>;
    using VoiceClipCallback = std::function<std::string(bool)>;

    ServerGui();
    ~ServerGui();

    bool initialize(const std::string& title);

    // Run the event loop (blocks until window closed)
    void run();
    void runForTest(unsigned milliseconds);

    // Update data (thread-safe)
    void updateStats(const ServerStats& stats);
    void updateApprovedPeers(const std::map<std::string, ApprovedPeer>& peers);
    void showPairRequest(const std::string& clientId, const std::string& name, const std::string& code);
    void clearPairRequest();
    void addLogMessage(const std::string& msg);
    void updateDevices(const std::vector<std::pair<std::wstring, std::wstring>>& devices,
                       const std::wstring& currentId, const std::wstring& defaultName);
    void updateOutDevices(const std::vector<std::pair<std::wstring, std::wstring>>& devices,
                       const std::wstring& currentId, const std::wstring& defaultName);

    // Set callbacks
    void setJitterChangeCallback(JitterChangeCallback cb) { onJitterChange_ = cb; }
    void setFrameSizeChangeCallback(FrameSizeChangeCallback cb) { onFrameSizeChange_ = cb; }
    void setCodecChangeCallback(CodecChangeCallback cb) { onCodecChange_ = cb; }
    void setPairApproveCallback(PairApproveCallback cb) { onPairApprove_ = cb; }
    void setPairDenyCallback(PairDenyCallback cb) { onPairDeny_ = cb; }
    void setRevokeCallback(RevokeCallback cb) { onRevoke_ = cb; }
    void setPeerRoleCallback(PeerRoleCallback cb) { onPeerRole_ = cb; }
    std::string remoteDevicesJson() const;
    std::string applyRemoteAudio(uint32_t command, int value);
    void setDeviceChangeCallback(DeviceChangeCallback cb) { onDeviceChange_ = cb; }
    void setOutDeviceChangeCallback(DeviceChangeCallback cb) { onOutDeviceChange_ = cb; }
    static std::string wideToUtf8(const std::wstring& ws);
    static std::string remoteLabel(const std::string& s, size_t maxBytes);
    // Returns an empty string when applied, otherwise a user-facing reason.
    using LocalMicCallback = std::function<std::string(const std::string&, bool selectOnly)>;
    void setLocalMicCallback(LocalMicCallback cb) { onLocalMic_ = cb; }
    void setVideoSharingCallback(std::function<bool(bool)> cb) { onVideoSharing_ = std::move(cb); }
    void setRemoteControlCallback(std::function<bool(bool)> cb) { onRemoteControl_ = std::move(cb); }
    void setCaptureModeCallback(CaptureModeCallback cb) { onCaptureMode_ = cb; }
    void setTickCallback(TickCallback cb) { tickTimer_.setCallback(std::move(cb)); }
    void setVoiceChangeCallback(VoiceChangeCallback cb) { onVoiceChange_ = cb; }
    void setVoiceRecordCallback(VoiceRecordCallback cb) { onVoiceRecord_ = cb; }
    void setVoiceClipCallback(VoiceClipCallback cb) { onVoiceClip_ = cb; }
    int getJitterBufferMs() const { return jitterBufferMs_; }
    void setJitterBufferMs(int ms) { jitterBufferMs_ = ms; }
    int getFrameSizeMs() const { return frameSizeMs_; }
    void setFrameSizeMs(int ms) { frameSizeMs_ = ms; }
    bool getRawPcm() const { return rawPcm_; }
    void setRawPcm(bool raw) { rawPcm_ = raw; }

private:
    void setupBindings();
    std::string buildStateJson();
    int getCurrentDeviceIndex() const;
    int getCurrentOutDeviceIndex() const;
    static std::string escapeJson(const std::string& s);


    std::unique_ptr<webview::webview> webview_;
    std::unique_ptr<AppUpdater> updater_;
    int jitterBufferMs_ = 10;
    int frameSizeMs_ = 2;
    bool rawPcm_ = true;

    // Thread-safe data
    mutable std::mutex dataMutex_;
    ServerStats stats_;
    std::vector<std::pair<std::string, std::string>> approvedPeers_;  // id, name
    std::vector<int64_t> peerTimestamps_;
    std::vector<bool> peerAdmins_;
    PairRequest pairRequest_;
    std::vector<std::string> logMessages_;
    static constexpr int MAX_LOG_MESSAGES = 50;

    // Device lists
    struct DeviceEntry { std::wstring id; std::string name; };
    std::vector<DeviceEntry> audioDevices_;
    std::wstring currentDeviceId_;
    std::vector<DeviceEntry> outAudioDevices_;
    std::wstring currentOutDeviceId_;
    std::string defaultDeviceName_;
    std::string defaultOutDeviceName_;
    bool devicesChanged_ = true;
    bool outDevicesChanged_ = true;
    uint64_t remoteDeviceGeneration_ = 0;

    // Callbacks
    JitterChangeCallback onJitterChange_;
    FrameSizeChangeCallback onFrameSizeChange_;
    CodecChangeCallback onCodecChange_;
    PairApproveCallback onPairApprove_;
    PairDenyCallback onPairDeny_;
    RevokeCallback onRevoke_;
    PeerRoleCallback onPeerRole_;
    DeviceChangeCallback onDeviceChange_;
    DeviceChangeCallback onOutDeviceChange_;
    LocalMicCallback onLocalMic_;
    std::function<bool(bool)> onVideoSharing_;  // false: not saved
    std::function<bool(bool)> onRemoteControl_; // false: not saved
    CaptureModeCallback onCaptureMode_;
    GuiTickTimer tickTimer_;
    VoiceChangeCallback onVoiceChange_;
    VoiceRecordCallback onVoiceRecord_;
    VoiceClipCallback onVoiceClip_;
};
