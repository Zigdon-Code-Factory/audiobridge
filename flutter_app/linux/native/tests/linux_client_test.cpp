#include "audiobridge_linux.h"
#include "secure_server.h"
#include <opus.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;

namespace {
std::mutex eventMutex;
std::map<std::string, std::string> events;
void event(const char* method, const char* data) {
    std::lock_guard<std::mutex> lock(eventMutex);
    events[method] = data;
}
std::string lastEvent(const std::string& name) {
    std::lock_guard<std::mutex> lock(eventMutex);
    return events[name];
}
void clearEvents() {
    std::lock_guard<std::mutex> lock(eventMutex);
    events.clear();
}
template <typename Predicate>
void eventually(Predicate predicate, std::chrono::milliseconds timeout = 2500ms) {
    auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(10ms);
    assert(predicate());
}

class Server {
public:
    enum Decision { Hold, Deny, Allow };
    Server() : socket_(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0)),
        protocol(socket_, [this](const std::string& id) {
            auto it = keys_.find(id);
            return it == keys_.end() ? "" : it->second;
        }) {
        assert(socket_ >= 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        socklen_t length = sizeof(address);
        assert(getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        port = ntohs(address.sin_port);
        timeval timeout{0, 10000};
        setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        protocol.enableControls([](const std::string&, const std::string&) { return true; });
        protocol.controlState("{\"revision\":1}");
        decoder_ = opus_decoder_create(48000, 1, nullptr);
        assert(decoder_);
        worker_ = std::thread([this] { run(); });
    }
    ~Server() {
        running_ = false;
        worker_.join();
        protocol.close();
        close(socket_);
        opus_decoder_destroy(decoder_);
    }

    std::atomic<Decision> decision{Allow};
    std::atomic<int> pairRequests{0}, connected{0}, micFrames{0}, remoteCalls{0};
    std::atomic<int> micPeak{0};
    int port = 0;
private:
    int socket_;
    std::map<std::string, std::string> keys_;
public:
    SecureServer protocol;
private:
    std::atomic<bool> running_{true};
    std::thread worker_;
    OpusDecoder* decoder_ = nullptr;
    void run() {
        while (running_) {
            uint8_t data[4096]{};
            sockaddr_in address{};
            socklen_t size = sizeof(address);
            int n = recvfrom(socket_, data, sizeof(data), 0, reinterpret_cast<sockaddr*>(&address), &size);
            auto received = protocol.poll(n > 0 ? &address : nullptr, data, n > 0 ? n : 0);
            for (const auto& e : received) {
                switch (e.kind) {
                    case SecureServer::Kind::Pair:
                        if (!e.id.empty()) {
                            // Test approval is bound to the actual matching SAS
                            // from the two independently implemented endpoints.
                            assert(e.code == lastEvent("onPairPending"));
                            ++pairRequests;
                            if (decision != Hold) protocol.approve(e.id, decision == Allow);
                        }
                        break;
                    case SecureServer::Kind::Connected:
                        protocol.publish(e, [&] { keys_[e.id] = e.key; });
                        ++connected;
                        break;
                    case SecureServer::Kind::Mic: {
                        int16_t samples[960]{};
                        int frames = opus_decode(decoder_, e.data.data(), e.data.size(), samples, 960, 0);
                        assert(frames > 0);
                        int peak = 0;
                        for (int i = 0; i < frames; ++i)
                            peak = std::max(peak, std::abs(static_cast<int>(samples[i])));
                        micPeak = std::max(micPeak.load(), peak);
                        micFrames += frames;
                        break;
                    }
                    case SecureServer::Kind::Remote:
                        protocol.applyControl(e, [&](const RemoteControl::Request& r) {
                            assert(r.id == 27 && r.revision == 1 && r.command == 1 && r.value == 25);
                            ++remoteCalls;
                            return std::string();
                        });
                        break;
                    default: break;
                }
            }
        }
    }
};

std::string connect(Server& server, const std::string& id, const std::string& key = "") {
    ab_prepare_connect();
    char* raw = ab_connect("127.0.0.1", server.port, "Linux test client", id.c_str(), key.c_str());
    assert(raw);
    std::string result(raw);
    ab_free_string(raw);
    return result;
}

void sendSettings(Server& server, bool pcm) {
    const uint8_t settings[8]{10, 0, 5, 0, 240, 0, uint8_t(pcm), 0};
    server.protocol.broadcast(8, settings, sizeof(settings));
}

void testAudio(Server& server) {
    // Optional: run ONLY with a test audio server providing synthetic input.
    const char* error = nullptr;
    assert(ab_audio_apply(true, false, "auto", &error));
    assert(ab_get_audio_state().playing && !ab_get_audio_state().mic_requested);
    ab_player_set_volume(0.5f);
    assert(ab_get_audio_state().volume == 0.5f);
    ab_player_set_muted(true);
    assert(ab_get_audio_state().muted);
    ab_player_set_muted(false);

    int opusError = 0;
    auto* encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &opusError);
    assert(encoder && opusError == OPUS_OK);
    int16_t samples[480]{};
    for (size_t i = 0; i < 240; ++i)
        samples[i * 2] = samples[i * 2 + 1] = static_cast<int16_t>(2000 * std::sin(i * 0.1));
    for (bool pcm : {true, false}) {
        sendSettings(server, pcm);
        bool heard = false;
        for (int i = 0; i < 600; ++i) {
            if (pcm) server.protocol.broadcast(9, reinterpret_cast<uint8_t*>(samples), sizeof(samples));
            else {
                uint8_t encoded[1200]{};
                int n = opus_encode(encoder, samples, 240, encoded, sizeof(encoded));
                assert(n > 0);
                server.protocol.broadcast(1, encoded, n);
            }
            std::this_thread::sleep_for(5ms);
            heard |= ab_player_output_peak() > 0.005;

            assert(ab_player_latency_ms() <= 260);
        }
        assert(heard);
        assert(ab_output_latency_ms() > 0);
    }
    opus_encoder_destroy(encoder);

    // Start muted; confirm encrypted microphone frames actually arrive.
    ab_mic_set_muted(true);
    assert(!ab_audio_apply(true, true, "bluetooth", &error));
    assert(error && std::string(error) == "NO_BLUETOOTH_MIC");
    assert(ab_get_audio_state().playing && !ab_get_audio_state().mic_requested);
    assert(ab_audio_apply(true, true, "auto", &error));
    auto state = ab_get_audio_state();
    assert(state.playing && state.mic_capturing && state.mic_muted);
    eventually([&] { return server.micFrames.load() >= 4800; });
    assert(server.micPeak.load() < 5);
    // The fixture's default virtual mic loops back ONLY the virtual sink.
    // Confirm unmuted microphone returns actual synthesized samples.
    ab_mic_set_muted(false);
    ab_player_set_volume(1.0f);
    sendSettings(server, true);
    for (int i = 0; i < 250 && server.micPeak.load() < 100; ++i) {
        server.protocol.broadcast(9, reinterpret_cast<uint8_t*>(samples), sizeof(samples));
        std::this_thread::sleep_for(5ms);
    }
    assert(server.micPeak.load() >= 100);
    ab_mic_set_muted(true);
    std::this_thread::sleep_for(100ms);
    server.micPeak = 0;
    auto mutedAt = server.micFrames.load();
    eventually([&] { return server.micFrames.load() > mutedAt + 4800; });
    assert(server.micPeak.load() < 5);
    assert(ab_audio_apply(true, false, "auto", &error));
    std::this_thread::sleep_for(50ms);
    auto before = server.micFrames.load();
    std::this_thread::sleep_for(200ms);
    assert(!ab_get_audio_state().mic_requested && ab_get_audio_state().playing);
    assert(server.micFrames.load() == before);
    ab_audio_shutdown();
    assert(!ab_get_audio_state().playing && !ab_get_audio_state().mic_requested);
}
} // namespace

