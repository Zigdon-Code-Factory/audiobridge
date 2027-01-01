#include "client_connection.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <utility>

#include <mbedtls/error.h>
#include <mbedtls/ssl.h>

#ifdef _WIN32
#include <WinSock2.h>
#include <WS2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "client_log.h"
#include "remote_control.h"
#include "secure_pairing.h"

namespace abclient {
namespace {

constexpr DtlsSocket kNoSocket = static_cast<DtlsSocket>(-1);

#ifdef _WIN32
using SocketLength = int;
int lastSocketError() { return WSAGetLastError(); }
bool isUnreachable(int error) {
    return error == WSAEHOSTUNREACH || error == WSAENETUNREACH || error == WSAEACCES;
}
void closeHandle(DtlsSocket socket) { closesocket(socket); }
void setReceiveTimeout(DtlsSocket socket, int milliseconds) {
    DWORD timeout = static_cast<DWORD>(milliseconds);
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
}
#else
using SocketLength = socklen_t;
int lastSocketError() { return errno; }
// EPERM: iOS refuses LAN sends until the user allows Local Network access.
bool isUnreachable(int error) { return error == EHOSTUNREACH || error == ENETUNREACH || error == EPERM; }
void closeHandle(DtlsSocket socket) { close(socket); }
void setReceiveTimeout(DtlsSocket socket, int milliseconds) {
    timeval timeout{milliseconds / 1000, (milliseconds % 1000) * 1000};
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
}
#endif

int sendDatagram(DtlsSocket socket, const void* data, size_t length, const sockaddr_in& to) {
    return static_cast<int>(sendto(socket, static_cast<const char*>(data), static_cast<int>(length), 0,
                                   reinterpret_cast<const sockaddr*>(&to), sizeof(to)));
}

// Returns the datagram length, or 0 on timeout/error/another sender.
int receiveFrom(DtlsSocket socket, uint8_t* buffer, size_t size, const sockaddr_in& expected) {
    sockaddr_in from{};
    SocketLength fromLength = sizeof(from);
    const auto n = recvfrom(socket, reinterpret_cast<char*>(buffer), static_cast<int>(size), 0,
                            reinterpret_cast<sockaddr*>(&from), &fromLength);
    if (n <= 0) return 0;
    if (from.sin_addr.s_addr != expected.sin_addr.s_addr || from.sin_port != expected.sin_port) return 0;
    return static_cast<int>(n);
}

bool isDtlsRecord(const uint8_t* data, int length) { return length > 0 && data[0] >= 20 && data[0] <= 25; }

} // namespace

ClientConnection::ClientConnection(Host& host, Options options) : host_(host), options_(std::move(options)) {}

ClientConnection::~ClientConnection() { disconnect(); }

std::string ClientConnection::connect(const char* serverIp, int serverPort, const char* deviceName,
                                      const char* deviceId, const char* pskHex) {
    return connectWithGeneration(serverIp, serverPort, deviceName, deviceId, pskHex, beginLifecycleOp());
}

std::string ClientConnection::connectWithGeneration(const char* serverIp, int serverPort, const char* deviceName,
                                                    const char* deviceId, const char* pskHex, uint64_t generation) {
    auto isCurrent = [&]() {
        return lifecycleGeneration_.load(std::memory_order_acquire) == generation;
    };
    if (!isCurrent()) return "timeout";
    std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
    if (!isCurrent()) return "timeout";
    disconnectLocked();
    if (!isCurrent()) return "timeout";
    const std::string name(deviceName ? deviceName : ""), id(deviceId ? deviceId : "");
    if (!SecurePairing::validField(name, 128) || !SecurePairing::validField(id, 128))
        return "error|Invalid device identity";
    SecurePairing exchange;
    if (!exchange.generate()) return "error|Key generation failed";
    socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_ == kNoSocket) return "error|socket_failed";
    auto fail = [&](const std::string& reason) {
        dtlsSession_.reset();
        dtlsActive_ = false;
        closeSocket();
        return reason;
    };
    serverAddr_ = {};
    serverAddr_.sin_family = AF_INET;
    serverAddr_.sin_port = htons(static_cast<uint16_t>(serverPort));
    if (!serverIp || inet_pton(AF_INET, serverIp, &serverAddr_.sin_addr) != 1) return fail("error|invalid_ip");
    // Room for a video keyframe burst while the receive thread is busy.
    int sockBufBytes = 1048576, tos = 0xB8; // DSCP EF for Wi-Fi WMM voice priority
    setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&sockBufBytes), sizeof(sockBufBytes));
    setsockopt(socket_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sockBufBytes), sizeof(sockBufBytes));
    setsockopt(socket_, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof(tos));
    setReceiveTimeout(socket_, 100);

    int lastSendError = 0;
    auto sendText = [&](const std::string& message) {
        if (sendDatagram(socket_, message.data(), message.size(), serverAddr_) < 0) lastSendError = lastSocketError();
    };
    std::string key = pskHex && SecurePairing::validStoredKey(pskHex) ? pskHex : "";
    const std::string hello = "AB_CONNECT2|" + name + "|" + id + "|" +
        SecurePairing::commitment(name, id, exchange.publicKey()) + "|" + (key.empty() ? "pair" : "resume");
    sendText(hello);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    std::string serverPublic, newKey;
    bool accepted = false;
    bool heardFromServer = false;
    uint8_t packet[4096];
    while (isCurrent() && std::chrono::steady_clock::now() < deadline) {
        const int n = receiveFrom(socket_, packet, sizeof(packet), serverAddr_);
        if (n > 0) {
            heardFromServer = true;
            const std::string message(reinterpret_cast<char*>(packet), static_cast<size_t>(n));
            if (message.rfind("AB_REJECT|", 0) == 0) return fail("rejected|" + message.substr(10));
            if (message.rfind("AB_KEY2|", 0) == 0) {
                const auto pub = message.substr(8);
                // Never allow a challenge to change after the public key reveal.
                if (!serverPublic.empty() && serverPublic != pub) return fail("error|Pairing key changed");
                if (serverPublic.empty()) {
                    std::string code;
                    if (!exchange.derive(pub, name, id, false, newKey, code)) return fail("error|Invalid pairing key");
                    serverPublic = pub;
                    key = newKey;
                    emitSessionEvent(generation, "onPairPending", code.c_str());
                    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(35);
                }
                sendText("AB_KEY2|" + exchange.publicKey());
            } else if (message == "AB_ACCEPT2") {
                if (!SecurePairing::validStoredKey(key)) return fail("error|Pairing required");
                accepted = true;
                break;
            }
        }
        if (serverPublic.empty() && std::chrono::steady_clock::now() >= retry) {
            sendText(hello);
            retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        }
    }
    if (!accepted) {
        if (isCurrent() && !heardFromServer && isUnreachable(lastSendError) && !options_.unreachableHint.empty()) {
            AB_LOGE("[CONN] sendto failed: error=%d", lastSendError);
            return fail("error|" + options_.unreachableHint);
        }
        return fail("timeout");
    }

    dtlsSession_ = std::make_unique<DtlsSession>();
    if (!dtlsSession_->initClient(socket_, serverAddr_, id, DtlsSession::hexToBytes(key.substr(3))))
        return fail("dtls_failed");
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    bool ready = false;
    retry = std::chrono::steady_clock::now();
    while (isCurrent() && std::chrono::steady_clock::now() < deadline) {
        if (!dtlsSession_->isEstablished()) {
            const int ret = dtlsSession_->continueHandshake();
            if (ret != 0 && ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE)
                return fail("dtls_failed");
        } else {
            // Neither side streams until both have seen READY over the encrypted channel.
            if (std::chrono::steady_clock::now() >= retry) {
                if (dtlsSession_->send(reinterpret_cast<const uint8_t*>("AB_READY2"), 9) != 9) return fail("dtls_failed");
                retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
            }
            uint8_t plain[4096];
            const int n = dtlsSession_->recv(plain, sizeof(plain));
            if (n == 9 && std::memcmp(plain, "AB_READY2", 9) == 0) { ready = true; break; }
            if (n < 0) return fail("dtls_failed");
        }
        const int n = receiveFrom(socket_, packet, sizeof(packet), serverAddr_);
        if (isDtlsRecord(packet, n)) dtlsSession_->pushReceivedData(packet, static_cast<size_t>(n));
    }
    if (!ready || !isCurrent()) return fail("dtls_failed");
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(dtlsMutex_);
        streamStart_ = now;
        sequence_.store(0, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> pingLock(pingMutex_);
            pingPending_ = false;
        }
        rttMs_.store(0.0);
        dtlsActive_ = true;
    }
    lastServerPacket_ = now;
    connected_ = true;
    micThread_ = std::thread(&ClientConnection::micSendLoop, this);
    recvThread_ = std::thread(&ClientConnection::recvLoop, this, generation);
    return newKey.empty() ? "accepted" : "accepted|" + newKey;
}

