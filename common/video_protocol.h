#pragma once
// Window video, carried in ordinary AudioBridge packets inside the DTLS session.
//   controlType, client -> server: a 16-byte Request
//   controlType, server -> client: ASCII JSON (window list pages, stream state)
//   dataType,    server -> client: one fragment of an H.264 Annex B access unit
// Lost fragments are repaired from interleaved XOR parity; an unrepairable frame makes
// the client ask for a new keyframe instead of waiting for a retransmission.
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

namespace VideoProtocol {

constexpr uint8_t controlType = 0x0d;
constexpr uint8_t dataType = 0x0e;

enum class Op : uint8_t { List = 0, Start = 1, Stop = 2, Keyframe = 3,
                         Raise = 4 }; // Raise: restore the watched window and put it on top
enum class SourceKind : uint8_t { Window = 0, Monitor = 1 };
enum class Quality : uint8_t { DataSaver = 0, Balanced = 1, High = 2 };

struct Request {
    Op op = Op::List;
    Quality quality = Quality::Balanced;
    SourceKind kind = SourceKind::Window;
    uint32_t source = 0; // from the window list
    // Chosen by the client and increasing within a session, so a delayed or repeated request
    // can never replace a newer choice. Tags every fragment of the stream.
    uint32_t stream = 0;
    uint8_t fps = 0; // most pictures per second; 0: the quality's usual rate
    // Keeps the window from being covered or minimized on the PC while it is watched.
    // 0: leave it alone, 1: on top where it is, 2 + n: on top on monitor n of the window list.
    uint8_t keep = 0;
};
constexpr size_t requestSize = 16;
constexpr uint8_t minFps = 10, maxFps = 120;
constexpr uint8_t maxKeep = 2 + 15;

inline void put16(uint8_t* out, uint16_t v) { out[0] = uint8_t(v); out[1] = uint8_t(v >> 8); }
inline void put32(uint8_t* out, uint32_t v) { put16(out, uint16_t(v)); put16(out + 2, uint16_t(v >> 16)); }
inline uint16_t get16(const uint8_t* in) { return uint16_t(in[0] | (in[1] << 8)); }
inline uint32_t get32(const uint8_t* in) { return get16(in) | (uint32_t(get16(in + 2)) << 16); }

inline void encode(const Request& request, uint8_t* out) {
    std::memset(out, 0, requestSize);
    out[0] = uint8_t(request.op);
    out[1] = uint8_t(request.quality);
    out[2] = uint8_t(request.kind);
    out[3] = request.fps;
    out[12] = request.keep;
    put32(out + 4, request.source);
    put32(out + 8, request.stream);
}
inline bool decode(const uint8_t* in, size_t size, Request& request) {
    if (size != requestSize || in[0] > uint8_t(Op::Raise) || in[1] > uint8_t(Quality::High) ||
        in[2] > uint8_t(SourceKind::Monitor) || (in[3] && (in[3] < minFps || in[3] > maxFps)) || in[12] > maxKeep)
        return false;
    request = {Op(in[0]), Quality(in[1]), SourceKind(in[2]), get32(in + 4), get32(in + 8), in[3], in[12]};
    return true;
}

struct FrameInfo {
    uint32_t stream = 0, number = 0;
    uint16_t width = 0, height = 0;             // encoded picture
    uint16_t sourceWidth = 0, sourceHeight = 0; // window size, for the displayed aspect ratio
    bool key = false;
    // Time from capture to sending, in 0.1 ms. 0: unknown, e.g. a repeated still picture.
    uint16_t age = 0;
};

// Fragment header, little endian: stream(4) frame(4) size(4) index(2) data(2) parity(2)
// width(2) height(2) sourceWidth(2) sourceHeight(2) flags(1) reserved(1)
// age(2).
constexpr size_t fragmentHeader = 30;
// Keeps the whole datagram (IP, UDP, DTLS and app headers included) below 1280 bytes.
constexpr size_t fragmentData = 1150;
constexpr size_t maxFrame = 4 * 1024 * 1024;
constexpr size_t dataPerParity = 10;

// Calls send(bytes, length) per fragment; stops and returns false when send does.
template <class Send>
bool packetize(const FrameInfo& info, const uint8_t* bytes, size_t size, Send&& send) {
    if (!size || size > maxFrame) return false;
    const size_t count = (size + fragmentData - 1) / fragmentData;
    const size_t parity = (count + dataPerParity - 1) / dataPerParity;
    uint8_t packet[fragmentHeader + fragmentData]{};
    put32(packet, info.stream);
    put32(packet + 4, info.number);
    put32(packet + 8, uint32_t(size));
    put16(packet + 14, uint16_t(count));
    put16(packet + 16, uint16_t(parity));
    put16(packet + 18, info.width);
    put16(packet + 20, info.height);
    put16(packet + 22, info.sourceWidth);
    put16(packet + 24, info.sourceHeight);
    packet[26] = info.key ? 1 : 0;
    put16(packet + 28, info.age);
    const size_t parityLength = (std::min)(size, fragmentData);
    std::vector<uint8_t> sums(parity * parityLength);
    for (size_t i = 0; i < count; ++i) {
        const size_t offset = i * fragmentData, length = (std::min)(fragmentData, size - offset);
        uint8_t* sum = sums.data() + (i % parity) * parityLength;
        for (size_t b = 0; b < length; ++b) sum[b] ^= bytes[offset + b];
        put16(packet + 12, uint16_t(i));
        std::memcpy(packet + fragmentHeader, bytes + offset, length);
        if (!send(packet, fragmentHeader + length)) return false;
    }
    for (size_t g = 0; g < parity; ++g) {
        put16(packet + 12, uint16_t(count + g));
        std::memcpy(packet + fragmentHeader, sums.data() + g * parityLength, parityLength);
        if (!send(packet, fragmentHeader + parityLength)) return false;
    }
    return true;
}

struct Frame {
    FrameInfo info;
    std::vector<uint8_t> bytes;
    std::chrono::steady_clock::time_point arrived; // first fragment
};

// Rebuilds one stream's frames in decoding order. Not thread-safe.
class Assembler {
public:
    void reset(uint32_t stream) {
        stream_ = stream;
        waitingForKey_ = true;
        frames_.clear();
    }
    // True while nothing can be decoded until a keyframe arrives.
    bool waitingForKey() const { return waitingForKey_; }
    void requireKey() { waitingForKey_ = true; }

