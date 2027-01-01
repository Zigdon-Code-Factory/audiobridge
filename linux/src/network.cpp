#include "network.h"
#include "secure_pairing.h"
#include "linux_platform.h"
#include <cstdio>
#include <cstring>
#include <vector>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <ctime>
#include <sys/ioctl.h>
#include <linux/if.h>

Network::Network() {}

Network::~Network() {
    shutdown();
}

bool Network::initialize(const std::string& serverName, uint16_t discoveryPort, uint16_t streamPort) {
    serverName_ = serverName;
    macAddress_ = getMacAddress();
    loadApprovedPeers();

    // Discovery socket (port 4011)
    discoverySocket_ = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
    if (discoverySocket_ < 0) {
        printf("Failed to create discovery socket\n");
        return false;
    }

    int reuseAddr = 1;
    setsockopt(discoverySocket_, SOL_SOCKET, SO_REUSEADDR, &reuseAddr, sizeof(reuseAddr));
    int broadcast = 1;
    setsockopt(discoverySocket_, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));

    sockaddr_in bindAddr{};
    bindAddr.sin_family = AF_INET;
    bindAddr.sin_port = htons(discoveryPort);
    // Ephemeral-port fixtures are loopback-only, never advertise on the LAN.
    bindAddr.sin_addr.s_addr = discoveryPort==0&&streamPort==0 ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);

    if (bind(discoverySocket_, (sockaddr*)&bindAddr, sizeof(bindAddr)) < 0) {
        printf("Failed to bind discovery socket on port 4011\n");
        return false;
    }

    // Stream socket (port 4012)
    streamSocket_ = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
    if (streamSocket_ < 0) {
        printf("Failed to create stream socket\n");
        return false;
    }

    // Only one server may own the stream port; UDP has no TIME_WAIT.

    bindAddr.sin_port = htons(streamPort);
    if (bind(streamSocket_, (sockaddr*)&bindAddr, sizeof(bindAddr)) < 0) {
        printf("Failed to bind stream socket on port 4012\n");
        return false;
    }

    socklen_t boundLen = sizeof(bindAddr);
    if (getsockname(streamSocket_, (sockaddr*)&bindAddr, &boundLen) != 0) return false;
    streamPort_ = ntohs(bindAddr.sin_port);

    // Set receive timeout
    timeval timeout{0, 100000}; // 100ms
    setsockopt(streamSocket_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(streamSocket_, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    int sockBufBytes = 262144;
    setsockopt(streamSocket_, SOL_SOCKET, SO_SNDBUF, &sockBufBytes, sizeof(sockBufBytes));
    setsockopt(streamSocket_, SOL_SOCKET, SO_RCVBUF, &sockBufBytes, sizeof(sockBufBytes));
    const int tos = 0xb8; // DSCP EF, mapped to WMM voice by capable networks.
    voiceQos_ = setsockopt(streamSocket_, IPPROTO_IP, IP_TOS, &tos, sizeof(tos)) == 0;

    sessions_ = std::make_unique<SecureServer>(streamSocket_, [this](const std::string& id) {
        return isPeerApproved(id) ? getPeerPsk(id) : "";
    });
    sessions_->enableControls([this](const std::string& id, const std::string& key) {
        std::lock_guard<std::mutex> lock(peersMutex_);
        const auto found = approvedPeers_.find(id);
        return found != approvedPeers_.end() && found->second.pskHex == key && found->second.admin;
    });
    if (onVideoRequest_) sessions_->enableVideo();
    running_ = true;
    discoveryThread_ = std::thread(&Network::discoveryThread, this);
    streamThread_ = std::thread(&Network::streamThread, this);

    printf("Listening: discovery port %u, stream port %u\n", unsigned(discoveryPort), unsigned(streamPort_));
    printf("Server MAC: %s\n", macAddress_.c_str());
    {
        std::lock_guard<std::mutex> lock(peersMutex_);
        printf("Approved peers: %zu\n", approvedPeers_.size());
    }
    return true;
}

void Network::shutdown() {
    running_ = false;
    if (discoveryThread_.joinable()) discoveryThread_.join();
    if (streamThread_.joinable()) streamThread_.join();
    if (sessions_) sessions_->close();
    { std::lock_guard<std::mutex> lock(controlsMutex_); controls_.clear(); }
    if (discoverySocket_ >= 0) { close(discoverySocket_); discoverySocket_ = -1; }
    if (streamSocket_ >= 0) { close(streamSocket_); streamSocket_ = -1; }
}

void Network::discoveryThread() {
    char buf[256];
    while (running_) {
        sockaddr_in senderAddr{};
        socklen_t addrLen = sizeof(senderAddr);

        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(discoverySocket_, &readSet);
        timeval tv{0, 200000};

        int sel = select(discoverySocket_ + 1, &readSet, nullptr, nullptr, &tv);
        if (sel <= 0) continue;

        ssize_t received = recvfrom(discoverySocket_, buf, sizeof(buf) - 1, 0,
                                     (sockaddr*)&senderAddr, &addrLen);
        if (received <= 0) continue;

        buf[received] = '\0';
        if (strcmp(buf, "AB_DISCOVER") == 0) {
            char response[512];
            snprintf(response, sizeof(response), "AB_OFFER|%s|%u|%s",
                     serverName_.c_str(), unsigned(streamPort_), macAddress_.c_str());

            sendto(discoverySocket_, response, strlen(response), 0,
                   (sockaddr*)&senderAddr, addrLen);
        }
    }
}

std::string Network::getMacAddress() {
    struct ifaddrs* ifaddr = nullptr;
    if (getifaddrs(&ifaddr) != 0) return "00:00:00:00:00:00";

    // Find first non-loopback interface
    std::string ifname;
    for (struct ifaddrs* ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr) continue;
        if (ifa->ifa_addr->sa_family != AF_INET) continue;
        if (ifa->ifa_flags & IFF_LOOPBACK) continue;
        ifname = ifa->ifa_name;
        break;
    }
    freeifaddrs(ifaddr);

    if (ifname.empty()) return "00:00:00:00:00:00";

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return "00:00:00:00:00:00";

    struct ifreq ifr{};
    strncpy(ifr.ifr_name, ifname.c_str(), IFNAMSIZ - 1);

    if (ioctl(sock, SIOCGIFHWADDR, &ifr) < 0) {
        close(sock);
        return "00:00:00:00:00:00";
    }
    close(sock);

    unsigned char* mac = (unsigned char*)ifr.ifr_hwaddr.sa_data;
    char macStr[18];
    snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return macStr;
}