void ClientConnection::enqueueMic(const uint8_t* data, size_t length) {
    if (!connected_ || length > sizeof(MicPacket::data)) return;
    // The real-time callback must never wait for encryption or a network send.
    std::unique_lock<std::mutex> lock(micMutex_, std::try_to_lock);
    if (!lock || !connected_ || micCount_ == MIC_QUEUE) return;
    auto& packet = micPackets_[(micHead_ + micCount_) % MIC_QUEUE];
    std::memcpy(packet.data, data, length);
    packet.length = length;
    ++micCount_;
    micCv_.notify_one();
}

void ClientConnection::disconnect() {
    disconnectWithGeneration(beginLifecycleOp());
}

void ClientConnection::disconnectWithGeneration(uint64_t generation) {
    // Wait for any superseded in-flight handshake to unwind (100 ms receive timeouts),
    // and skip teardown if an even newer connect/disconnect already took ownership.
    std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
    if (lifecycleGeneration_.load(std::memory_order_acquire) != generation) return;
    disconnectLocked();
}

void ClientConnection::disconnectLocked() {
    const bool wasConnected = connected_.exchange(false);
    const bool hasResources = wasConnected || recvThread_.joinable() || micThread_.joinable() ||
                              socket_ != kNoSocket || dtlsSession_ != nullptr;
    {
        std::lock_guard<std::mutex> lock(pingMutex_);
        pingPending_ = false;
    }
    rttMs_.store(0.0);
    if (!hasResources) return;

    AB_LOGI("[CONN] Disconnecting (wasConnected=%d)...", wasConnected ? 1 : 0);
    if (wasConnected && socket_ != kNoSocket) {
        const uint8_t payload = CTRL_DISCONNECT;
        sendFramedPacket(PACKET_CONTROL, &payload, 1);
    }

    micCv_.notify_all();
    if (micThread_.joinable()) micThread_.join();
    {
        std::lock_guard<std::mutex> lock(micMutex_);
        micCount_ = 0;
        micHead_ = 0;
    }

    if (recvThread_.joinable()) {
        if (recvThread_.get_id() == std::this_thread::get_id()) {
            recvThread_.detach();
        } else {
            recvThread_.join();
        }
    }

    {
        std::lock_guard<std::mutex> lock(dtlsMutex_);
        dtlsActive_ = false;
        dtlsSession_.reset();
    }
    closeSocket();
    AB_LOGI("[CONN] Disconnected");
}

