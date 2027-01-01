// Linux transport adapted from Android native_audio.cpp ConnectionManager.
// Uses the same common SecurePairing and DtlsSession implementations.
class ConnectionManager {
public:
    ConnectionManager() = default;

    ~ConnectionManager() {
        disconnect();
    }

    // Blocking connect runs on the platform worker, with bounded network deadlines.
    std::string connect(const char* serverIp, int serverPort, const char* deviceName,
                        const char* deviceId, const char* pskHex) {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        disconnectLocked();
        if (cancelled_) return "error|cancelled";
        if (serverPort < 1 || serverPort > 65535) return "error|invalid_port";
        const std::string name(deviceName), id(deviceId);
        if (!SecurePairing::validField(name, 128) || !SecurePairing::validField(id, 128))
            return "error|Invalid device identity";
        SecurePairing exchange;
        if (!exchange.generate()) return "error|Key generation failed";
        socket_ = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
        if (socket_ < 0) return "error|socket_failed";
        auto fail = [&](const std::string& reason) {
            dtlsSession_.reset();
            dtlsActive_ = false;
            close(socket_);
            socket_ = -1;
            return reason;
        };
        serverAddr_ = {};
        serverAddr_.sin_family = AF_INET;
        serverAddr_.sin_port = htons(serverPort);
        if (inet_pton(AF_INET, serverIp, &serverAddr_.sin_addr) != 1) return fail("error|invalid_ip");
        // Room for a video keyframe burst while the receive thread is busy.
        int sockBufBytes = 1048576, tos = 0xB8;
        setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, &sockBufBytes, sizeof(sockBufBytes));
        setsockopt(socket_, SOL_SOCKET, SO_SNDBUF, &sockBufBytes, sizeof(sockBufBytes));
        setsockopt(socket_, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
        timeval tv{0, 100000};
        setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(socket_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        auto sendText = [&](const std::string& msg) {
            sendto(socket_, msg.data(), msg.size(), 0, (sockaddr*)&serverAddr_, sizeof(serverAddr_));
        };
        auto receive = [&](uint8_t* data, size_t size) {
            sockaddr_in from{};
            socklen_t fromLen = sizeof(from);
            int n = recvfrom(socket_, data, size, 0, (sockaddr*)&from, &fromLen);
            return n > 0 && from.sin_addr.s_addr == serverAddr_.sin_addr.s_addr &&
                from.sin_port == serverAddr_.sin_port ? n : 0;
        };
        std::string key = SecurePairing::validStoredKey(pskHex) ? pskHex : "";
        const std::string hello = "AB_CONNECT2|" + name + "|" + id + "|" +
            SecurePairing::commitment(name, id, exchange.publicKey()) + "|" + (key.empty() ? "pair" : "resume");
        sendText(hello);
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        auto retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        std::string serverPublic, newKey;
        bool accepted = false;
        uint8_t packet[4096];
        while (!cancelled_ && std::chrono::steady_clock::now() < deadline) {
            int n = receive(packet, sizeof(packet));
            if (n > 0) {
                const std::string msg(reinterpret_cast<char*>(packet), n);
                if (msg.rfind("AB_REJECT|", 0) == 0) return fail("rejected|" + msg.substr(10));
                if (msg.rfind("AB_KEY2|", 0) == 0) {
                    const auto pub = msg.substr(8);
                    // Never allow a challenge to change after the public key reveal.
                    if (!serverPublic.empty() && serverPublic != pub) return fail("error|Pairing key changed");
                    if (serverPublic.empty()) {
                        std::string code;
                        if (!exchange.derive(pub, name, id, false, newKey, code)) return fail("error|Invalid pairing key");
                        serverPublic = pub;
                        key = newKey;
                        if (cancelled_) return fail("error|cancelled");
                        notifyDart("onPairPending", code.c_str());
                        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(35);
                    }
                    sendText("AB_KEY2|" + exchange.publicKey());
                } else if (msg == "AB_ACCEPT2") {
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
        if (cancelled_) return fail("error|cancelled");
        if (!accepted) return fail("timeout");
        dtlsSession_ = std::make_unique<DtlsSession>();
        if (!dtlsSession_->initClient(socket_, serverAddr_, id, DtlsSession::hexToBytes(key.substr(3))))
            return fail("dtls_failed");
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool ready = false;
        retry = std::chrono::steady_clock::now();
        while (!cancelled_ && std::chrono::steady_clock::now() < deadline) {
            if (!dtlsSession_->isEstablished()) {
                int ret = dtlsSession_->continueHandshake();
                if (ret != 0 && ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE)
                    return fail("dtls_failed");
            } else {
                if (std::chrono::steady_clock::now() >= retry) {
                    if (dtlsSession_->send(reinterpret_cast<const uint8_t*>("AB_READY2"), 9) != 9) return fail("dtls_failed");
                    retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
                }
                uint8_t plain[4096];
                int n = dtlsSession_->recv(plain, sizeof(plain));
                if (n == 9 && memcmp(plain, "AB_READY2", 9) == 0) { ready = true; break; }
                if (n < 0) return fail("dtls_failed");
            }
            int n = receive(packet, sizeof(packet));
            if (n > 0 && packet[0] >= 20 && packet[0] <= 25) dtlsSession_->pushReceivedData(packet, n);
        }
        if (cancelled_) return fail("error|cancelled");
        if (!ready) return fail("dtls_failed");
        dtlsActive_ = true;
        streamStartUs_ = nowUs();
        lastServerPacket_ = std::chrono::steady_clock::now();
        pingTimestamp_ = 0;
        micAllowed_ = true;
        rttMs_ = 0;
        sequence_ = 0;
        connected_ = true;
        micThread_ = std::thread(&ConnectionManager::micSendLoop, this);
        recvThread_ = std::thread(&ConnectionManager::recvLoop, this);
        return newKey.empty() ? "accepted" : "accepted|" + newKey;
    }

    void enqueueMic(const uint8_t* data, size_t len) {
        if (!connected_ || !micAllowed_ || len > 1500) return;
        // The real-time callback must never wait for encryption or a network send.
        std::unique_lock<std::mutex> lock(micMutex_, std::try_to_lock);
        if (!lock || !connected_ || !micAllowed_ || micCount_ == 8) return;
        auto& packet = micPackets_[(micHead_ + micCount_) % 8];
        memcpy(packet.data, data, len);
        packet.len = len;
        ++micCount_;
        micCv_.notify_one();
    }

    // Discard queued microphone data on mute or stop; also synchronize with
    // the sender so no stale packet is sent after the operation returns.
    void clearMic() {
        std::lock_guard<std::mutex> lock(micMutex_);
        micCount_ = 0;
        micHead_ = 0;
    }

    bool micAllowed() const { return micAllowed_.load(); }
    void disconnectPrevious() {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        disconnectLocked();
    }

    void prepareConnect() { cancelled_ = false; }
    void cancelConnect() { cancelled_ = true; }

    void disconnect() {
        cancelConnect();
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        disconnectLocked();
    }

private:
    void disconnectLocked() {
        const bool wasConnected = connected_.exchange(false);
        const bool hasResources = wasConnected || recvThread_.joinable() || (socket_ >= 0) || (dtlsSession_ != nullptr);
        if (!hasResources) return;

        LOGI("[CONN] Disconnecting (wasConnected=%d)...", wasConnected ? 1 : 0);

        // Send disconnect control if session was still active
        if (wasConnected && socket_ >= 0) {
            uint8_t packet[17];
            writeHeader(packet, PACKET_CONTROL, 1);
            packet[16] = CTRL_DISCONNECT;
            sendPacket(packet, 17);
        }

        micCv_.notify_all();
        if (micThread_.joinable()) micThread_.join();
        {
            std::lock_guard<std::mutex> lock(micMutex_);
            micCount_ = 0;
            micHead_ = 0;
        }

        if (recvThread_.joinable()) {
            recvThread_.join();
        }

        {
            std::lock_guard<std::mutex> lock(dtlsMutex_);
            dtlsActive_ = false;
            dtlsSession_.reset();
        }

        if (socket_ >= 0) {
            close(socket_);
            socket_ = -1;
        }

        LOGI("[CONN] Disconnected");
    }

public:
    void sendControl(uint8_t cmd) {
        if (!connected_) return;
        uint8_t packet[17];
        writeHeader(packet, PACKET_CONTROL, 1);
        packet[16] = cmd;
        sendPacket(packet, 17);
    }
    bool sendDesktopControl(uint32_t request, uint32_t revision, uint32_t command, int32_t value) {
        if (!connected_) return false;
        uint8_t packet[32]{};
        writeHeader(packet, 0x0b, 16);
        const uint32_t fields[] = {request, revision, command, static_cast<uint32_t>(value)};
        for (size_t field = 0; field < 4; ++field)
            for (size_t byte = 0; byte < 4; ++byte)
                packet[16 + field * 4 + byte] = uint8_t(fields[field] >> (byte * 8));
        return sendPacket(packet, sizeof(packet));
    }

    bool sendVideoRequest(const VideoProtocol::Request& request) {
        if (!connected_) return false;
        uint8_t packet[16 + VideoProtocol::requestSize]{};
        writeHeader(packet, VideoProtocol::controlType,
                    static_cast<uint16_t>(VideoProtocol::requestSize));
        VideoProtocol::encode(request, packet + 16);
        return sendPacket(packet, sizeof(packet));
    }

    bool sendInput(InputProtocol::Sender& input) {
        uint8_t packet[16 + InputProtocol::packetSize]{};
        writeHeader(packet, InputProtocol::packetType,
                    static_cast<uint16_t>(InputProtocol::packetSize));
        input.take(packet + 16);
        return connected_ && sendPacket(packet, sizeof(packet));
    }

    void sendKeepalive() {
        if (!connected_) return;
        uint8_t packet[16];
        writeHeader(packet, PACKET_KEEPALIVE, 0);
        sendPacket(packet, 16);
    }

    void sendPing() {
        if (!connected_) return;
        uint8_t packet[16];
        writeHeader(packet, PACKET_PING, 0);
        uint64_t timestamp;
        memcpy(&timestamp, packet + 6, 8);
        pingTimestamp_ = timestamp;
        sendPacket(packet, 16);
    }

    double getRtt() const { return rttMs_.load(); }
    bool isConnected() const { return connected_.load(); }
    bool isDtlsActive() const { return connected_ && dtlsActive_; }

private:
    static uint64_t nowUs() {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void writeHeader(uint8_t* buf, uint8_t type, uint16_t payloadLen) {
        uint64_t timestamp = nowUs() - streamStartUs_.load();
        buf[0] = 0x01;
        buf[1] = type;
        uint32_t seq = sequence_++;
        memcpy(buf + 2, &seq, 4);
        memcpy(buf + 6, &timestamp, 8);
        memcpy(buf + 14, &payloadLen, 2);
    }

    bool sendPacket(const uint8_t* data, size_t len) {
        std::lock_guard<std::mutex> lock(dtlsMutex_);
        return dtlsActive_ && dtlsSession_ &&
            dtlsSession_->send(data, len) == static_cast<int>(len);
    }

    void micSendLoop() {
        while (connected_) {
            MicPacket packet;
            {
                std::unique_lock<std::mutex> lock(micMutex_);
                micCv_.wait_for(lock, std::chrono::milliseconds(100), [this] { return !connected_ || micCount_ > 0; });
                if (!connected_) break;
                if (micCount_ == 0) continue;
                packet = micPackets_[micHead_];
                micHead_ = (micHead_ + 1) % 8;
                --micCount_;
                if (connected_ && micAllowed_) sendPacket(packet.data, packet.len);
            }
        }
    }

    void notifyDart(const char* method, const char* data) {
        emitEvent(method, data);
    }

    void recvLoop() {
        LOGI("[RECV] Thread started");
        auto nextKeepalive = std::chrono::steady_clock::now();
        char buf[4096];
        struct sockaddr_in fromAddr;
        socklen_t fromLen;

        while (connected_) {
            if (std::chrono::steady_clock::now() >= nextKeepalive) {
                sendKeepalive();
                nextKeepalive = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            }
            // Unauthenticated traffic must not keep a dead session alive.
            if (std::chrono::steady_clock::now() - lastServerPacket_ > std::chrono::seconds(5)) {
                if (connected_.exchange(false)) notifyDart("onDisconnected", "timeout");
                break;
            }
            fromLen = sizeof(fromAddr);
            int received = recvfrom(socket_, buf, sizeof(buf), 0,
                                     (struct sockaddr*)&fromAddr, &fromLen);

            if (!connected_) break;
            if (received <= 0) {
                // Check timeout
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - lastServerPacket_).count();
                if (elapsed > 5000) {
                    LOGI("[RECV] Server timeout (%lldms)", (long long)elapsed);
                    if (connected_.exchange(false)) notifyDart("onDisconnected", "timeout");
                    break;
                }
                continue;
            }

            if (fromAddr.sin_addr.s_addr != serverAddr_.sin_addr.s_addr ||
                fromAddr.sin_port != serverAddr_.sin_port) continue;
            uint8_t firstByte = (uint8_t)buf[0];

            // DTLS record
            if (dtlsActive_ && dtlsSession_ && firstByte >= 20 && firstByte <= 25) {
                {
                    std::lock_guard<std::mutex> lock(dtlsMutex_);
                    dtlsSession_->pushReceivedData((const uint8_t*)buf, received);
                }

                uint8_t plainBuf[2048];
                int n;
                {
                    std::lock_guard<std::mutex> lock(dtlsMutex_);
                    n = dtlsSession_->recv(plainBuf, sizeof(plainBuf));
                }

                if (!connected_) break;
                if (n > 0) {
                    lastServerPacket_ = std::chrono::steady_clock::now();
                    processPacket(plainBuf, n);
                } else if (n < 0 && n != MBEDTLS_ERR_SSL_WANT_READ) {
                    LOGE("[RECV] DTLS recv error: -0x%04x", -n);
                    if (connected_.exchange(false)) notifyDart("onDisconnected", "dtls_error");
                    break;
                }
            }
        }
        micCv_.notify_all();
        LOGI("[RECV] Thread exiting");
    }

    void processPacket(const uint8_t* data, int len) {
        if (len < 16 || data[0] != 1) return;
        uint16_t declaredLen;
        memcpy(&declaredLen, data + 14, 2);
        if (len != 16 + declaredLen) return;

        uint8_t type = data[1];

        switch (type) {
            case PACKET_AUDIO:
            case PACKET_AUDIO_PCM:
                // Feed Opus or zero-lookahead Raw PCM packet to player
                ab_player_feed(data, len);
                break;

            case PACKET_KEEPALIVE:
                // Just alive check — lastServerPacket_ already updated
                break;

            case PACKET_CONTROL:
                if (len >= 17) {
                    uint8_t cmd = data[16];
                    if (cmd == CTRL_DISCONNECT) {
                        LOGI("[RECV] Server sent disconnect");
                        if (connected_.exchange(false)) notifyDart("onDisconnected", "server_disconnect");
                    }
                }
                break;

            case 0x0a: // Encrypted multi-stream status: mic ownership, phone count.
                if (len == 18) {
                    micAllowed_ = data[16] != 0;
                    if (!micAllowed_) clearMic();
                    const std::string status = std::string("{\"micAllowed\":") +
                        (data[16] ? "true" : "false") + ",\"clients\":" + std::to_string(data[17]) + "}";
                    notifyDart("onSessionInfo", status.c_str());
                }
                break;

            case 0x0b:
            case 0x0c: {
                uint16_t payloadLen;
                memcpy(&payloadLen, data + 14, 2);
                if (payloadLen > 0 && payloadLen <= 2032 && len == 16 + payloadLen) {
                    const std::string json(reinterpret_cast<const char*>(data + 16), payloadLen);
                    if (json.find('\0') == std::string::npos)
                        notifyDart(data[1] == 0x0b ? "onDesktopState" : "onDesktopResult", json.c_str());
                }
                break;
            }
            case VideoProtocol::controlType: {
                if (declaredLen > 0) {
                    const std::string json(reinterpret_cast<const char*>(data + 16), declaredLen);
                    if (json.find('\0') == std::string::npos)
                        notifyDart("onVideoState", json.c_str());
                }
                break;
            }
            case VideoProtocol::dataType:
                onVideoFragment(data + 16, declaredLen);
                break;
            case PACKET_MEDIA_INFO: {
                uint16_t payloadLen;
                memcpy(&payloadLen, data + 14, 2);
                if (len >= 16 + payloadLen) {
                    std::string json((const char*)data + 16, payloadLen);
                    notifyDart("onMediaInfo", json.c_str());
                }
                break;
            }

            case PACKET_PING: {
                // Respond with pong
                uint8_t pong[16];
                writeHeader(pong, PACKET_PONG, 0);
                memcpy(pong + 6, data + 6, 8); // echo timestamp
                sendPacket(pong, 16);
                break;
            }

            case PACKET_PONG: {
                if (len != 16) break;
                uint64_t timestamp;
                memcpy(&timestamp, data + 6, 8);
                if (auto expected = pingTimestamp_.load(); expected != 0 && expected == timestamp &&
                    pingTimestamp_.compare_exchange_strong(expected, 0)) {
                    double rtt = (nowUs() - streamStartUs_.load() - timestamp) / 1000.0;
                    double prev = rttMs_.load();
                    rttMs_.store(prev == 0.0 ? rtt : (prev * 0.7 + rtt * 0.3));
                }
                break;
            }

            case PACKET_SETTINGS: {
                if (len >= 18) {
                    uint16_t jitterMs = 10;
                    memcpy(&jitterMs, data + 16, 2);
                    uint16_t frameMs = 5;
                    if (len >= 20) {
                        memcpy(&frameMs, data + 18, 2);
                        if (frameMs == 2 || frameMs == 5 || frameMs == 10 || frameMs == 20) {
                            g_frameSizeMs.store((int)frameMs);
                            notifyDart("onFrameSizeUpdate", std::to_string(frameMs).c_str());
                        } else frameMs = 5;
                    }
                    uint16_t frameSamples = (frameMs == 2) ? 120 : (uint16_t)(frameMs * 48);
                    bool isPcm = false;
                    if (len >= 24) {
                        uint16_t wireSamples = 0;
                        memcpy(&wireSamples, data + 20, 2);
                        if (wireSamples >= 48 && wireSamples <= 960) {
                            frameSamples = wireSamples;
                        }
                        isPcm = (data[22] != 0);
                    }

                    LOGI("[RECV] Settings: jitter=%u ms, frame=%u (%u samples = %.2f ms), codec=%s",
                         jitterMs, frameMs, frameSamples, frameSamples * 1000.0 / SAMPLE_RATE,
                         isPcm ? "PCM" : "Opus");

                    setJitterBufferMs(jitterMs);
                    notifyDart("onSettingsUpdate", std::to_string(jitterMs).c_str());

                    char cfgJson[128];
                    snprintf(cfgJson, sizeof(cfgJson),
                             "{\"jitter\":%u,\"samples\":%u,\"pcm\":%s}",
                             (unsigned)jitterMs, (unsigned)frameSamples, isPcm ? "true" : "false");
                    notifyDart("onStreamConfig", cfgJson);
                }
                break;
            }
        }
    }

    std::recursive_mutex lifecycleMutex_;
    std::atomic<bool> cancelled_{false};
    struct MicPacket { uint8_t data[1500]; size_t len = 0; };
    MicPacket micPackets_[8];
    size_t micHead_ = 0, micCount_ = 0;
    std::mutex micMutex_;
    std::condition_variable micCv_;
    std::thread micThread_;
    int socket_ = -1;
    struct sockaddr_in serverAddr_{};
    std::unique_ptr<DtlsSession> dtlsSession_;
    std::mutex dtlsMutex_;
    std::atomic<bool> dtlsActive_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> micAllowed_{true};
    std::thread recvThread_;
    std::atomic<uint64_t> streamStartUs_{0};
    std::chrono::steady_clock::time_point lastServerPacket_;
    std::atomic<uint64_t> pingTimestamp_{0};
    std::atomic<double> rttMs_{0.0};
    std::atomic<uint32_t> sequence_{0};
};
