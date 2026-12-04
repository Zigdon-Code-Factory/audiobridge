// Tests the phone apps' shared audio code (common/client_*.h, used by Android and iOS):
// settings parsing, packet decode into the jitter buffer, sample-exact rendering with
// differently sized device callbacks, mute/volume, underrun fade, real Opus decode, and
// microphone packetization.
#include "client_mic.h"
#include "client_playback.h"
#include "client_protocol.h"

#include <opus.h>

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace abclient;

static std::vector<uint8_t> packet(uint8_t type, uint32_t sequence, const void* payload, size_t size) {
    std::vector<uint8_t> bytes(HEADER_SIZE + size);
    writeHeader(bytes.data(), type, sequence, 0, static_cast<uint16_t>(size));
    if (size) std::memcpy(bytes.data() + HEADER_SIZE, payload, size);
    return bytes;
}

static void feed(PlaybackPipeline& pipeline, const std::vector<uint8_t>& bytes) {
    pipeline.decode(bytes.data(), static_cast<int>(bytes.size()));
}

static std::vector<int16_t> render(PlaybackPipeline& pipeline, int frames) {
    std::vector<int16_t> out(static_cast<size_t>(frames) * 2, int16_t(12345));
    pipeline.render(out.data(), frames);
    return out;
}

static void testSettings() {
    StreamSettings s;
    uint8_t p[24]{};
    assert(!parseSettings(p, 17, s));

    // Oldest servers: jitter only.
    uint16_t jitter = 30;
    std::memcpy(p + 16, &jitter, 2);
    assert(parseSettings(p, 18, s));
    assert(s.jitterMs == 30 && !s.frameMsValid && s.frameMs == 5 && s.frameSamples == 240 && !s.rawPcm);

    // Jitter + frame duration; 2 means 2.5 ms.
    uint16_t frame = 2;
    std::memcpy(p + 18, &frame, 2);
    assert(parseSettings(p, 20, s));
    assert(s.frameMsValid && s.frameMs == 2 && s.frameSamples == 120);
    frame = 7;
    std::memcpy(p + 18, &frame, 2);
    assert(parseSettings(p, 20, s) && !s.frameMsValid);

    // Current servers: exact samples and codec.
    frame = 10;
    uint16_t samples = 480;
    std::memcpy(p + 18, &frame, 2);
    std::memcpy(p + 20, &samples, 2);
    p[22] = 1;
    assert(parseSettings(p, 24, s));
    assert(s.frameMsValid && s.frameMs == 10 && s.frameSamples == 480 && s.rawPcm);
    samples = 2000; // out of range: fall back to the frame duration
    std::memcpy(p + 20, &samples, 2);
    p[22] = 0;
    assert(parseSettings(p, 24, s) && s.frameSamples == 480 && !s.rawPcm);

    assert(micEncodeFrames(2) == 480 && micEncodeFrames(5) == 240);
    assert(micEncodeFrames(10) == 480 && micEncodeFrames(20) == 960 && micEncodeFrames(0) == 480);
}

static void testExactPcmPlayback() {
    PlaybackPipeline pipeline("TEST");
    assert(pipeline.open() && pipeline.isOpen());
    pipeline.setJitterTargetMs(5); // 240 frames before playback starts

    // 8 packets of 120 frames; frame f is (f + 1, -(f + 1)).
    std::vector<int16_t> source(960 * 2);
    for (int f = 0; f < 960; ++f) {
        source[f * 2] = int16_t(f + 1);
        source[f * 2 + 1] = int16_t(-(f + 1));
    }
    feed(pipeline, packet(PACKET_AUDIO_PCM, 1, source.data(), 120 * 4));
    // Not primed yet (120 < 240 frames): silence, and nothing is consumed.
    for (int16_t sample : render(pipeline, 64)) assert(sample == 0);
    assert(pipeline.jitterBuffer().queuedSampleFrames() == 120);
    for (uint32_t seq = 2; seq <= 8; ++seq)
        feed(pipeline, packet(PACKET_AUDIO_PCM, seq, source.data() + (seq - 1) * 240, 120 * 4));
    assert(std::fabs(pipeline.latencyMs() - 20.0) < 1e-9);

    // Device callbacks of varying sizes reproduce the stream exactly.
    std::vector<int16_t> played;
    for (int size : {64, 100, 37, 500, 259}) {
        auto out = render(pipeline, size);
        played.insert(played.end(), out.begin(), out.end());
    }
    assert(played == source);
    assert(pipeline.latencyMs() == 0.0);

    // An underrun fades the last sample to zero instead of clicking.
    auto fade = render(pipeline, 4);
    assert(fade[0] == int16_t(960 * 248 / 256) && fade[1] == int16_t(-960 * 248 / 256));
    assert(std::abs(fade[6]) < std::abs(fade[4]) && std::abs(fade[4]) < std::abs(fade[0]));
    pipeline.close();
    assert(!pipeline.isOpen());
}

