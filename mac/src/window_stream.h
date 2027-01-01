#pragma once
#include "video_protocol.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Streams a chosen macOS window (or a whole display) to each watching client:
// ScreenCaptureKit + Apple VideoToolbox hardware H.264.
// The source can be switched while a stream is running.
class WindowStreamHost {
public:
    // Returns false once the session has ended or may no longer watch.
    using Send = std::function<bool(uint64_t session, uint8_t type, const uint8_t* data, size_t length)>;
    using Log = std::function<void(const std::string&)>;

    struct Source {
        VideoProtocol::SourceKind kind = VideoProtocol::SourceKind::Window;
        uint32_t id = 0;
        std::string app, title;
        bool minimized = false;
        int width = 0, height = 0;
    };

    // What a session is watching right now: a window (CGWindowID), or a whole display (CGDirectDisplayID).
    struct Target {
        uint32_t stream = 0;
        uint32_t windowId = 0;  // CGWindowID (0 when watching a display)
        uint32_t displayId = 0; // CGDirectDisplayID (0 when watching a window)
        int32_t ownerPid = 0;   // pid_t of window owner
    };

    WindowStreamHost(Send send, Log log);
    ~WindowStreamHost();
    static bool supported();
    static std::vector<Source> sources();
    // Brings a window to the front, opening it if it is minimized.
    static void raise(uint32_t windowId, int32_t ownerPid);
    // The window list as bounded ASCII JSON packets.
    static std::vector<std::string> listJson(const std::vector<Source>& sources, uint32_t list);

    // Never blocks; safe from the network receive thread.
    void request(uint64_t session, const std::string& client, const VideoProtocol::Request& request);
    // Turning off stops any active streams at once and rejects new requests until turned back on.
    void allow(bool allowed);
    bool allowed() const { return allowed_.load(std::memory_order_acquire); }
    // Safe from any thread. False unless this very stream is being captured.
    bool target(uint64_t session, uint32_t stream, Target& target) const;
    void stop();

private:
    static constexpr size_t maxViewers = 2;
    class Viewer;
    struct Item {
        uint64_t session;
        std::string client;
        VideoProtocol::Request request;
    };
    void work();
    void handle(const Item& item);

    Send send_;
    Send viewerSend_;
    Log log_;
    std::atomic<bool> allowed_{true};
    struct Targets {
        std::mutex mutex;
        std::map<uint64_t, Target> bySession;
    };
    mutable Targets targets_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Item> queue_;
    bool stopping_ = false;
    bool revoked_ = false;
    std::map<uint64_t, std::unique_ptr<Viewer>> viewers_; // worker thread only
    // The newest stream each session started or stopped; older requests arrived late.
    std::map<uint64_t, uint32_t> newest_;
    uint32_t list_ = 0;
    std::thread worker_;
};