// --- Peer Persistence ---

std::string Network::getPeersFilePath() const {
    return LinuxPlatform::dataDir() + "/approved_peers.txt";
}

void Network::loadApprovedPeers() {
    std::lock_guard<std::mutex> lock(peersMutex_);
    approvedPeers_.clear();

    std::string filePath = getPeersFilePath();
    std::ifstream file(filePath);
    if (!file.is_open()) {
        const auto legacy = LinuxPlatform::exeDir()+"approved_peers.txt";
        if (legacy != filePath && !std::filesystem::exists(filePath)) {
            std::ifstream old(legacy);
            if(old) {
                std::ostringstream bytes; bytes<<old.rdbuf();
                if(LinuxPlatform::atomicWrite(filePath,bytes.str()))file.open(filePath);
            }
        }
        if(!file.is_open())return;
    }

    std::string line;
    int64_t now = std::time(nullptr);
    int64_t expirySeconds = PEER_EXPIRY_DAYS * 24LL * 3600LL;
    int loaded = 0, expired = 0;

    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;

        std::istringstream iss(line);
        std::string id, name, tsStr, pskHex;
        if (!std::getline(iss, id, '|')) continue;
        if (!std::getline(iss, name, '|')) continue;
        if (!std::getline(iss, tsStr, '|')) continue;
        std::getline(iss, pskHex, '|');
        std::string role;
        std::getline(iss, role, '|');

        if (!SecurePairing::validStoredKey(pskHex)) continue;
        int64_t ts = 0;
        try { ts = std::stoll(tsStr); } catch (...) { continue; }

        if (now - ts > expirySeconds) { expired++; continue; }

        ApprovedPeer peer;
        peer.clientId = id;
        peer.clientName = name;
        peer.lastConnected = ts;
        peer.pskHex = pskHex;
        peer.admin = RemoteControl::storedAdmin(role);
        approvedPeers_[id] = peer;
        loaded++;
    }

    if (loaded > 0 || expired > 0) {
        printf("Loaded %d approved peer(s), %d expired\n", loaded, expired);
    }

    if (expired > 0) {
        file.close();
        saveApprovedPeers();
    }
}

bool Network::saveApprovedPeers() {
    std::ostringstream file;
    file << "# AudioBridge approved peers\n";
    file << "# Format: clientId|clientName|lastConnected(unix)|psk_hex|role\n";
    for (const auto& [id, peer] : approvedPeers_)
        file << peer.clientId << "|" << peer.clientName << "|" << peer.lastConnected
             << "|" << peer.pskHex << "|" << (peer.admin ? "admin" : "reader") << "\n";
    return LinuxPlatform::atomicWrite(getPeersFilePath(), file.str());
}

