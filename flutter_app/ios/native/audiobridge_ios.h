// C interface between the Swift method channel (AudioBridgePlugin.swift) and the
// native audio/network engine (audiobridge_ios.cpp). Mirrors the JNI surface of
// android/app/src/main/cpp/native_audio.cpp.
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

// --- Audio I/O ---
// The caller configures and activates AVAudioSession before ab_audio_apply().
// ab_audio_halt() stops the I/O unit so the session can be reconfigured safely.
void ab_audio_halt(void);
// Rebuilds the RemoteIO unit for the requested streams. Returns false if it could not start.
bool ab_audio_apply(bool playback, bool capture);
// Temporarily suspends capture while keeping mic_requested and mic_muted intact (e.g. during route recovery).
bool ab_audio_suspend_capture(bool playback);

typedef struct {
    bool playing;        // playback requested and the I/O unit is running
    bool muted;          // app playback mute
    float volume;        // app playback gain, 0..1
    bool mic_requested;  // microphone requested by the app
    bool mic_capturing;  // microphone running and delivering frames
    bool mic_muted;      // soft mute: microphone stays open and sends silence
} ab_audio_state;
ab_audio_state ab_get_audio_state(void);

void ab_player_feed(const uint8_t* data, int32_t length);
void ab_player_set_muted(bool muted);
void ab_player_set_volume(float volume);
double ab_player_latency_ms(void);
float ab_player_output_peak(void);
void ab_mic_set_muted(bool muted);

// --- Connection (pairing, DTLS, control) ---
// Reserve a monotonic generation token synchronously on the main thread before
// dispatching ab_connect_gen() / ab_disconnect_gen() to a worker queue.
uint64_t ab_begin_network_op(void);
uint64_t ab_current_network_op(void);
// Blocks until accepted, rejected, cancelled or timed out. Returns a heap string that
// must be released with ab_free_string(): "accepted", "accepted|<psk>", "rejected|<reason>",
// "timeout", "dtls_failed" or "error|<reason>".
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

// --- Video viewing & remote input (window/display stream, mouse, gamepad) ---
// Called on the receive thread when a complete Annex B H.264 access unit has been
// assembled. The handler must copy `data` before returning and must not block.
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

int64_t ab_monotonic_us(void);
void ab_video_record_decoded(double decode_ms, double host_ms);
void ab_video_decoder_error(uint32_t stream);
bool ab_send_video_request(int32_t op, int32_t quality, int32_t fps, int32_t keep,
                           int32_t kind, uint32_t source, uint32_t stream);
void ab_stop_video(void);
void ab_video_mouse(int32_t kind, int32_t a, int32_t b);
void ab_video_gamepad(bool connected, uint16_t buttons, uint8_t left_trigger,
                      uint8_t right_trigger, int16_t left_x, int16_t left_y,
                      int16_t right_x, int16_t right_y);
void ab_input_tick(void);
ab_video_stats ab_get_video_stats(void);

#ifdef __cplusplus
}
#endif
