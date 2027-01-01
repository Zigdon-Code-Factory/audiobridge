#pragma once
// Phone-client view of the AudioBridge wire format, shared by the Android and iOS apps.
// Every application packet (inside DTLS) starts with a 16-byte header in host byte
// order (little-endian on every supported platform):
//   [0] version (1)  [1] type  [2..5] sequence  [6..13] timestamp us  [14..15] payload length
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace abclient {

constexpr int SAMPLE_RATE = 48000;
constexpr int PLAYBACK_CHANNELS = 2; // PC audio is stereo
constexpr int MIC_CHANNELS = 1;      // phone mics are mono; the PC's mic decoder is mono
constexpr int HEADER_SIZE = 16;
constexpr uint8_t PROTOCOL_VERSION = 0x01;

enum PacketType : uint8_t {
    PACKET_AUDIO = 0x01,          // PC -> phone, Opus stereo
    PACKET_KEEPALIVE = 0x02,
    PACKET_CONTROL = 0x03,        // one command byte
    PACKET_MIC_AUDIO = 0x04,      // phone -> PC, Opus mono
    PACKET_MEDIA_INFO = 0x05,     // PC -> phone, JSON
    PACKET_PING = 0x06,
    PACKET_PONG = 0x07,
    PACKET_SETTINGS = 0x08,       // PC -> phone, stream settings (see parseSettings)
    PACKET_AUDIO_PCM = 0x09,      // PC -> phone, raw 16-bit stereo PCM
    PACKET_SESSION_INFO = 0x0a,   // PC -> phone, [mic allowed][connected phones]
    PACKET_DESKTOP_STATE = 0x0b,  // PC -> phone JSON; phone -> PC is a RemoteControl request
    PACKET_DESKTOP_RESULT = 0x0c, // PC -> phone, JSON
    // 0x0d and 0x0e carry window video; see video_protocol.h.
    // 0x0f carries mouse and controller input; see input_protocol.h.
};

constexpr uint8_t CTRL_DISCONNECT = 0x03;

struct PacketHeader {
    uint8_t version = 0;
    uint8_t type = 0;
    uint32_t sequence = 0;
    uint64_t timestamp = 0;
    uint16_t payloadLength = 0;
};

inline void writeHeader(uint8_t* buffer, uint8_t type, uint32_t sequence, uint64_t timestamp,
                        uint16_t payloadLength) {
    buffer[0] = PROTOCOL_VERSION;
    buffer[1] = type;
    std::memcpy(buffer + 2, &sequence, 4);
    std::memcpy(buffer + 6, &timestamp, 8);
    std::memcpy(buffer + 14, &payloadLength, 2);
}

// Reads the header only; callers check payloadLength against the datagram size.
inline bool readHeader(const uint8_t* data, size_t length, PacketHeader& header) {
    if (length < static_cast<size_t>(HEADER_SIZE)) return false;
    header.version = data[0];
    header.type = data[1];
    std::memcpy(&header.sequence, data + 2, 4);
    std::memcpy(&header.timestamp, data + 6, 8);
    std::memcpy(&header.payloadLength, data + 14, 2);
    return true;
}

// Payload of PACKET_SETTINGS. Older servers send only the jitter target (2 bytes) or
// jitter + frame duration (4 bytes); newer ones add exact samples and the codec.
struct StreamSettings {
    uint16_t jitterMs = 10;
    uint16_t frameMs = 5;
    bool frameMsValid = false;  // frameMs is one of 2 (= 2.5 ms), 5, 10, 20
    uint16_t frameSamples = 240; // stereo sample frames per PC packet
    bool rawPcm = false;
};

inline bool parseSettings(const uint8_t* packet, size_t length, StreamSettings& settings) {
    if (length < 18) return false;
    settings = StreamSettings{};
    std::memcpy(&settings.jitterMs, packet + 16, 2);
    if (length >= 20) {
        std::memcpy(&settings.frameMs, packet + 18, 2);
        const uint16_t ms = settings.frameMs;
        settings.frameMsValid = ms == 2 || ms == 5 || ms == 10 || ms == 20;
    }
    settings.frameSamples = settings.frameMs == 2 ? 120 : static_cast<uint16_t>(settings.frameMs * 48);
    if (length >= 24) {
        uint16_t wireSamples = 0;
        std::memcpy(&wireSamples, packet + 20, 2);
        if (wireSamples >= 48 && wireSamples <= 960) settings.frameSamples = wireSamples;
        settings.rawPcm = packet[22] != 0;
    }
    return true;
}

// Microphone packets follow the PC's frame duration for 5/10/20 ms; anything else,
// including 2.5 ms, encodes 10 ms frames.
inline int micEncodeFrames(int frameSizeMs) {
    if (frameSizeMs != 5 && frameSizeMs != 10 && frameSizeMs != 20) frameSizeMs = 10;
    return frameSizeMs * (SAMPLE_RATE / 1000);
}

} // namespace abclient