static void testOrderingMuteAndVolume() {
    PlaybackPipeline pipeline("TEST");
    assert(pipeline.open());
    pipeline.setJitterTargetMs(0);
    auto frames = [](int16_t value) { return std::vector<int16_t>(4 * 2, value); };

    // Reordered packets play in sequence order; duplicates are dropped.
    auto a = frames(100), b = frames(200), c = frames(300);
    feed(pipeline, packet(PACKET_AUDIO_PCM, 1, a.data(), 16));
    feed(pipeline, packet(PACKET_AUDIO_PCM, 3, c.data(), 16));
    feed(pipeline, packet(PACKET_AUDIO_PCM, 2, b.data(), 16));
    feed(pipeline, packet(PACKET_AUDIO_PCM, 2, b.data(), 16));
    auto out = render(pipeline, 12);
    for (int f = 0; f < 12; ++f) assert(out[f * 2] == (f < 4 ? 100 : f < 8 ? 200 : 300));

    // Muted output is silent but still drains the buffer.
    pipeline.setMuted(true);
    assert(pipeline.isMuted());
    auto d = frames(400);
    feed(pipeline, packet(PACKET_AUDIO_PCM, 4, d.data(), 16));
    for (int16_t sample : render(pipeline, 4)) assert(sample == 0);
    assert(pipeline.jitterBuffer().queuedSampleFrames() == 0);
    pipeline.setMuted(false);

    // App gain applies to the rendered samples and is clamped to 0..1.
    pipeline.setVolume(0.5f);
    auto e = frames(1000);
    feed(pipeline, packet(PACKET_AUDIO_PCM, 5, e.data(), 16));
    for (int16_t sample : render(pipeline, 4)) assert(sample == 500);
    pipeline.setVolume(3.0f);
    assert(pipeline.volume() == 1.0f);
    pipeline.setVolume(-1.0f);
    assert(pipeline.volume() == 0.0f);
}

