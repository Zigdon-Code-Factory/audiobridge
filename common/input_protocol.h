#pragma once
// Mouse and game controller input from a client watching a PC window (client -> server only),
// carried in ordinary AudioBridge packets inside the DTLS session.
//
// Packets can be lost, so each one is complete: movement and scrolling are running totals
// since the stream started, and the newest button changes are repeated in every packet.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace InputProtocol {

constexpr uint8_t packetType = 0x0f;
constexpr size_t packetSize = 52;

enum class Button : uint8_t { Left = 0, Right = 1, Middle = 2 };
constexpr size_t buttonCount = 3;
// Quick taps produce a few changes per packet at most; more can only follow long packet loss.
constexpr size_t history = 8;

struct Pad { // the layout of XINPUT_GAMEPAD
    uint16_t buttons = 0;
    uint8_t leftTrigger = 0, rightTrigger = 0;
    int16_t leftX = 0, leftY = 0, rightX = 0, rightY = 0;
    bool operator==(const Pad& o) const {
        return buttons == o.buttons && leftTrigger == o.leftTrigger && rightTrigger == o.rightTrigger &&
               leftX == o.leftX && leftY == o.leftY && rightX == o.rightX && rightY == o.rightY;
    }
    bool operator!=(const Pad& o) const { return !(*this == o); }
};

struct State {
    uint32_t stream = 0;   // the video stream this belongs to; input without one is ignored
    uint32_t sequence = 0; // increases with every packet of a stream
    int32_t x = 0, y = 0;           // total movement in PC pixels
    int32_t wheelX = 0, wheelY = 0; // total scrolling, 120 per wheel notch; right and up positive
    uint32_t changes = 0;           // total button changes
    // The last changes: change number n is in slot n % history as button << 1 | down.
    std::array<uint8_t, history> recent{};
    bool hasPad = false;
    Pad pad;
};

namespace detail {
inline void put(uint8_t*& out, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) *out++ = uint8_t(v >> (8 * i));
}
inline uint32_t take(const uint8_t*& in, int bytes) {
    uint32_t v = 0;
    for (int i = 0; i < bytes; ++i) v |= uint32_t(*in++) << (8 * i);
    return v;
}
}

// Little endian, in the order of the fields: stream(4) sequence(4) x(4) y(4) wheelX(4) wheelY(4)
// changes(4) recent(8) flags(1, bit 0: has pad) reserved(3) pad(12).
inline void encode(const State& s, uint8_t* out) {
    using detail::put;
    for (const uint32_t v : {s.stream, s.sequence, uint32_t(s.x), uint32_t(s.y), uint32_t(s.wheelX),
                             uint32_t(s.wheelY), s.changes}) put(out, v, 4);
    for (const uint8_t change : s.recent) put(out, change, 1);
    put(out, s.hasPad ? 1 : 0, 4);
    put(out, s.pad.buttons, 2);
    put(out, s.pad.leftTrigger, 1);
    put(out, s.pad.rightTrigger, 1);
    for (const int16_t v : {s.pad.leftX, s.pad.leftY, s.pad.rightX, s.pad.rightY}) put(out, uint16_t(v), 2);
}
inline bool decode(const uint8_t* in, size_t size, State& s) {
    using detail::take;
    if (size != packetSize) return false;
    s.stream = take(in, 4);
    s.sequence = take(in, 4);
    for (int32_t* v : {&s.x, &s.y, &s.wheelX, &s.wheelY}) *v = int32_t(take(in, 4));
    s.changes = take(in, 4);
    for (uint8_t& change : s.recent)
        if ((change = uint8_t(take(in, 1))) >= buttonCount * 2) return false;
    s.hasPad = (take(in, 4) & 1) != 0;
    s.pad.buttons = uint16_t(take(in, 2));
    s.pad.leftTrigger = uint8_t(take(in, 1));
    s.pad.rightTrigger = uint8_t(take(in, 1));
    for (int16_t* v : {&s.pad.leftX, &s.pad.leftY, &s.pad.rightX, &s.pad.rightY}) *v = int16_t(take(in, 2));
    return s.stream != 0;
}

