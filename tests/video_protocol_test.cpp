// Window-video framing: request validation, fragment reassembly, parity repair and
// recovery after loss that parity cannot repair.
#include "video_protocol.h"
#include <cassert>
#include <cstdio>
#include <random>

using namespace VideoProtocol;
using Packet = std::vector<uint8_t>;

static std::vector<uint8_t> content(size_t size, uint32_t seed) {
    std::mt19937 random(seed);
    std::vector<uint8_t> bytes(size);
    for (auto& b : bytes) b = uint8_t(random());
    return bytes;
}
static std::vector<Packet> split(uint32_t stream, uint32_t number, bool key, const std::vector<uint8_t>& bytes) {
    std::vector<Packet> packets;
    FrameInfo info{stream, number, 1280, 720, 1601, 901, key, 123};
    assert(packetize(info, bytes.data(), bytes.size(), [&](const uint8_t* data, size_t length) {
        assert(length <= fragmentHeader + fragmentData);
        packets.emplace_back(data, data + length);
        return true;
    }));
    return packets;
}
static int feed(Assembler& assembler, const std::vector<Packet>& packets, Frame& out) {
    std::vector<Frame> frames;
    for (const auto& packet : packets) assembler.push(packet.data(), packet.size(), frames);
    if (!frames.empty()) out = frames.back();
    return int(frames.size());
}

int main() {
    // Requests survive encoding, and malformed ones are refused.
    uint8_t wire[requestSize];
    encode({Op::Start, Quality::High, SourceKind::Monitor, 0x89abcdef, 0x01020304, 120, 3}, wire);
    Request request;
    assert(decode(wire, sizeof(wire), request));
    assert(request.op == Op::Start && request.quality == Quality::High && request.kind == SourceKind::Monitor &&
           request.source == 0x89abcdef && request.stream == 0x01020304 && request.fps == 120 && request.keep == 3);
    assert(!decode(wire, sizeof(wire) - 1, request));
    for (const int field : {0, 1, 2, 3, 12}) {
        uint8_t bad[requestSize];
        std::memcpy(bad, wire, sizeof(bad));
        bad[field] = field == 12 ? 99 : 9;
        assert(!decode(bad, sizeof(bad), request));
    }

    // Every size boundary, with any single packet lost, is rebuilt byte for byte.
    for (const size_t size : {size_t(1), fragmentData - 1, fragmentData, fragmentData + 1, fragmentData * 10,
                              fragmentData * 10 + 7, fragmentData * 37 + 500}) {
        const auto bytes = content(size, uint32_t(size));
        const auto packets = split(5, 1, true, bytes);
        for (size_t lost = 0; lost <= packets.size(); ++lost) {
            auto received = packets;
            if (lost < packets.size()) received.erase(received.begin() + lost);
            Assembler assembler;
            assembler.reset(5);
            Frame frame;
            assert(feed(assembler, received, frame) == 1);
            assert(frame.bytes == bytes && frame.info.key && frame.info.width == 1280 && frame.info.sourceHeight == 901 && frame.info.age == 123);
        }
    }

    // A burst as long as the parity count, duplicates and reordering are all repairable.
    {
        const auto bytes = content(fragmentData * 40, 9);
        auto packets = split(5, 1, true, bytes);
        packets.erase(packets.begin() + 13, packets.begin() + 17); // 4 parity groups, 4 lost in a row
        packets.insert(packets.end(), packets.begin(), packets.begin() + 5);
        std::shuffle(packets.begin(), packets.end(), std::mt19937(3));
        Assembler assembler;
        assembler.reset(5);
        Frame frame;
        assert(feed(assembler, packets, frame) == 1 && frame.bytes == bytes);
    }

    // Unrepairable loss: later frames are withheld until the next keyframe.
    {
        Assembler assembler;
        assembler.reset(5);
        Frame frame;
        assert(assembler.waitingForKey());
        assert(feed(assembler, split(5, 1, false, content(100, 1)), frame) == 0);
        assert(feed(assembler, split(5, 2, true, content(9000, 2)), frame) == 1);
        assert(feed(assembler, split(5, 3, false, content(100, 3)), frame) == 1);
        assert(!assembler.waitingForKey());
        assert(feed(assembler, split(5, 5, false, content(100, 5)), frame) == 0);
        assert(!assembler.waitingForKey()); // frame 4 may merely be late
        assert(feed(assembler, split(5, 6, false, content(100, 6)), frame) == 0);
        assert(assembler.waitingForKey());
        assert(feed(assembler, split(5, 7, true, content(9000, 7)), frame) == 1 && frame.info.number == 7);
        assert(feed(assembler, split(5, 3, false, content(100, 3)), frame) == 0); // stale
        assert(feed(assembler, split(4, 8, true, content(100, 8)), frame) == 0);  // previous window
        assert(feed(assembler, split(5, 8, false, content(100, 8)), frame) == 1);
    }

    // A frame overtaken by the next one is delivered with it, in order.
    {
        Assembler assembler;
        assembler.reset(5);
        Frame frame;
        assert(feed(assembler, split(5, 1, true, content(5000, 1)), frame) == 1);
        const auto late = split(5, 2, false, content(5000, 2));
        assert(feed(assembler, {late.begin(), late.begin() + 2}, frame) == 0);
        assert(feed(assembler, split(5, 3, false, content(100, 3)), frame) == 0);
        assert(feed(assembler, {late.begin() + 2, late.end()}, frame) == 2 && frame.info.number == 3);
    }

    // Frame numbers may wrap.
    {
        Assembler assembler;
        assembler.reset(1);
        Frame frame;
        assert(feed(assembler, split(1, 0xffffffff, true, content(100, 1)), frame) == 1);
        assert(feed(assembler, split(1, 0, false, content(100, 2)), frame) == 1);
    }

    // Corrupt headers and random bytes are rejected without touching memory they do not own.
    {
        std::mt19937 random(77);
        const auto packets = split(5, 1, true, content(fragmentData * 12, 4));
        Assembler assembler;
        assembler.reset(5);
        std::vector<Frame> frames;
        for (int i = 0; i < 200000; ++i) {
            auto packet = packets[random() % packets.size()];
            for (int flips = 1 + random() % 4; flips--;) packet[4 + random() % (fragmentHeader - 4)] = uint8_t(random());
            if (random() % 8 == 0) packet.resize(random() % packet.size());
            assembler.push(packet.data(), packet.size(), frames);
            frames.clear();
        }
    }
    std::puts("video_protocol_test passed");
}