int main(int argc, char** argv) {
    assert(argc <= 2);
    const bool audio = argc == 2 && std::string(argv[1]) == "--audio";
    if (argc == 2) assert(audio);
    ab_set_event_handler(event);
    {
        Server server;
        // A UI cancellation before starting the connect worker must win.
        ab_prepare_connect();
        ab_cancel_connect();
        char* raw = ab_connect("127.0.0.1", server.port, "Linux test", "cancelled", "");
        assert(raw && std::string(raw) == "error|cancelled");
        ab_free_string(raw);

        server.decision = Server::Deny;
        auto rejected = connect(server, "denied");
        assert(rejected.find("rejected|") == 0 && !ab_is_connected() && !ab_is_dtls_active());

        server.decision = Server::Allow;
        clearEvents();
        auto paired = connect(server, "linux-client");
        assert(paired.rfind("accepted|v2:", 0) == 0 && paired.size() == 76);
        auto key = paired.substr(9);
        assert(ab_is_connected() && ab_is_dtls_active());
        eventually([&] { return server.connected == 1; });
        eventually([&] { return lastEvent("onSessionInfo").find("\"micAllowed\":true") != std::string::npos; });
        const std::string media = "{\"t\":\"Test track\",\"s\":1}";
        server.protocol.broadcast(5, reinterpret_cast<const uint8_t*>(media.data()), media.size());
        eventually([&] { return lastEvent("onMediaInfo") == media; });
        sendSettings(server, true);
        eventually([&] { return lastEvent("onStreamConfig").find("\"samples\":240") != std::string::npos; });

        const int16_t frames[480]{};
        for (int i = 0; i < 80; ++i)
            server.protocol.broadcast(9, reinterpret_cast<const uint8_t*>(frames), sizeof(frames));
        eventually([] { return ab_player_latency_ms() > 0; });
        assert(ab_player_latency_ms() <= 30.0 + 0.001);
        ab_send_ping();
        eventually([] { return ab_get_rtt() > 0; });
        assert(ab_send_desktop_control(27, 1, 1, 25));
        eventually([&] { return server.remoteCalls == 1 && !lastEvent("onDesktopResult").empty(); });

        if (audio) testAudio(server);
        ab_disconnect();
        eventually([&] { return server.protocol.count() == 0; });
        assert(!ab_is_connected() && !ab_is_dtls_active());
        const auto requests = server.pairRequests.load();
        assert(connect(server, "linux-client", key) == "accepted");
        assert(ab_is_dtls_active() && server.pairRequests == requests);
        server.protocol.revoke("linux-client");
        eventually([] { return !ab_is_connected() && lastEvent("onDisconnected") == "server_disconnect"; });
        ab_disconnect();

        clearEvents();
        server.decision = Server::Hold;
        std::thread attempt([&] { assert(connect(server, "cancel-pair") != "accepted"); });
        eventually([] { return !lastEvent("onPairPending").empty(); });
        auto start = std::chrono::steady_clock::now();
        ab_cancel_connect();
        attempt.join();
        assert(std::chrono::steady_clock::now() - start < 1500ms);
        ab_disconnect();
    }
    ab_set_event_handler(nullptr);
    std::cout << "Linux pairing, authenticated packet handling, reconnect, cancellation"
              << (audio ? ", playback and synthetic microphone" : "") << " passed\n";
}