bool Network::isPeerApproved(const std::string& clientId) const {
    std::lock_guard<std::mutex> lock(peersMutex_);
    auto it = approvedPeers_.find(clientId);
    if (it == approvedPeers_.end()) return false;
    int64_t now = std::time(nullptr);
    int64_t expirySeconds = PEER_EXPIRY_DAYS * 24LL * 3600LL;
    return (now - it->second.lastConnected) <= expirySeconds;
}

std::string Network::getPeerName(const std::string& clientId) const {
    std::lock_guard<std::mutex> lock(peersMutex_);
    auto it = approvedPeers_.find(clientId);
    if (it != approvedPeers_.end()) return it->second.clientName;
    return "";
}

void Network::touchPeer(const std::string& clientId, const std::string& clientName) {
    std::lock_guard<std::mutex> lock(peersMutex_);
    auto it = approvedPeers_.find(clientId);
    if (it != approvedPeers_.end()) {
        it->second.lastConnected = std::time(nullptr);
    } else {
        ApprovedPeer peer;
        peer.clientId = clientId;
        peer.clientName = clientName;
        peer.lastConnected = std::time(nullptr);
        approvedPeers_[clientId] = peer;
    }
    saveApprovedPeers();
}

// --- DTLS ---

std::string Network::getPeerPsk(const std::string& clientId) const {
    std::lock_guard<std::mutex> lock(peersMutex_);
    auto it = approvedPeers_.find(clientId);
    if (it != approvedPeers_.end()) return it->second.pskHex;
    return "";
}

void Network::setPeerPsk(const std::string& clientId, const std::string& pskHex) {
    std::lock_guard<std::mutex> lock(peersMutex_);
    auto it = approvedPeers_.find(clientId);
    if (it != approvedPeers_.end()) {
        if (it->second.pskHex != pskHex) it->second.admin = false;
        it->second.pskHex = pskHex;
        saveApprovedPeers();
    }
}

std::map<std::string, ApprovedPeer> Network::getApprovedPeers() const {
    std::lock_guard<std::mutex> lock(peersMutex_);
    return approvedPeers_;
}

// Linux transport dispatch (mirrors common/network_sessions.inc with Video and Input enabled).
void Network::streamThread() {
    uint8_t buffer[4096];
    while (running_) {
        sockaddr_in peer{};
        socklen_t addrLen = sizeof(peer);
        int n = static_cast<int>(recvfrom(streamSocket_, reinterpret_cast<char*>(buffer), sizeof(buffer), 0,
                                          (sockaddr*)&peer, &addrLen));
        auto events = sessions_->poll(n > 0 ? &peer : nullptr, buffer, n > 0 ? size_t(n) : 0);
        for (const auto& event : events) {
            switch (event.kind) {
            case SecureServer::Kind::Connected:
                if (!sessions_->publish(event, [&] {
                        touchPeer(event.id, event.name);
                        setPeerPsk(event.id, event.key);
                    }))
                    break;
                if (onConnect_)
                    onConnect_(event.name);
                break;
            case SecureServer::Kind::Disconnected:
                if (onSessionEnd_)
                    onSessionEnd_(event.session);
                if (onDisconnect_)
                    onDisconnect_();
                break;
            case SecureServer::Kind::Pair:
                if (onPairRequest_)
                    onPairRequest_(event.id, event.name, event.code);
                break;
            case SecureServer::Kind::Pause:
                if (onPause_)
                    onPause_(isPaused());
                break;
            case SecureServer::Kind::Mic:
                if (onMicAudio_)
                    onMicAudio_(event.data.data(), static_cast<int>(event.data.size()));
                break;
            case SecureServer::Kind::MicReset:
                if (onMicAudio_)
                    onMicAudio_(nullptr, 0);
                break;
            case SecureServer::Kind::Media:
                if (onMediaCommand_)
                    onMediaCommand_(event.data[0]);
                break;
            case SecureServer::Kind::MediaInfo:
                if (onMediaInfoRequest_)
                    onMediaInfoRequest_();
                break;
            case SecureServer::Kind::Video: {
                VideoProtocol::Request request;
                if (onVideoRequest_ && VideoProtocol::decode(event.data.data(), event.data.size(), request))
                    onVideoRequest_(event.session, event.name, request);
                break;
            }
            case SecureServer::Kind::Input: {
                InputProtocol::State state;
                if (onInput_ && InputProtocol::decode(event.data.data(), event.data.size(), state))
                    onInput_(event.session, event.name, state);
                break;
            }
            case SecureServer::Kind::Remote: {
                std::lock_guard<std::mutex> lock(controlsMutex_);
                if (controls_.size() < 32) controls_.push_back(event);
                else sessions_->applyControl(event, [](const RemoteControl::Request&) {
                    return "Desktop control queue is busy; retry after refreshing";
                });
                break;
            }
            }
        }
    }
}

