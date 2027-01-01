// C interface between the macOS Swift method channel (AudioBridgePlugin.swift) and the
// native CoreAudio/network engine (audiobridge_macos.cpp). Mirrors audiobridge_ios.h.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Events for Dart ("onPairPending", "onDisconnected", "onMediaInfo", ...). Called on
// engine threads; the handler must copy both strings before returning. `generation`
// identifies the connection lifecycle op so the main thread can drop stale events.
typedef void (*ab_event_handler)(uint64_t generation, const char* method, const char* data);
void ab_set_event_handler(ab_event_handler handler);

// --- Audio I/O (CoreAudio DefaultOutput for playback, HALOutput for microphone) ---
bool ab_player_start(void);
void ab_player_stop(void);
void ab_player_feed(const uint8_t* data, int32_t length);
void ab_player_set_muted(bool muted);
void ab_player_set_volume(float volume);
double ab_player_latency_ms(void);
double ab_player_output_latency_ms(void);
float ab_player_system_volume(void);
float ab_player_output_peak(void);

// Return codes for ab_mic_start:
//   0 = started
//   1 = requested built-in mic ("phone") not found
//   2 = failed to open/start CoreAudio input device
//   3 = requested Bluetooth mic ("bluetooth") not found
int32_t ab_mic_start(const char* mic_source);
void ab_mic_stop(void);
void ab_mic_set_muted(bool muted);

typedef struct {
    bool playing;        // playback requested and CoreAudio output unit is running
    bool muted;          // app playback mute
    float volume;        // app playback gain, 0..1
    bool mic_requested;  // microphone requested by the app
    bool mic_capturing;  // microphone running and delivering frames
    bool mic_muted;      // soft mute: microphone stays open and sends silence
} ab_audio_state;
ab_audio_state ab_get_audio_state(void);

// --- Connection (pairing, DTLS, control) ---
uint64_t ab_begin_network_op(void);
uint64_t ab_current_network_op(void);
char* ab_connect(const char* server_ip, int32_t server_port, const char* device_name,
                 const char* device_id, const char* psk_hex);
char* ab_connect_gen(const char* server_ip, int32_t server_port, const char* device_name,
                     const char* device_id, const char* psk_hex, uint64_t generation);
void ab_free_string(char* value);
void ab_disconnect(void);
void ab_disconnect_gen(uint64_t generation);
void ab_send_control(int32_t command);
bool ab_send_desktop_control(int32_t request, int32_t revision, int32_t command, int32_t value);
void ab_send_keepalive(void);
void ab_send_ping(void);
double ab_get_rtt(void);
bool ab_is_connected(void);
bool ab_is_dtls_active(void);

// --- Window/display video streaming and remote input ---
// Complete H.264 Annex B access unit assembled on the receive thread; copy `data` before
// returning if decoding asynchronously.
typedef void (*ab_video_frame_handler)(uint32_t stream, uint16_t width, uint16_t height,
                                       bool key, double host_ms, int64_t arrived_us,
                                       const uint8_t* data, size_t length);
void ab_set_video_frame_handler(ab_video_frame_handler handler);

typedef struct {
    uint64_t rendered;
    uint64_t bytes;
    uint32_t recoveries;
    double host_ms;
    double decode_ms;
    double idle_ms;
    double rtt_ms;
} ab_video_stats;

int64_t ab_steady_time_us(void);
void ab_video_record_decoded(double decode_ms, double host_ms);
void ab_video_decoder_error(uint32_t stream);
bool ab_send_video_request(int32_t op, int32_t quality, int32_t fps, int32_t keep,
                           int32_t kind, uint32_t source, uint32_t stream);
void ab_stop_video(void);
void ab_video_mouse(int32_t kind, int32_t a, int32_t b);
void ab_video_gamepad(bool connected, uint16_t buttons, uint8_t left_trigger, uint8_t right_trigger,
                      int16_t left_x, int16_t left_y, int16_t right_x, int16_t right_y);
void ab_input_tick(void);
ab_video_stats ab_get_video_stats(void);

#ifdef __cplusplus
}
#endif