    // Appends every frame this fragment makes decodable; returns whether there were any.
    bool push(const uint8_t* data, size_t length, std::vector<Frame>& out) {
        if (length <= fragmentHeader || get32(data) != stream_) return false;
        const uint32_t number = get32(data + 4), size = get32(data + 8);
        const size_t index = get16(data + 12), count = get16(data + 14), parity = get16(data + 16);
        const uint8_t* payload = data + fragmentHeader;
        const size_t payloadLength = length - fragmentHeader;
        if (!size || size > maxFrame || count != (size + fragmentData - 1) / fragmentData ||
            parity != (count + dataPerParity - 1) / dataPerParity || index >= count + parity ||
            payloadLength != fragmentLength(index, count, size))
            return false;
        const bool key = (data[26] & 1) != 0;
        if (waitingForKey_ && !key) return false;
        if (!waitingForKey_ && int32_t(number - next_) < 0) return false;

        auto found = frames_.find(number);
        if (found == frames_.end()) {
            if (frames_.size() >= 5) {
                auto oldest = frames_.begin();
                for (auto it = frames_.begin(); it != frames_.end(); ++it)
                    if (int32_t(it->first - oldest->first) < 0) oldest = it;
                frames_.erase(oldest);
            }
            found = frames_.emplace(number, Partial{}).first;
            auto& partial = found->second;
            partial.info = {stream_, number, get16(data + 18), get16(data + 20),
                            get16(data + 22), get16(data + 24), key, get16(data + 28)};
            partial.arrived = std::chrono::steady_clock::now();
            partial.size = size;
            partial.count = count;
            partial.parity = parity;
            partial.missing = count;
            partial.have.assign(count + parity, false);
            // Whole fragments, so the last one can take part in parity as zero padding.
            partial.bytes.assign(count * fragmentData, 0);
            partial.sums.resize(parity);
        }
        auto& partial = found->second;
        if (partial.size != size || partial.info.key != key || partial.have[index]) return false;
        partial.have[index] = true;
        if (index < count) {
            std::memcpy(partial.bytes.data() + index * fragmentData, payload, payloadLength);
            --partial.missing;
        } else {
            partial.sums[index - count].assign(payload, payload + payloadLength);
        }
        repair(partial, index < count ? index % parity : index - count);
        if (partial.missing) return false;

        if (key) {
            next_ = number; // A keyframe needs nothing before it.
            waitingForKey_ = false;
        } else if (int32_t(number - next_) >= 2) {
            // One frame may overtake another on Wi-Fi, but two mean the missing one is lost.
            // Everything until the next keyframe would show artifacts.
            waitingForKey_ = true;
            frames_.clear();
            return false;
        }
        const size_t before = out.size();
        for (auto it = frames_.find(next_); it != frames_.end() && !it->second.missing; it = frames_.find(next_)) {
            auto& ready = it->second;
            Frame frame{ready.info, std::move(ready.bytes), ready.arrived};
            frame.bytes.resize(ready.size);
            out.push_back(std::move(frame));
            frames_.erase(it);
            ++next_;
        }
        for (auto it = frames_.begin(); it != frames_.end();)
            it = int32_t(it->first - next_) < 0 ? frames_.erase(it) : std::next(it);
        return out.size() > before;
    }

private:
    struct Partial {
        FrameInfo info;
        size_t size = 0, count = 0, parity = 0, missing = 0;
        std::vector<bool> have;
        std::vector<uint8_t> bytes;
        std::vector<std::vector<uint8_t>> sums;
        std::chrono::steady_clock::time_point arrived;
    };
    static size_t fragmentLength(size_t index, size_t count, size_t size) {
        if (index >= count) return (std::min)(size, fragmentData);
        return (std::min)(fragmentData, size - index * fragmentData);
    }
    // A group with its parity and exactly one missing fragment can be completed.
    static void repair(Partial& p, size_t group) {
        if (!p.have[p.count + group]) return;
        size_t lost = p.count;
        for (size_t i = group; i < p.count; i += p.parity)
            if (!p.have[i]) {
                if (lost != p.count) return;
                lost = i;
            }
        if (lost == p.count) return;
        uint8_t* target = p.bytes.data() + lost * fragmentData;
        const auto& sum = p.sums[group];
        std::memcpy(target, sum.data(), sum.size());
        for (size_t i = group; i < p.count; i += p.parity)
            if (i != lost)
                for (size_t b = 0; b < sum.size(); ++b) target[b] ^= p.bytes[i * fragmentData + b];
        p.have[lost] = true;
        --p.missing;
    }

    uint32_t stream_ = 0, next_ = 0;
    bool waitingForKey_ = true;
    std::map<uint32_t, Partial> frames_;
};

} // namespace VideoProtocol
