#pragma once
// Phone side of the AudioBridge connection, shared by the Android and iOS apps:
// pairing (AB_CONNECT2 / AB_KEY2 / AB_ACCEPT2), the DTLS-PSK handshake and READY
// barrier, the encrypted receive loop, and keepalive/ping/control/microphone sends.
// The PC side is secure_server.h.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "client_protocol.h"
#include "dtls_session.h"
#include "video_protocol.h"
#include "input_protocol.h"

namespace abclient {

class ClientConnection {
public:
    // Implemented by the app layer. Calls arrive on the connection's worker threads
    // (or on the caller of connect() for onPairPending) and must not block for long.
    class Host {
    public:
        virtual ~Host() = default;
        // Events for Dart, with the same names on both platforms: onPairPending,
        // onDisconnected, onSessionInfo, onDesktopState, onDesktopResult, onMediaInfo,
        // onFrameSizeUpdate, onSettingsUpdate, onStreamConfig, onVideoState.
        virtual void onEvent(const char* method, const char* data) = 0;
        // Generation-tagged variant so UI bridges can drop events queued on the main
        // thread after a newer connect/disconnect has already advanced the generation.
        virtual void onSessionEvent(uint64_t /*generation*/, const char* method, const char* data) {
            onEvent(method, data);
        }
        // A decrypted PACKET_AUDIO / PACKET_AUDIO_PCM packet, header included.
        virtual void onAudioPacket(const uint8_t* packet, int length) = 0;
        // PACKET_SETTINGS, before the matching onEvent calls.
        virtual void onStreamSettings(const StreamSettings& settings) = 0;
        // A window-video fragment (video_protocol.h), on the receive thread.
        virtual void onVideoFragment(const uint8_t* /*data*/, size_t /*length*/) {}
        enum class Worker { Receive, MicSend };
        // First call on each worker thread, e.g. to raise its priority.
        virtual void onWorkerThreadStart(Worker) {}
    };

    struct Options {
        // When the PC never answered and sends failed as unreachable (no route, or the
        // OS blocked LAN access), connect() returns "error|<hint>". Empty: "timeout".
        std::string unreachableHint;
    };

    explicit ClientConnection(Host& host, Options options = {});
    ~ClientConnection();
    ClientConnection(const ClientConnection&) = delete;
    ClientConnection& operator=(const ClientConnection&) = delete;

    // Reserve a monotonic lifecycle token synchronously on the caller's ordering thread
    // (e.g. main/UI thread) before dispatching connectWithGeneration / disconnectWithGeneration
    // to a worker queue, guaranteeing newer requests cancel superseded ones regardless of
    // worker scheduling order.
    uint64_t beginLifecycleOp() {
        return lifecycleGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    uint64_t currentLifecycleOp() const {
        return lifecycleGeneration_.load(std::memory_order_acquire);
    }

    // Blocking, with bounded deadlines (5 s to answer, 35 s for pairing approval,
    // 10 s for the DTLS handshake). Any previous session is closed first. Returns "accepted",
    // "accepted|<new key>" after pairing, "rejected|<reason>", "timeout",
    // "dtls_failed" or "error|<message>". pskHex is the stored key, or empty to pair.
    std::string connect(const char* serverIp, int serverPort, const char* deviceName,
                        const char* deviceId, const char* pskHex);
    std::string connectWithGeneration(const char* serverIp, int serverPort, const char* deviceName,
                                      const char* deviceId, const char* pskHex, uint64_t generation);
    void disconnect();
    void disconnectWithGeneration(uint64_t generation);

    // Real-time safe: copies into a small queue or drops the packet, never waits.
    void enqueueMic(const uint8_t* data, size_t length);

    void sendControl(uint8_t command);
    bool sendDesktopControl(uint32_t request, uint32_t revision, uint32_t command, int32_t value);
    bool sendVideoRequest(const VideoProtocol::Request& request);
    // Sends the sender's next packet; it is repeated later if this one is lost.
    bool sendInput(InputProtocol::Sender& input);
    void sendKeepalive();
    void sendPing();

    double rttMs() const { return rttMs_.load(); }
    bool isConnected() const { return connected_.load(); }
    bool isDtlsActive() const { return dtlsActive_.load(); }

private:
    static constexpr size_t MIC_QUEUE = 8;
    struct MicPacket {
        uint8_t data[1500];
        size_t length = 0;
    };

    bool sendFramedPacket(uint8_t type, const uint8_t* payload, uint16_t payloadLength,
                          const uint8_t* echoTimestamp = nullptr);
    void sendPacket(const uint8_t* data, size_t length);
    void emitSessionEvent(uint64_t generation, const char* method, const char* data);
    void closeSocket();
    void disconnectLocked();
    void micSendLoop();
    void recvLoop(uint64_t generation);
    void processPacket(uint64_t generation, const uint8_t* data, int length);

    Host& host_;
    const Options options_;
    std::recursive_mutex lifecycleMutex_;
    std::atomic<uint64_t> lifecycleGeneration_{0};
    MicPacket micPackets_[MIC_QUEUE];
    size_t micHead_ = 0, micCount_ = 0;
    std::mutex micMutex_;
    std::condition_variable micCv_;
    std::thread micThread_;
    DtlsSocket socket_ = static_cast<DtlsSocket>(-1);
    sockaddr_in serverAddr_{};
    std::unique_ptr<DtlsSession> dtlsSession_;
    std::mutex dtlsMutex_;
    std::atomic<bool> dtlsActive_{false};
    std::atomic<bool> connected_{false};
    std::thread recvThread_;
    std::chrono::steady_clock::time_point streamStart_;
    std::chrono::steady_clock::time_point lastServerPacket_; // receive thread after connect
    std::mutex pingMutex_;
    std::chrono::steady_clock::time_point lastPingSent_;
    bool pingPending_ = false;
    std::atomic<double> rttMs_{0.0};
    std::atomic<uint32_t> sequence_{0};
};

} // namespace abclient