// The client's side: collects input and decides when to send it. Not thread-safe.
class Sender {
public:
    using Clock = std::chrono::steady_clock;
    // Call for every new video stream; a held button does not carry over.
    void begin(uint32_t stream) {
        const State old = state_;
        state_ = {};
        state_.stream = stream;
        state_.hasPad = old.hasPad;
        state_.pad = old.pad;
        held_ = 0;
        changed_ = stream && state_.hasPad ? Clock::now() : Clock::time_point{};
    }
    void move(int dx, int dy) {
        state_.x = int32_t(uint32_t(state_.x) + uint32_t(dx));
        state_.y = int32_t(uint32_t(state_.y) + uint32_t(dy));
        changed_ = Clock::now();
    }
    void scroll(int dx, int dy) {
        state_.wheelX = int32_t(uint32_t(state_.wheelX) + uint32_t(dx));
        state_.wheelY = int32_t(uint32_t(state_.wheelY) + uint32_t(dy));
        changed_ = Clock::now();
    }
    void button(Button button, bool down) {
        const unsigned bit = 1u << unsigned(button);
        if (down == ((held_ & bit) != 0)) return;
        held_ ^= bit;
        state_.recent[state_.changes++ % history] = uint8_t(unsigned(button) << 1 | (down ? 1 : 0));
        changed_ = Clock::now();
    }
    void pad(bool connected, const Pad& pad) {
        state_.hasPad = connected;
        state_.pad = connected ? pad : Pad{};
        changed_ = Clock::now();
    }
    // The next packet, which the caller must send.
    void take(uint8_t* out) {
        ++state_.sequence;
        encode(state_, out);
        sent_ = Clock::now();
    }
    // Whether to send without news: repeats replace lost packets, and the server lets go of
    // buttons and sticks when it hears nothing.
    bool due(Clock::time_point now) const {
        using std::chrono::milliseconds;
        if (!state_.stream) return false;
        const auto age = now - sent_;
        return (now - changed_ < milliseconds(300) && age >= milliseconds(30)) ||
               ((held_ || state_.hasPad) && age >= milliseconds(100));
    }
    uint32_t stream() const { return state_.stream; }

private:
    State state_;
    unsigned held_ = 0;
    Clock::time_point changed_{}, sent_{};
};

// The server's side: what is new in each packet. Not thread-safe.
class Receiver {
public:
    struct Update {
        bool restarted = false; // a new stream: release what the old one held
        int dx = 0, dy = 0, wheelX = 0, wheelY = 0;
        std::array<uint8_t, history> changes{};
        size_t count = 0;
    };
    // False for repeated, late or implausible packets.
    bool accept(const State& s, Update& update) {
        update = {};
        if (s.stream != last_.stream) {
            if (s.stream < last_.stream) return false;
            last_ = {};
            last_.stream = s.stream;
            update.restarted = true;
            // Joining late, for example after remote control was switched off and on again: what
            // happened before must not be repeated now, least of all its clicks.
            rebase_ = false;
            if (s.sequence > lateJoin) {
                last_ = s;
                return true;
            }
        } else if (int32_t(s.sequence - last_.sequence) <= 0) {
            return false;
        } else if (rebase_) {
            rebase_ = false;
            last_ = s;
            return true;
        }
        const auto difference = [](int32_t now, int32_t before) {
            const int32_t d = int32_t(uint32_t(now) - uint32_t(before));
            return int((std::max)(-20000, (std::min)(20000, d)));
        };
        update.dx = difference(s.x, last_.x);
        update.dy = difference(s.y, last_.y);
        update.wheelX = difference(s.wheelX, last_.wheelX);
        update.wheelY = difference(s.wheelY, last_.wheelY);
        // After a long loss only the newest changes are known. They end in the right state.
        const uint32_t missed = s.changes - last_.changes;
        update.count = (std::min)(size_t(missed), history);
        for (size_t i = 0; i < update.count; ++i)
            update.changes[i] = s.recent[(s.changes - uint32_t(update.count) + uint32_t(i)) % history];
        last_ = s;
        return true;
    }

    // Remote control was switched off: what the client did meanwhile must not be made up for by
    // its next packet in this stream.
    void rebase() { rebase_ = true; }

    static constexpr uint32_t lateJoin = 8; // first packets that may be lost without losing input

private:
    State last_;
    bool rebase_ = false;
};

} // namespace InputProtocol