void ClientConnection::sendControl(uint8_t command) {
    if (!connected_) return;
    sendFramedPacket(PACKET_CONTROL, &command, 1);
}

bool ClientConnection::sendDesktopControl(uint32_t request, uint32_t revision, uint32_t command, int32_t value) {
    if (!connected_) return false;
    uint8_t payload[RemoteControl::requestSize]{};
    RemoteControl::encode({request, revision, command, value}, payload);
    return sendFramedPacket(RemoteControl::requestType, payload, static_cast<uint16_t>(RemoteControl::requestSize));
}

bool ClientConnection::sendVideoRequest(const VideoProtocol::Request& request) {
    if (!connected_) return false;
    uint8_t payload[VideoProtocol::requestSize];
    VideoProtocol::encode(request, payload);
    return sendFramedPacket(VideoProtocol::controlType, payload, static_cast<uint16_t>(sizeof(payload)));
}

bool ClientConnection::sendInput(InputProtocol::Sender& input) {
    uint8_t payload[InputProtocol::packetSize];
    input.take(payload);
    return connected_ && sendFramedPacket(InputProtocol::packetType, payload, static_cast<uint16_t>(sizeof(payload)));
}

void ClientConnection::sendKeepalive() {
    if (!connected_) return;
    sendFramedPacket(PACKET_KEEPALIVE, nullptr, 0);
}