void Network::sendAudio(const uint8_t* data, int len) {
    if (sessions_ && data && len > 0 && len <= 2032)
        sessions_->broadcast(1, data, size_t(len));
}
void Network::sendAudioPcm(const int16_t* data, int frames) {
    if (!sessions_ || !data || frames <= 0 || frames > 960)
        return;
    for (int offset = 0; offset < frames;) {
        const int count = (std::min)(240, frames - offset);
        sessions_->broadcast(9, reinterpret_cast<const uint8_t*>(data + offset * 2), size_t(count) * 4);
        offset += count;
    }
}
void Network::sendKeepalive() {
    if (sessions_)
        sessions_->broadcast(2, nullptr, 0);
}
void Network::sendPing() {
    if (sessions_)
        sessions_->ping();
}
void Network::sendMediaInfo(const std::string& json) {
    if (sessions_)
        sessions_->broadcast(5, reinterpret_cast<const uint8_t*>(json.data()), json.size());
}
void Network::sendSettings(int jitterMs, int frameSizeMs, uint16_t frameSamples, bool rawPcm) {
    if (!sessions_)
        return;
    uint8_t data[8]{};
    uint16_t jitter = uint16_t(jitterMs), frame = uint16_t(frameSizeMs);
    uint16_t samples = frameSamples ? frameSamples : uint16_t(frameSizeMs * 48);
    memcpy(data, &jitter, 2);
    memcpy(data + 2, &frame, 2);
    memcpy(data + 4, &samples, 2);
    data[6] = rawPcm ? 1 : 0;
    data[7] = isVoiceQosActive() ? 1 : 0;
    sessions_->broadcast(8, data, sizeof(data));
}
std::string Network::getClientAddress() const {
    std::string result;
    if (sessions_)
        for (const auto& p : sessions_->clients()) {
            if (!result.empty())
                result += ", ";
            result += p.address;
        }
    return result;
}
std::string Network::getClientNames() const {
    std::string result;
    if (sessions_)
        for (const auto& p : sessions_->clients()) {
            if (!result.empty())
                result += ", ";
            result += p.name;
        }
    return result;
}
double Network::getClientRtt() const {
    double result = 0;
    if (sessions_)
        for (const auto& p : sessions_->clients())
            result = (std::max)(result, p.rtt);
    return result;
}
void Network::approvePeer(const std::string& token) {
    if (sessions_)
        sessions_->approve(token, true);
}
void Network::rejectPeer(const std::string& token) {
    if (sessions_)
        sessions_->approve(token, false);
}
bool Network::revokePeer(const std::string& id) {
    bool saved = true;
    const auto persist = [&] {
        std::lock_guard<std::mutex> lock(peersMutex_);
        const auto found = approvedPeers_.find(id);
        if (found == approvedPeers_.end()) return;
        const auto previous = found->second;
        approvedPeers_.erase(found);
        saved = saveApprovedPeers();
        if (!saved) approvedPeers_[id] = previous;
    };
    if (sessions_)
        sessions_->revoke(id, persist);
    else
        persist();
    return saved;
}

bool Network::setPeerAdmin(const std::string& id, bool admin) {
    const auto persist = [&]() {
        std::lock_guard<std::mutex> lock(peersMutex_);
        auto found = approvedPeers_.find(id);
        if (found == approvedPeers_.end() || !SecurePairing::validStoredKey(found->second.pskHex)) return false;
        const bool previous = found->second.admin;
        found->second.admin = admin;
        if (saveApprovedPeers()) return true;
        found->second.admin = previous;
        return false;
    };
    return sessions_ ? sessions_->changePermissions(id, persist) : persist();
}

void Network::processControls(const std::function<std::string(const RemoteControl::Request&)>& apply) {
    std::deque<SecureServer::Event> requests;
    {
        std::lock_guard<std::mutex> lock(controlsMutex_);
        requests.swap(controls_);
    }
    for (const auto& event : requests)
        if (sessions_) sessions_->applyControl(event, apply);
}
