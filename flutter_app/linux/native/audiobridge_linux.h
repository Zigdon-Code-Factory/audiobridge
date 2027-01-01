// C interface between the Linux method channel (runner/audiobridge_plugin.cc) and the
// native audio/network engine (audiobridge_linux.cpp). Mirrors the JNI surface of
// android/app/src/main/cpp/native_audio.cpp.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Events for Dart ("onPairPending", "onDisconnected", "onMediaInfo", ...). Called on
// engine threads; the handler must copy both strings before returning.
typedef void (*ab_event_handler)(const char* method, const char* data);
void ab_set_event_handler(ab_event_handler handler);

// --- Audio I/O (PulseAudio; works on PipeWire through pipewire-pulse) ---
// Rebuilds the playback/record streams for the requested state. Blocking; call from a
// worker thread. mic_source is "auto" (system default input), "bluetooth" (a Bluetooth
// headset microphone made available by the system) or
// "phone" (a non-Bluetooth microphone). Returns false if a requested stream could
// not start; *error_code (may be NULL) is then set to a static string such as
// "NO_HANDSET_MIC", "NO_BLUETOOTH_MIC" or "AUDIO_SERVER".
bool ab_audio_apply(bool playback, bool capture, const char* mic_source, const char** error_code);
// Stops all streams and disconnects from the sound server.
void ab_audio_shutdown(void);

typedef struct {
    bool playing;        // playback requested and the stream is running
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
double ab_player_latency_ms(void);        // jitter buffer + partially played frame
double ab_output_latency_ms(void);        // sound server + device buffer
float ab_player_output_peak(void);
float ab_mic_input_peak(void);
void ab_mic_set_muted(bool muted);
// Human-readable name of the microphone in use ("" when none).
// Returns a heap string; release with ab_free_string().
char* ab_mic_device_name(void);

// --- Connection (pairing, DTLS, control) ---
// Blocks until accepted, rejected, cancelled or timed out. Returns a heap string that
// must be released with ab_free_string(): "accepted", "accepted|<psk>", "rejected|<reason>",
// "timeout", "dtls_failed" or "error|<reason>".
// Prepare from the UI thread before scheduling ab_connect; cancel can be
// called at any point, including before the worker starts.
void ab_prepare_connect(void);
void ab_cancel_connect(void);
char* ab_connect(const char* server_ip, int32_t server_port, const char* device_name,
                 const char* device_id, const char* psk_hex);
void ab_free_string(char* value);
void ab_disconnect(void);
void ab_send_control(int32_t command);
bool ab_send_desktop_control(int32_t request, int32_t revision, int32_t command, int32_t value);
void ab_send_keepalive(void);
void ab_send_ping(void);
double ab_get_rtt(void);
bool ab_is_connected(void);
bool ab_is_dtls_active(void);

// --- Window/Display Video & Remote Input ---
typedef void (*ab_video_frame_ready_handler)(void);
void ab_set_video_frame_ready_handler(ab_video_frame_ready_handler handler);

typedef struct {
    uint64_t rendered;
    uint64_t bytes;
    uint32_t recoveries;
    double host_ms;
    double decode_ms;
    double idle_ms;
    double rtt_ms;
} ab_video_stats;

// Copies/swaps the latest decoded RGBA8888 frame into a stable buffer and outputs its
// pointer and dimensions. The returned buffer remains valid until the next call.
bool ab_video_copy_frame(const uint8_t** buffer, uint32_t* width, uint32_t* height);

bool ab_send_video_request(int32_t op, int32_t quality, int32_t fps, int32_t keep,
                           int32_t kind, uint32_t source, uint32_t stream);
void ab_stop_video(void);
// kind 0: movement (a, b), 1: scrolling (a, b), 2: button a, pressed when b != 0.
void ab_video_mouse(int32_t kind, int32_t a, int32_t b);
void ab_video_gamepad(bool connected, uint16_t buttons, uint8_t left_trigger,
                      uint8_t right_trigger, int16_t left_x, int16_t left_y,
                      int16_t right_x, int16_t right_y);
void ab_input_tick(void);
ab_video_stats ab_get_video_stats(void);

#ifdef __cplusplus
}
#endif