void ClientConnection::sendPing() {
    if (!connected_) return;
    std::lock_guard<std::mutex> lock(dtlsMutex_);
    if (!dtlsActive_ || !dtlsSession_) return;
    const auto now = std::chrono::steady_clock::now();
    const uint64_t timestamp = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now - streamStart_).count());
    uint8_t packet[HEADER_SIZE];
    abclient::writeHeader(packet, PACKET_PING, sequence_.fetch_add(1, std::memory_order_relaxed), timestamp, 0);
    {
        std::lock_guard<std::mutex> pingLock(pingMutex_);
        lastPingSent_ = now;
        pingPending_ = true;
    }
    dtlsSession_->send(packet, sizeof(packet));
}

bool ClientConnection::sendFramedPacket(uint8_t type, const uint8_t* payload, uint16_t payloadLength,
                                        const uint8_t* echoTimestamp) {
    if (payloadLength > 1400) return false;
    std::lock_guard<std::mutex> lock(dtlsMutex_);
    if (!dtlsActive_ || !dtlsSession_) return false;
    uint8_t packet[HEADER_SIZE + 1400];
    const uint64_t timestamp = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - streamStart_).count());
    abclient::writeHeader(packet, type, sequence_.fetch_add(1, std::memory_order_relaxed), timestamp, payloadLength);
    if (echoTimestamp) std::memcpy(packet + 6, echoTimestamp, 8);
    if (payload && payloadLength > 0) std::memcpy(packet + HEADER_SIZE, payload, payloadLength);
    return dtlsSession_->send(packet, static_cast<size_t>(HEADER_SIZE) + payloadLength) >= 0;
}

void ClientConnection::sendPacket(const uint8_t* data, size_t length) {
    std::lock_guard<std::mutex> lock(dtlsMutex_);
    if (dtlsActive_ && dtlsSession_) dtlsSession_->send(data, length);
}

void ClientConnection::emitSessionEvent(uint64_t generation, const char* method, const char* data) {
    if (lifecycleGeneration_.load(std::memory_order_acquire) != generation) return;
    host_.onSessionEvent(generation, method, data);
}

void ClientConnection::closeSocket() {
    if (socket_ != kNoSocket) {
        closeHandle(socket_);
        socket_ = kNoSocket;
    }
}

void ClientConnection::micSendLoop() {
    host_.onWorkerThreadStart(Host::Worker::MicSend);
    while (connected_) {
        MicPacket packet;
        {
            std::unique_lock<std::mutex> lock(micMutex_);
            micCv_.wait_for(lock, std::chrono::milliseconds(100), [this] { return !connected_ || micCount_ > 0; });
            if (!connected_) break;
            if (micCount_ == 0) continue;
            packet = micPackets_[micHead_];
            micHead_ = (micHead_ + 1) % MIC_QUEUE;
            --micCount_;
        }
        sendPacket(packet.data, packet.length);
    }
}

void ClientConnection::recvLoop(uint64_t generation) {
    AB_LOGI("[RECV] Thread started");
    host_.onWorkerThreadStart(Host::Worker::Receive);
    uint8_t buffer[4096];
    while (connected_) {
        // Unauthenticated traffic must not keep a dead session alive.
        if (std::chrono::steady_clock::now() - lastServerPacket_ > std::chrono::seconds(5)) {
            AB_LOGI("[RECV] Server timeout");
            connected_ = false;
            emitSessionEvent(generation, "onDisconnected", "timeout");
            break;
        }
        const int received = receiveFrom(socket_, buffer, sizeof(buffer), serverAddr_);
        if (!dtlsActive_ || !dtlsSession_ || !isDtlsRecord(buffer, received)) continue;

        uint8_t plain[2048];
        int n;
        {
            std::lock_guard<std::mutex> lock(dtlsMutex_);
            dtlsSession_->pushReceivedData(buffer, static_cast<size_t>(received));
            n = dtlsSession_->recv(plain, sizeof(plain));
        }
        if (n > 0) {
            lastServerPacket_ = std::chrono::steady_clock::now();
            processPacket(generation, plain, n);
        } else if (n < 0 && n != MBEDTLS_ERR_SSL_WANT_READ) {
            AB_LOGE("[RECV] DTLS recv error: -0x%04x", -n);
            connected_ = false;
            emitSessionEvent(generation, "onDisconnected", "dtls_error");
            break;
        }
    }
    AB_LOGI("[RECV] Thread exiting");
}

