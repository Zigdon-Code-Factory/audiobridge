// Runs the phone apps' shared connection code (common/client_connection.cpp, used by
// Android and iOS) against the production Windows server on ephemeral loopback ports,
// and against the shared PC session code (SecureServer) for a PC that goes silent.
#include "network.h"

#include "client_connection.h"
#include "client_protocol.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;

template <class Predicate> static void eventually(Predicate predicate, int seconds = 3, int line = __builtin_LINE()) {
    const auto deadline = Clock::now() + std::chrono::seconds(seconds);
    while (!predicate() && Clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!predicate()) std::fprintf(stderr, "The wait at line %d timed out\n", line);
    assert(predicate());
}

struct RecordingHost final : abclient::ClientConnection::Host {
    std::mutex mutex;
    std::vector<std::pair<std::string, std::string>> events;
    std::vector<std::string> audio;
    std::vector<abclient::StreamSettings> settings;
    std::atomic<int> receiveThreads{0}, micThreads{0};

    void onEvent(const char* method, const char* data) override {
        std::lock_guard<std::mutex> lock(mutex);
        events.emplace_back(method, data);
    }
    void onAudioPacket(const uint8_t* packet, int length) override {
        std::lock_guard<std::mutex> lock(mutex);
        audio.emplace_back(reinterpret_cast<const char*>(packet), size_t(length));
    }
    void onStreamSettings(const abclient::StreamSettings& value) override {
        std::lock_guard<std::mutex> lock(mutex);
        settings.push_back(value);
    }
    void onWorkerThreadStart(Worker worker) override {
        ++(worker == Worker::Receive ? receiveThreads : micThreads);
    }
    bool hasEvent(const std::string& method, const std::string& data) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& event : events)
            if (event.first == method && event.second == data) return true;
        return false;
    }
    bool hasEventContaining(const std::string& method, const std::string& fragment) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& event : events)
            if (event.first == method && event.second.find(fragment) != std::string::npos) return true;
        return false;
    }
    size_t count(const std::string& method) {
        std::lock_guard<std::mutex> lock(mutex);
        size_t n = 0;
        for (const auto& event : events) n += event.first == method;
        return n;
    }
    std::string first(const std::string& method) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& event : events)
            if (event.first == method) return event.second;
        return {};
    }
};

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    WSADATA wsa;
    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    Network server;
    std::atomic<int> disconnects{0};
    std::mutex serverMutex;
    std::string serverCode;
    std::vector<std::string> micPayloads;
    server.setCallbacks([](const std::string&) {}, [&] { ++disconnects; }, [](bool) {},
        [&](const uint8_t* data, int size) {
            if (!data && !size) return; // microphone reset
            std::lock_guard<std::mutex> lock(serverMutex);
            micPayloads.emplace_back(reinterpret_cast<const char*>(data), size_t(size));
        },
        [&](const std::string& token, const std::string&, const std::string& code) {
            if (token.empty()) return;
            { std::lock_guard<std::mutex> lock(serverMutex); serverCode = code; }
            server.approvePeer(token);
        });
    // Ephemeral ports avoid interacting with the user's running AudioBridge.
    assert(server.initialize("Client connection test", 0, 0));
    const int port = server.getStreamPort();
    const std::string id = "client-connection-test-" + std::to_string(Clock::now().time_since_epoch().count());

    RecordingHost host;
    abclient::ClientConnection client(host);

    // Input validation happens before any network traffic.
    assert(client.connect("not-an-ip", port, "Phone", id.c_str(), "") == "error|invalid_ip");
    assert(client.connect("127.0.0.1", port, "", id.c_str(), "") == "error|Invalid device identity");
    assert(!client.isConnected());

    // First connection pairs: the phone shows the same comparison code the PC approves.
    std::string result = client.connect("127.0.0.1", port, "Client test", id.c_str(), "");
    assert(result.rfind("accepted|", 0) == 0);
    const std::string key = result.substr(9);
    {
        std::lock_guard<std::mutex> lock(serverMutex);
        assert(!serverCode.empty() && host.first("onPairPending") == serverCode);
    }
    assert(client.isConnected() && client.isDtlsActive());
    eventually([&] { return server.isConnected(); });
    eventually([&] { return host.receiveThreads == 1 && host.micThreads == 1; });
    eventually([&] { return host.hasEvent("onSessionInfo", "{\"micAllowed\":true,\"clients\":1}"); });

    // Stream settings reach the audio layer and Dart.
    server.sendSettings(25, 10, 480, true);
    eventually([&] {
        std::lock_guard<std::mutex> lock(host.mutex);
        for (const auto& s : host.settings)
            if (s.jitterMs == 25 && s.frameMs == 10 && s.frameMsValid && s.frameSamples == 480 && s.rawPcm)
                return true;
        return false;
    });
    eventually([&] { return host.hasEvent("onStreamConfig", "{\"jitter\":25,\"samples\":480,\"pcm\":true}"); });
    assert(host.hasEvent("onSettingsUpdate", "25") && host.hasEvent("onFrameSizeUpdate", "10"));

    // PC audio arrives as complete packets for the player.
    const int16_t pcm[8] = {11, -22, 33, -44, 555, -666, 7777, -8888};
    server.sendAudioPcm(pcm, 4);
    eventually([&] { std::lock_guard<std::mutex> lock(host.mutex); return !host.audio.empty(); });
    {
        std::lock_guard<std::mutex> lock(host.mutex);
        const auto& packet = host.audio.front();
        abclient::PacketHeader header;
        assert(abclient::readHeader(reinterpret_cast<const uint8_t*>(packet.data()), packet.size(), header));
        assert(header.type == abclient::PACKET_AUDIO_PCM && header.payloadLength == sizeof(pcm));
        assert(packet.size() == abclient::HEADER_SIZE + sizeof(pcm));
        assert(std::memcmp(packet.data() + abclient::HEADER_SIZE, pcm, sizeof(pcm)) == 0);
    }

    server.sendMediaInfo("{\"title\":\"Song\"}");
    eventually([&] { return host.hasEvent("onMediaInfo", "{\"title\":\"Song\"}"); });

    // Desktop controls: state snapshots arrive, and a request the server decodes gets a
    // result (a new pairing is read-only, so the server refuses the change).
    server.sendControlState("{\"revision\":1,\"jitter\":10}");
    eventually([&] { return host.hasEventContaining("onDesktopState", "\"admin\":false"); });
    assert(client.sendDesktopControl(7, 1, 1, 20));
    eventually([&] { return host.hasEventContaining("onDesktopResult", "Read only"); });

    // Ping in both directions.
    client.sendPing();
    eventually([&] { return client.rttMs() > 0.0; });
    server.sendPing();
    eventually([&] { return server.getClientRtt() > 0.0; });
    client.sendKeepalive();

    // Microphone packets queue from a real-time thread and reach the PC.
    uint8_t mic[abclient::HEADER_SIZE + 1];
    abclient::writeHeader(mic, abclient::PACKET_MIC_AUDIO, 0, 0, 1);
    mic[abclient::HEADER_SIZE] = 42;
    eventually([&] {
        client.enqueueMic(mic, sizeof(mic)); // may drop a packet instead of waiting for its lock
        std::lock_guard<std::mutex> lock(serverMutex);
        return !micPayloads.empty() && micPayloads.front() == std::string(1, char(42));
    });

    // A local disconnect tells the PC immediately.
    const int before = disconnects;
    client.disconnect();
    assert(!client.isConnected() && !client.isDtlsActive());
    eventually([&] { return !server.isConnected() && disconnects > before; });

    // A wrong stored key never connects.
    std::string wrongKey = key;
    wrongKey.back() = wrongKey.back() == '0' ? '1' : '0';
    result = client.connect("127.0.0.1", port, "Client test", id.c_str(), wrongKey.c_str());
    assert(result.rfind("accepted", 0) != 0 && !client.isConnected());
    assert(!server.isConnected());

    // Lifecycle generation ordering: a stale connect never establishes a session,
    // and a stale disconnect never tears down a newer active connection.
    {
        const uint64_t staleConnectGen = client.beginLifecycleOp();
        const uint64_t newerGen = client.beginLifecycleOp();
        assert(staleConnectGen < newerGen);
        assert(client.connectWithGeneration("127.0.0.1", port, "Client test", id.c_str(), key.c_str(),
                                            staleConnectGen) == "timeout");
        assert(!client.isConnected());

        const uint64_t staleDisconnectGen = client.beginLifecycleOp();
        const uint64_t liveConnectGen = client.beginLifecycleOp();
        assert(client.connectWithGeneration("127.0.0.1", port, "Client test", id.c_str(), key.c_str(),
                                            liveConnectGen) == "accepted");
        assert(client.isConnected());
        client.disconnectWithGeneration(staleDisconnectGen);
        assert(client.isConnected());
        client.disconnectWithGeneration(client.beginLifecycleOp());
        assert(!client.isConnected());
        eventually([&] { return !server.isConnected(); });
    }

    // The stored key reconnects without pairing again.
    const size_t pairPrompts = host.count("onPairPending");
    assert(client.connect("127.0.0.1", port, "Client test", id.c_str(), key.c_str()) == "accepted");
    assert(host.count("onPairPending") == pairPrompts);
    eventually([&] { return server.isConnected(); });

    // Revoking the pairing on the PC disconnects the phone.
    assert(server.revokePeer(id));
    eventually([&] { return host.hasEvent("onDisconnected", "server_disconnect"); });
    eventually([&] { return !client.isConnected(); });
    client.disconnect();

    // A PC that shuts down sends a DTLS close_notify; the phone reports the closed
    // session (or, if that datagram were lost, the receive timeout).
    const std::string id2 = id + "-shutdown";
    assert(client.connect("127.0.0.1", port, "Client test", id2.c_str(), "").rfind("accepted|", 0) == 0);
    eventually([&] { return server.isConnected(); });
    server.shutdown();
    eventually([&] {
        return host.hasEvent("onDisconnected", "dtls_error") || host.hasEvent("onDisconnected", "timeout");
    }, 8);
    assert(!client.isConnected());
    client.disconnect();

    // A PC that stops answering without closing anything (crash, Wi-Fi loss) is
    // detected by the receive loop's 5 s timeout. The shared session code serves
    // the connection until the test stops polling it.
    {
        SOCKET socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        assert(socket != INVALID_SOCKET);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        int addressLength = sizeof(address);
        assert(getsockname(socket, reinterpret_cast<sockaddr*>(&address), &addressLength) == 0);
        DWORD timeout = 20;
        assert(setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0);
        {
            SecureServer pc(socket, [](const std::string&) { return std::string(); });
            std::atomic<bool> serving{true};
            std::thread loop([&] {
                uint8_t buffer[4096];
                while (serving) {
                    sockaddr_in from{};
                    int fromLength = sizeof(from);
                    const int n = recvfrom(socket, reinterpret_cast<char*>(buffer), sizeof(buffer), 0,
                                           reinterpret_cast<sockaddr*>(&from), &fromLength);
                    for (const auto& event : pc.poll(n > 0 ? &from : nullptr, buffer, n > 0 ? size_t(n) : 0))
                        if (event.kind == SecureServer::Kind::Pair) pc.approve(event.id, true);
                }
            });
            const std::string id3 = id + "-silent";
            assert(client.connect("127.0.0.1", ntohs(address.sin_port), "Client test", id3.c_str(), "")
                       .rfind("accepted|", 0) == 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(700)); // at least one PC keepalive
            assert(client.isConnected());
            serving = false;
            loop.join();
            eventually([&] { return host.hasEvent("onDisconnected", "timeout"); }, 8);
            assert(!client.isConnected());
            client.disconnect();
        }
        closesocket(socket);
    }

    {
        Network cleanup;
        assert(cleanup.initialize("Client connection cleanup", 0, 0));
        assert(cleanup.revokePeer(id2));
        const auto peers = cleanup.getApprovedPeers();
        assert(peers.count(id) == 0 && peers.count(id2) == 0);
        cleanup.shutdown();
    }
    WSACleanup();
    std::puts("client_connection_test passed");
    return 0;
}