static void testRejectsMalformedPackets() {
    PlaybackPipeline pipeline("TEST");
    assert(pipeline.open());
    const int16_t pcm[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    auto bad = packet(PACKET_AUDIO_PCM, 1, pcm, sizeof(pcm));
    bad[0] = 2; // unknown version
    feed(pipeline, bad);
    feed(pipeline, packet(PACKET_KEEPALIVE, 1, pcm, sizeof(pcm)));
    feed(pipeline, packet(PACKET_AUDIO_PCM, 1, pcm, 0));
    feed(pipeline, packet(PACKET_AUDIO_PCM, 1, pcm, 6)); // not whole stereo frames
    auto truncated = packet(PACKET_AUDIO_PCM, 1, pcm, sizeof(pcm));
    truncated.pop_back();
    feed(pipeline, truncated);
    std::vector<int16_t> tooLong((AudioFrame::maxFrames + 1) * 2);
    feed(pipeline, packet(PACKET_AUDIO_PCM, 1, tooLong.data(), tooLong.size() * 2));
    pipeline.decode(bad.data(), 10);
    assert(pipeline.jitterBuffer().queuedSampleFrames() == 0);
}

static void testOpusPlayback() {
    int error = OPUS_OK;
    OpusEncoder* encoder = opus_encoder_create(SAMPLE_RATE, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error);
    assert(error == OPUS_OK && encoder);
    PlaybackPipeline pipeline("TEST");
    assert(pipeline.open());
    pipeline.setJitterTargetMs(50); // hold all five 10 ms packets
    // The first three callbacks write a stats line, which resets the peak meter.
    for (int i = 0; i < 3; ++i) render(pipeline, 16);
    std::vector<int16_t> pcm(480 * 2);
    for (uint32_t seq = 1; seq <= 5; ++seq) {
        for (int f = 0; f < 480; ++f) {
            const double t = ((seq - 1) * 480 + f) / double(SAMPLE_RATE);
            pcm[f * 2] = pcm[f * 2 + 1] = int16_t(10000 * std::sin(2 * 3.14159265358979 * 1000 * t));
        }
        uint8_t encoded[1500];
        const int size = opus_encode(encoder, pcm.data(), 480, encoded, sizeof(encoded));
        assert(size > 0);
        feed(pipeline, packet(PACKET_AUDIO, seq, encoded, size_t(size)));
    }
    opus_encoder_destroy(encoder);
    assert(pipeline.jitterBuffer().queuedSampleFrames() == 5 * 480);
    int peak = 0;
    for (int16_t sample : render(pipeline, 5 * 480)) peak = std::max(peak, std::abs(int(sample)));
    assert(peak > 5000);
    assert(pipeline.outputPeakLevel() > 0.15f);
}

struct CapturedPackets {
    std::vector<std::vector<uint8_t>> packets;
    static void sink(const uint8_t* data, size_t size, void* context) {
        static_cast<CapturedPackets*>(context)->packets.emplace_back(data, data + size);
    }
};

static void testMicEncoder() {
    CapturedPackets captured;
    MicEncoder mic(&CapturedPackets::sink, &captured);
    std::vector<int16_t> input(1000);
    for (size_t i = 0; i < input.size(); ++i) input[i] = int16_t(8000 * std::sin(i * 0.05));

    mic.push(input.data(), 1000, 1, false);
    assert(captured.packets.empty()); // not open
    assert(mic.open());
    mic.setFrameSizeMs(5);
    mic.push(input.data(), 1000, 1, false); // 4 x 240 frames, 40 left over
    assert(captured.packets.size() == 4);

    int error = OPUS_OK;
    OpusDecoder* decoder = opus_decoder_create(SAMPLE_RATE, 1, &error);
    assert(error == OPUS_OK && decoder);
    for (size_t i = 0; i < captured.packets.size(); ++i) {
        const auto& p = captured.packets[i];
        PacketHeader header;
        assert(readHeader(p.data(), p.size(), header));
        assert(header.version == PROTOCOL_VERSION && header.type == PACKET_MIC_AUDIO);
        assert(header.sequence == i && header.payloadLength == p.size() - HEADER_SIZE);
        int16_t decoded[960];
        assert(opus_decode(decoder, p.data() + HEADER_SIZE, header.payloadLength, decoded, 960, 0) == 240);
    }

    // 200 more frames complete a fifth packet with the 40 left over.
    mic.push(input.data(), 200, 1, false);
    assert(captured.packets.size() == 5);

    // Muted microphones keep sending (silent) packets; stereo input is downmixed.
    mic.setFrameSizeMs(20);
    mic.resetAccumulator();
    std::vector<int16_t> stereo(960 * 2, 1000);
    mic.push(stereo.data(), 960, 2, true);
    assert(captured.packets.size() == 6);
    mic.push(stereo.data(), 960, 2, false);
    assert(captured.packets.size() == 7);
    int16_t decoded[960];
    const auto& last = captured.packets.back();
    assert(opus_decode(decoder, last.data() + HEADER_SIZE, int(last.size() - HEADER_SIZE), decoded, 960, 0) == 960);
    opus_decoder_destroy(decoder);

    // Reordered inserts must still obey the sample-depth overflow ceiling.
    {
        JitterBuffer jb;
        jb.setTargetMs(10); // target=480, hard cap=max(1200, 480*5)=2400 frames
        AudioFrame lo{}, hi{};
        lo.sequence = 1;
        lo.frameCount = 480;
        hi.sequence = 100;
        hi.frameCount = 480;
        jb.push(lo);
        jb.push(hi);
        for (uint32_t seq = 2; seq <= 20; ++seq) {
            AudioFrame f{};
            f.sequence = seq;
            f.frameCount = 480;
            jb.push(f);
        }
        assert(jb.queuedSampleFrames() > 0 && jb.queuedSampleFrames() <= 2400);
    }

    // Reopening restarts sequence numbers.
    assert(mic.open());
    mic.setFrameSizeMs(10);
    mic.push(input.data(), 480, 1, false);
    PacketHeader header;
    assert(readHeader(captured.packets.back().data(), captured.packets.back().size(), header));
    assert(captured.packets.size() == 8 && header.sequence == 0);
    mic.close();
    assert(!mic.isOpen());
}

int main() {
    testSettings();
    testExactPcmPlayback();
    testOrderingMuteAndVolume();
    testRejectsMalformedPackets();
    testOpusPlayback();
    testMicEncoder();
    std::puts("client_audio_test passed");
    return 0;
}