void ClientConnection::processPacket(uint64_t generation, const uint8_t* data, int length) {
    PacketHeader header;
    if (!readHeader(data, static_cast<size_t>(length), header) || header.version != PROTOCOL_VERSION) return;
    if (length != HEADER_SIZE + header.payloadLength) return;
    const uint8_t* payload = data + HEADER_SIZE;
    const uint16_t payloadLength = header.payloadLength;

    switch (header.type) {
    case PACKET_AUDIO:
    case PACKET_AUDIO_PCM:
        host_.onAudioPacket(data, length);
        break;

    case PACKET_KEEPALIVE:
        // Liveness only; lastServerPacket_ is already updated.
        break;

    case PACKET_CONTROL:
        if (payloadLength >= 1 && payload[0] == CTRL_DISCONNECT) {
            AB_LOGI("[RECV] Server sent disconnect");
            connected_ = false;
            emitSessionEvent(generation, "onDisconnected", "server_disconnect");
        }
        break;

    case PACKET_SESSION_INFO:
        if (payloadLength == 2) {
            const std::string status = std::string("{\"micAllowed\":") + (payload[0] ? "true" : "false") +
                ",\"clients\":" + std::to_string(payload[1]) + "}";
            emitSessionEvent(generation, "onSessionInfo", status.c_str());
        }
        break;

    case PACKET_DESKTOP_STATE:
    case PACKET_DESKTOP_RESULT:
        if (payloadLength > 0 && payloadLength <= 2032) {
            const std::string json(reinterpret_cast<const char*>(payload), payloadLength);
            if (json.find('\0') == std::string::npos)
                emitSessionEvent(generation, header.type == PACKET_DESKTOP_STATE ? "onDesktopState" : "onDesktopResult", json.c_str());
        }
        break;

    case VideoProtocol::controlType:
        if (payloadLength > 0) {
            const std::string json(reinterpret_cast<const char*>(payload), payloadLength);
            if (json.find('\0') == std::string::npos) emitSessionEvent(generation, "onVideoState", json.c_str());
        }
        break;

    case VideoProtocol::dataType:
        host_.onVideoFragment(payload, payloadLength);
        break;

    case PACKET_MEDIA_INFO: {
        const std::string json(reinterpret_cast<const char*>(payload), payloadLength);
        emitSessionEvent(generation, "onMediaInfo", json.c_str());
        break;
    }

    case PACKET_PING: {
        sendFramedPacket(PACKET_PONG, nullptr, 0, data + 6); // echo timestamp
        break;
    }

    case PACKET_PONG: {
        double rtt = -1.0;
        {
            std::lock_guard<std::mutex> lock(pingMutex_);
            if (pingPending_) {
                rtt = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - lastPingSent_).count();
                pingPending_ = false;
            }
        }
        if (rtt >= 0.0) {
            const double previous = rttMs_.load();
            rttMs_.store(previous == 0.0 ? rtt : (previous * 0.7 + rtt * 0.3));
        }
        break;
    }

    case PACKET_SETTINGS: {
        StreamSettings settings;
        if (!parseSettings(data, static_cast<size_t>(length), settings)) break;
        AB_LOGI("[RECV] Settings: jitter=%u ms, frame=%u (%u samples = %.2f ms), codec=%s",
                settings.jitterMs, settings.frameMs, settings.frameSamples,
                settings.frameSamples * 1000.0 / SAMPLE_RATE, settings.rawPcm ? "PCM" : "Opus");
        host_.onStreamSettings(settings);
        if (settings.frameMsValid) emitSessionEvent(generation, "onFrameSizeUpdate", std::to_string(settings.frameMs).c_str());
        emitSessionEvent(generation, "onSettingsUpdate", std::to_string(settings.jitterMs).c_str());
        char config[128];
        std::snprintf(config, sizeof(config), "{\"jitter\":%u,\"samples\":%u,\"pcm\":%s}",
                      static_cast<unsigned>(settings.jitterMs), static_cast<unsigned>(settings.frameSamples),
                      settings.rawPcm ? "true" : "false");
        emitSessionEvent(generation, "onStreamConfig", config);
        break;
    }
    }
}

} // namespace abclient
