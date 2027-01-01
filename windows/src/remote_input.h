#pragma once
#include "input_protocol.h"
#include "window_stream.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Lets a client that is watching a window use the mouse in it, and presents a controller
// connected to that client as a virtual Xbox 360 controller (ViGEmBus driver).
class RemoteInput {
public:
    using Find = std::function<bool(uint64_t session, uint32_t stream, WindowStreamHost::Target& target)>;
    // Tells the client why something it did had no effect.
    using Notice = std::function<void(uint64_t session, uint32_t stream, const std::string& message)>;
    using Log = std::function<void(const std::string&)>;

    RemoteInput(Find find, Notice notice, Log log);
    ~RemoteInput();
    // Off until allowed. Taking it back releases everything that is held.
    void allow(bool allowed);
    bool allowed() const { return allowed_; }
    // As the JSON message a client understands.
    static std::string noticeJson(uint32_t stream, const std::string& message);

    // Never blocks; safe from the network receive thread.
    void receive(uint64_t session, const std::string& client, const InputProtocol::State& state);
    // The client disconnected: let go of everything it holds and unplug its controller at once.
    void end(uint64_t session);
    void stop();

private:
    class Session;
    class PadBus;
    struct Item {
        uint64_t session;
        std::string client;
        InputProtocol::State state;
    };
    void work();

    Find find_;
    Notice notice_;
    Log log_;
    std::atomic<bool> allowed_{false};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Item> queue_;
    std::vector<uint64_t> ended_;
    bool revoked_ = false; // switched off since the worker last looked
    std::atomic<bool> stopping_{false};
    std::unique_ptr<PadBus> bus_;                           // worker thread only, while a pad needs it
    std::map<uint64_t, std::unique_ptr<Session>> sessions_; // worker thread only
    std::thread worker_;
};
