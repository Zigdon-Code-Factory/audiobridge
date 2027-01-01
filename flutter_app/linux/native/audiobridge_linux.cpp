// Linux audio/network engine. PulseAudio's client API also supports PipeWire
// through pipewire-pulse. No audio processing or network handshake runs on GTK.
#include "audiobridge_linux.h"

#include <pulse/pulseaudio.h>
#include <opus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

#include "dtls_session.h"
#include "input_protocol.h"
#include "secure_pairing.h"
#include "playback_frame.h"
#include "video_protocol.h"
#include "video_decoder_linux.h"

namespace {
using namespace std::chrono_literals;
constexpr int SAMPLE_RATE = 48000;
constexpr int HEADER_SIZE = 16;
constexpr uint8_t PACKET_AUDIO = 0x01, PACKET_KEEPALIVE = 0x02,
    PACKET_CONTROL = 0x03, PACKET_MIC_AUDIO = 0x04, PACKET_MEDIA_INFO = 0x05,
    PACKET_PING = 0x06, PACKET_PONG = 0x07, PACKET_SETTINGS = 0x08,
    PACKET_AUDIO_PCM = 0x09, CTRL_DISCONNECT = 0x03;
std::atomic<int> g_frameSizeMs{2};
std::atomic<ab_event_handler> eventHandler{nullptr};
std::atomic<ab_video_frame_ready_handler> videoFrameReadyHandler{nullptr};

#define LOGI(...) do { std::fprintf(stderr, __VA_ARGS__); std::fprintf(stderr, "\n"); } while (0)
#define LOGE(...) LOGI(__VA_ARGS__)

void emitEvent(const char* method, const char* data) {
    if (auto handler = eventHandler.load()) handler(method, data);
}
void setJitterBufferMs(int ms);
void onVideoFragment(const uint8_t* data, size_t len);

#include "connection.inc"

// Encoded packets are sorted before decoding, so late Opus frames cannot
// corrupt decoder history. All accounting uses sample frames, not packets.
class PlaybackQueue {
public:
    void feed(const uint8_t* data, int len) {
        if (!data || len < HEADER_SIZE || data[0] != 1) return;
        uint16_t size;
        uint32_t seq;
        memcpy(&size, data + 14, 2);
        memcpy(&seq, data + 2, 4);
        if (len != HEADER_SIZE + size || size == 0) return;
        int frames;
        if (data[1] == PACKET_AUDIO_PCM) {
            if (size % 4) return;
            frames = size / 4;
        } else if (data[1] == PACKET_AUDIO) {
            if (size > 1275) return;
            frames = opus_packet_get_nb_samples(data + HEADER_SIZE, size, SAMPLE_RATE);
        } else return;
        if (frames <= 0 || frames > AudioFrame::maxFrames) return;

        std::lock_guard<std::mutex> lock(mutex_);
        if (haveLast_ && !newer(seq, last_)) return;
        auto it = queue_.begin();
        for (; it != queue_.end(); ++it) {
            if (seq == it->seq) return;
            if (newer(it->seq, seq)) break;
        }
        queue_.insert(it, Packet{seq, data[1], frames,
            std::vector<uint8_t>(data + HEADER_SIZE, data + len)});
        queued_ += frames;
        // Bound latency even after a stall or a burst of out-of-order packets.
        const int limit = std::min(12000, std::max(1200, target_ * 3));
        while (queued_ > limit) {
            last_ = queue_.front().seq;
            haveLast_ = true;
            queued_ -= queue_.front().frames;
            queue_.pop_front();
        }
    }

    bool open() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (decoder_) return true;
        int error = 0;
        decoder_ = opus_decoder_create(SAMPLE_RATE, 2, &error);
        return decoder_ && error == OPUS_OK;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
        queued_ = 0;
        current_.reset();
        primed_ = haveLast_ = false;
        if (decoder_) opus_decoder_ctl(decoder_, OPUS_RESET_STATE);
    }

    ~PlaybackQueue() {
        if (decoder_) opus_decoder_destroy(decoder_);
    }

    void setTarget(int ms) {
        std::lock_guard<std::mutex> lock(mutex_);
        target_ = std::clamp(ms, 0, 150) * 48;
    }

    double latency() {
        std::lock_guard<std::mutex> lock(mutex_);
        return (queued_ + current_.remaining()) / 48.0;
    }

    void render(int16_t* output, int frames) {
        std::lock_guard<std::mutex> lock(mutex_);
        int written = 0;
        while (written < frames) {
            if (current_.empty()) {
                current_.reset();
                if (queue_.empty()) {
                    primed_ = false;
                    break;
                }
                if (!primed_ && queued_ < target_) break;
                primed_ = true;
                auto packet = std::move(queue_.front());
                queue_.pop_front();
                queued_ -= packet.frames;
                if (packet.kind == PACKET_AUDIO_PCM) {
                    memcpy(current_.frame.samples, packet.bytes.data(), packet.bytes.size());
                    current_.frame.frameCount = packet.frames;
                    if (lastKind_ != packet.kind && decoder_) opus_decoder_ctl(decoder_, OPUS_RESET_STATE);
                } else if (decoder_) {
                    // A gap or switch in wire codec resets decoder history; avoid
                    // inserting extra audio that would grow the latency budget.
                    if (lastKind_ != packet.kind || (haveLast_ && packet.seq != last_ + 1))
                        opus_decoder_ctl(decoder_, OPUS_RESET_STATE);
                    const int decoded = opus_decode(decoder_, packet.bytes.data(),
                        static_cast<opus_int32>(packet.bytes.size()), current_.frame.samples,
                        AudioFrame::maxFrames, 0);
                    if (decoded > 0) current_.frame.frameCount = decoded;
                }
                last_ = packet.seq;
                haveLast_ = true;
                lastKind_ = packet.kind;
                if (current_.empty()) continue;
            }
            written += current_.copyTo(output + written * 2, frames - written);
        }
        std::fill(output + written * 2, output + frames * 2, 0);
    }

private:
    static bool newer(uint32_t a, uint32_t b) {
        return a != b && (a - b) < 0x80000000u;
    }
    struct Packet {
        uint32_t seq;
        uint8_t kind;
        int frames;
        std::vector<uint8_t> bytes;
    };
    std::mutex mutex_;
    std::deque<Packet> queue_;
    PlaybackFrame current_;
    OpusDecoder* decoder_ = nullptr;
    int queued_ = 0, target_ = 480;
    uint32_t last_ = 0;
    uint8_t lastKind_ = 0;
    bool primed_ = false, haveLast_ = false;
};
PlaybackQueue playback;
ConnectionManager connection;
std::mutex inputMutex;
InputProtocol::Sender inputSender;
LinuxVideoDecoder videoDecoder({
    [](uint32_t stream) {
        VideoProtocol::Request request;
        request.op = VideoProtocol::Op::Keyframe;
        request.stream = stream;
        connection.sendVideoRequest(request);
    },
    [](uint32_t stream) {
        VideoProtocol::Request request;
        request.op = VideoProtocol::Op::Stop;
        request.stream = stream;
        connection.sendVideoRequest(request);
    },
    [](const std::string& json) { emitEvent("onVideoFormat", json.c_str()); },
    []() {
        if (auto handler = videoFrameReadyHandler.load()) handler();
    },
});
// Ensure receive and decoder threads unwind in order on process teardown.
struct TeardownGuard {
    ~TeardownGuard() {
        videoDecoder.end();
        connection.disconnect();
        videoDecoder.shutdown();
    }
} teardownGuard;
void setJitterBufferMs(int ms) { playback.setTarget(ms); }
void onVideoFragment(const uint8_t* data, size_t len) { videoDecoder.feed(data, len); }

class AudioEngine {
public:
    ~AudioEngine() { shutdown(); }

    bool apply(bool play, bool capture, const std::string& source, const char** error) {
        std::lock_guard<std::mutex> lifecycle(lifecycle_);
        if (error) *error = nullptr;
        if (!play && !capture) {
            shutdownLocked();
            return true;
        }
        if (loop_) {
            pa_threaded_mainloop_lock(loop_);
            const bool good = context_ && pa_context_get_state(context_) == PA_CONTEXT_READY;
            pa_threaded_mainloop_unlock(loop_);
            if (!good) shutdownLocked();
        }
        if (!loop_ && !openContext()) {
            if (error) *error = "AUDIO_SERVER";
            return false;
        }
        pa_threaded_mainloop_lock(loop_);
        // Stop unrequested or failed streams first. A failed microphone open
        // must never interrupt otherwise working playback.
        if (!play || (!playing_ && output_)) stopPlayback();
        if (!capture || !capturing_ || source != selectedSource_) stopCapture();
        bool ok = true;
        if (play && !playing_) {
            ok = startPlayback();
            if (!ok) {
                stopPlayback();
                stopCapture();
                if (error) *error = "PLAYBACK_FAILED";
            }
        }
        if (ok && capture && !capturing_) {
            if (!connection.isConnected() || !connection.micAllowed()) {
                ok = false;
                if (error) *error = "NOT_CONNECTED";
            } else {
                requested_ = true;
                ok = startCapture(source, error);
                if (!ok) stopCapture();
            }
        }
        pa_threaded_mainloop_unlock(loop_);
        return ok;
    }

    void shutdown() {
        std::lock_guard<std::mutex> lifecycle(lifecycle_);
        shutdownLocked();
    }

    ab_audio_state state() const {
        return {playing_, muted_, volume_, requested_, capturing_, micMuted_};
    }

    void muteMic(bool muted) {
        std::lock_guard<std::mutex> lifecycle(lifecycle_);
        if (loop_) pa_threaded_mainloop_lock(loop_);
        micMuted_ = muted;
        micAccum_ = 0;
        if (encoder_) opus_encoder_ctl(encoder_, OPUS_RESET_STATE);
        connection.clearMic();
        if (loop_) pa_threaded_mainloop_unlock(loop_);
        if (muted) inputPeak_ = 0;
    }

    std::string micName() {
        std::lock_guard<std::mutex> lifecycle(lifecycle_);
        return deviceName_;
    }

    std::atomic<bool> playing_{false}, muted_{false}, requested_{false},
        capturing_{false}, micMuted_{false};
    std::atomic<float> volume_{1.0f}, outputPeak_{0.0f}, inputPeak_{0.0f};
    std::atomic<double> outputLatency_{0.0};

private:
    // Called with the PA mainloop locked. Poll with an absolute deadline so
    // a stopped or inaccessible sound server cannot leave GTK waiting forever.
    template <typename Predicate>
    bool waitFor(Predicate ready, std::chrono::milliseconds timeout = 1200ms) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!ready()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            pa_threaded_mainloop_unlock(loop_);
            std::this_thread::sleep_for(5ms);
            pa_threaded_mainloop_lock(loop_);
        }
        return true;
    }

    bool openContext() {
        loop_ = pa_threaded_mainloop_new();
        if (!loop_) return false;
        context_ = pa_context_new(pa_threaded_mainloop_get_api(loop_), "AudioBridge Client");
        if (!context_ || pa_threaded_mainloop_start(loop_) < 0) {
            if (context_) pa_context_unref(context_);
            pa_threaded_mainloop_free(loop_);
            context_ = nullptr;
            loop_ = nullptr;
            return false;
        }
        pa_threaded_mainloop_lock(loop_);
        pa_context_set_state_callback(context_, [](pa_context* context, void* data) {
            auto* self = static_cast<AudioEngine*>(data);
            auto state = pa_context_get_state(context);
            if (state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED) self->audioLost();
        }, this);
        bool ok = pa_context_connect(context_, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) >= 0 &&
            waitFor([&] {
                const auto state = pa_context_get_state(context_);
                return state == PA_CONTEXT_READY || !PA_CONTEXT_IS_GOOD(state);
            }) && pa_context_get_state(context_) == PA_CONTEXT_READY;
        pa_threaded_mainloop_unlock(loop_);
        if (!ok) shutdownLocked();
        return ok;
    }

    bool waitStream(pa_stream* stream) {
        return waitFor([&] {
            auto state = pa_stream_get_state(stream);
            return state == PA_STREAM_READY || !PA_STREAM_IS_GOOD(state) ||
                pa_context_get_state(context_) != PA_CONTEXT_READY;
        }) && pa_stream_get_state(stream) == PA_STREAM_READY;
    }

    static pa_stream_flags_t flags() {
        return static_cast<pa_stream_flags_t>(PA_STREAM_ADJUST_LATENCY |
            PA_STREAM_AUTO_TIMING_UPDATE | PA_STREAM_INTERPOLATE_TIMING);
    }

    bool startPlayback() {
        if (!playback.open()) return false;
        const pa_sample_spec spec{PA_SAMPLE_S16LE, SAMPLE_RATE, 2};
        output_ = pa_stream_new(context_, "PC audio playback", &spec, nullptr);
        if (!output_) return false;
        pa_stream_set_state_callback(output_, [](pa_stream* stream, void* data) {
            auto* self = static_cast<AudioEngine*>(data);
            if (!PA_STREAM_IS_GOOD(pa_stream_get_state(stream)) && self->playing_) self->audioLost();
        }, this);
        pa_stream_set_latency_update_callback(output_, [](pa_stream* stream, void* data) {
            static_cast<AudioEngine*>(data)->updateLatency(stream);
        }, this);
        pa_stream_set_write_callback(output_, [](pa_stream* stream, size_t bytes, void* data) {
            static_cast<AudioEngine*>(data)->writeAudio(stream, bytes);
        }, this);
        const pa_buffer_attr attr{11520, 3840, 0, 960, UINT32_MAX};
        if (pa_stream_connect_playback(output_, nullptr, &attr, flags(), nullptr, nullptr) < 0 ||
            !waitStream(output_)) {
            stopPlayback();
            return false;
        }
        playing_ = true;
        // A READY stream can already have an outstanding initial write
        // request. Prime it explicitly instead of waiting for another request.
        const size_t writable = pa_stream_writable_size(output_);
        if (writable != static_cast<size_t>(-1) && writable > 0)
            writeAudio(output_, writable);
        return playing_;
    }

    struct Source {
        std::string name, description;
        bool bluetooth;
        bool isDefault;
    };
    struct SourceList {
        std::vector<Source> sources;
        std::string defaultName;
        bool done = false;
    };

    // Choose only microphone sources, not monitor sources (which would return
    // PC/system audio as a microphone). Linux Bluetooth profiles are managed
    // by the OS/session manager; we only open an existing capture-capable source.
    std::string chooseSource(const std::string& source, const char** error) {
        SourceList list;
        pa_operation* op = pa_context_get_server_info(context_,
            [](pa_context*, const pa_server_info* info, void* data) {
                auto& list = *static_cast<SourceList*>(data);
                if (info && info->default_source_name) list.defaultName = info->default_source_name;
                list.done = true;
            }, &list);
        if (!awaitOperation(op, list.done)) {
            if (error) *error = "AUDIO_SERVER";
            return {};
        }
        if (const char* overrideSource = std::getenv("PULSE_SOURCE"); overrideSource && *overrideSource)
            list.defaultName = overrideSource;
        list.done = false;
        op = pa_context_get_source_info_list(context_,
            [](pa_context*, const pa_source_info* info, int eol, void* data) {
                auto& list = *static_cast<SourceList*>(data);
                if (eol != 0) { list.done = true; return; }
                if (!info || !info->name || info->monitor_of_sink != PA_INVALID_INDEX) return;
                const char* bus = pa_proplist_gets(info->proplist, PA_PROP_DEVICE_BUS);
                const char* api = pa_proplist_gets(info->proplist, "device.api");
                std::string name(info->name);
                const bool bluetooth = (bus && strcmp(bus, "bluetooth") == 0) ||
                    (api && strcmp(api, "bluez5") == 0) || name.find("bluez") != std::string::npos;
                list.sources.push_back({name, info->description ? info->description : name,
                   bluetooth, name == list.defaultName});
            }, &list);
        if (!awaitOperation(op, list.done)) {
            if (error) *error = "AUDIO_SERVER";
            return {};
        }
        const auto matches = [&](const Source& s) {
            return source == "auto" || (source == "bluetooth" ? s.bluetooth : !s.bluetooth);
        };
        auto it = std::find_if(list.sources.begin(), list.sources.end(),
            [&](const Source& s) { return s.isDefault && matches(s); });
        if (it == list.sources.end() && source != "auto")
            it = std::find_if(list.sources.begin(), list.sources.end(), matches);
        if (it == list.sources.end()) {
            if (error) *error = source == "bluetooth" ? "NO_BLUETOOTH_MIC" : "NO_HANDSET_MIC";
            return {};
        }
        deviceName_ = it->description;
        return it->name;
    }

    bool awaitOperation(pa_operation* op, const bool& done) {
        if (!op) return false;
        bool ok = waitFor([&] {
            return done || pa_operation_get_state(op) != PA_OPERATION_RUNNING;
        }) && done;
        if (pa_operation_get_state(op) == PA_OPERATION_RUNNING) pa_operation_cancel(op);
        pa_operation_unref(op);
        return ok;
    }

    bool startCapture(const std::string& source, const char** error) {
        const auto name = chooseSource(source, error);
        if (name.empty()) return false;
        selectedSource_ = source;
        int err = 0;
        encoder_ = opus_encoder_create(SAMPLE_RATE, 1, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &err);
        if (!encoder_ || err != OPUS_OK) {
            if (error) *error = "MIC_ENCODER";
            return false;
        }
        opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(32000));
        const pa_sample_spec spec{PA_SAMPLE_S16LE, SAMPLE_RATE, 1};
        input_ = pa_stream_new(context_, "Microphone return", &spec, nullptr);
        if (!input_) {
            if (error) *error = "MIC_FAILED";
            return false;
        }
        pa_stream_set_state_callback(input_, [](pa_stream* stream, void* data) {
            auto* self = static_cast<AudioEngine*>(data);
            if (!PA_STREAM_IS_GOOD(pa_stream_get_state(stream)) && self->capturing_) self->audioLost();
        }, this);
        pa_stream_set_read_callback(input_, [](pa_stream* stream, size_t, void* data) {
            static_cast<AudioEngine*>(data)->readAudio(stream);
        }, this);
        const pa_buffer_attr attr{5760, UINT32_MAX, UINT32_MAX, UINT32_MAX, 480};
        // Do not move an explicit local/Bluetooth route to an arbitrary input
        // when that device disappears. The user can select/reopen a new input.
        auto captureFlags = static_cast<pa_stream_flags_t>(flags() | PA_STREAM_DONT_MOVE);
        if (pa_stream_connect_record(input_, name.c_str(), &attr, captureFlags) < 0 ||
            !waitStream(input_)) {
            if (error) *error = "MIC_FAILED";
            return false;
        }
        micStart_ = std::chrono::steady_clock::now();
        micSequence_ = 0;
        capturing_ = true;
        return true;
    }

    void writeAudio(pa_stream* stream, size_t bytes) {
        std::array<int16_t, 960 * 2> samples{};
        float peak = 0;
        while (bytes >= 4) {
            int frames = static_cast<int>(std::min(bytes / 4, samples.size() / 2));
            if (playing_) playback.render(samples.data(), frames);
            else std::fill(samples.begin(), samples.end(), 0);
            const float gain = muted_ ? 0.0f : volume_.load();
            for (int i = 0; i < frames * 2; ++i) {
                samples[i] = static_cast<int16_t>(samples[i] * gain);
                peak = std::max(peak, std::abs(static_cast<int>(samples[i])) / 32768.0f);
            }
            const size_t written = frames * 4;
            if (pa_stream_write(stream, samples.data(), written, nullptr, 0, PA_SEEK_RELATIVE) < 0) {
                audioLost();
                return;
            }
            bytes -= written;
        }
        outputPeak_ = peak;
        updateLatency(stream);
    }

    void updateLatency(pa_stream* stream) {
        pa_usec_t us = 0;
        int negative = 0;
        if (pa_stream_get_latency(stream, &us, &negative) == 0)
            outputLatency_ = negative ? 0 : us / 1000.0;
    }

    void readAudio(pa_stream* stream) {
        while (pa_stream_readable_size(stream) > 0 &&
               pa_stream_readable_size(stream) != static_cast<size_t>(-1)) {
            const void* data = nullptr;
            size_t size = 0;
            if (pa_stream_peek(stream, &data, &size) < 0) {
                audioLost();
                return;
            }
            if (!size) break;
            if (capturing_ && connection.isConnected() && connection.micAllowed())
                encodeMic(static_cast<const int16_t*>(data), size / 2);
            if (pa_stream_drop(stream) < 0) {
                audioLost();
                return;
            }
        }
    }

    void encodeMic(const int16_t* data, size_t frames) {
        // Opus supports 2.5/5/10/20ms; return uses at least 5ms for efficiency.
        const int ms = g_frameSizeMs.load();
        const int quantum = (ms == 5 || ms == 10 || ms == 20 ? ms : 10) * 48;
        float peak = 0;
        for (size_t i = 0; i < frames; ++i) {
            // A PulseAudio hole represents silence, not a dropped pointer.
            const int16_t sample = data && !micMuted_ ? data[i] : 0;
            peak = std::max(peak, std::abs(static_cast<int>(sample)) / 32768.0f);
            if (micAccum_ >= quantum) micAccum_ = 0; // quantum changed
            micBuffer_[micAccum_++] = sample;
            if (micAccum_ != quantum) continue;
            uint8_t packet[1500]{};
            const int size = opus_encode(encoder_, micBuffer_.data(), quantum,
                packet + HEADER_SIZE, 1200);
            micAccum_ = 0;
            if (size <= 0) continue;
            packet[0] = 1;
            packet[1] = PACKET_MIC_AUDIO;
            const uint32_t sequence = micSequence_++;
            const uint64_t timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - micStart_).count();
            const uint16_t payload = size;
            memcpy(packet + 2, &sequence, 4);
            memcpy(packet + 6, &timestamp, 8);
            memcpy(packet + 14, &payload, 2);
            connection.enqueueMic(packet, HEADER_SIZE + size);
        }
        inputPeak_ = peak;
    }

    void audioLost() {
        const bool hadPlayback = playing_.exchange(false);
        const bool hadCapture = capturing_.exchange(false);
        requested_ = false;
        inputPeak_ = outputPeak_ = 0;
        outputLatency_ = 0;
        connection.clearMic();
        if (hadPlayback || hadCapture) emitEvent("onDisconnected", "audio_device_lost");
    }

    static void closeStream(pa_stream*& stream) {
        if (!stream) return;
        pa_stream_set_state_callback(stream, nullptr, nullptr);
        pa_stream_set_write_callback(stream, nullptr, nullptr);
        pa_stream_set_read_callback(stream, nullptr, nullptr);
        pa_stream_set_latency_update_callback(stream, nullptr, nullptr);
        pa_stream_disconnect(stream);
        pa_stream_unref(stream);
        stream = nullptr;
    }
    void stopPlayback() {
        playing_ = false;
        closeStream(output_);
        playback.clear();
        outputPeak_ = 0;
        outputLatency_ = 0;
    }
    void stopCapture() {
        capturing_ = requested_ = false;
        closeStream(input_);
        connection.clearMic();
        if (encoder_) opus_encoder_destroy(encoder_);
        encoder_ = nullptr;
        micAccum_ = 0;
        inputPeak_ = 0;
        deviceName_.clear();
        selectedSource_.clear();
    }
    void shutdownLocked() {
        if (!loop_) {
            playback.clear();
            return;
        }
        pa_threaded_mainloop_lock(loop_);
        stopCapture();
        stopPlayback();
        pa_context_set_state_callback(context_, nullptr, nullptr);
        pa_context_disconnect(context_);
        pa_context_unref(context_);
        context_ = nullptr;
        pa_threaded_mainloop_unlock(loop_);
        pa_threaded_mainloop_stop(loop_);
        pa_threaded_mainloop_free(loop_);
        loop_ = nullptr;
    }

    std::mutex lifecycle_;
    pa_threaded_mainloop* loop_ = nullptr;
    pa_context* context_ = nullptr;
    pa_stream *output_ = nullptr, *input_ = nullptr;
    OpusEncoder* encoder_ = nullptr;
    std::string selectedSource_, deviceName_;
    std::array<int16_t, 960> micBuffer_{};
    int micAccum_ = 0;
    uint32_t micSequence_ = 0;
    std::chrono::steady_clock::time_point micStart_;
};

AudioEngine audio;
} // namespace

void ab_set_event_handler(ab_event_handler handler) { eventHandler = handler; }
bool ab_audio_apply(bool play, bool capture, const char* source, const char** error) {
    return audio.apply(play, capture, source ? source : "auto", error);
}
void ab_audio_shutdown() { audio.shutdown(); }
ab_audio_state ab_get_audio_state() { return audio.state(); }
void ab_player_feed(const uint8_t* data, int32_t len) { playback.feed(data, len); }
void ab_player_set_muted(bool muted) { audio.muted_ = muted; }
void ab_player_set_volume(float volume) {
    if (std::isfinite(volume)) audio.volume_ = std::clamp(volume, 0.0f, 1.0f);
}
double ab_player_latency_ms() { return playback.latency(); }
double ab_output_latency_ms() { return audio.outputLatency_; }
float ab_player_output_peak() { return audio.outputPeak_; }
float ab_mic_input_peak() { return audio.inputPeak_; }
void ab_mic_set_muted(bool muted) { audio.muteMic(muted); }
char* ab_mic_device_name() { return strdup(audio.micName().c_str()); }

void ab_prepare_connect() { connection.prepareConnect(); }
void ab_cancel_connect() { connection.cancelConnect(); }
char* ab_connect(const char* ip, int32_t port, const char* name, const char* id, const char* psk) {
    ab_stop_video();
    connection.disconnectPrevious();
    audio.shutdown();
    playback.setTarget(10);
    g_frameSizeMs = 2;
    return strdup(connection.connect(ip, port, name, id, psk).c_str());
}
void ab_free_string(char* value) { free(value); }
void ab_disconnect() {
    ab_stop_video();
    connection.disconnect();
    audio.shutdown();
}
void ab_send_control(int32_t command) { connection.sendControl(static_cast<uint8_t>(command)); }
bool ab_send_desktop_control(int32_t request, int32_t revision, int32_t command, int32_t value) {
    return connection.sendDesktopControl(request, revision, command, value);
}
void ab_send_keepalive() { connection.sendKeepalive(); }
void ab_send_ping() { connection.sendPing(); }
double ab_get_rtt() { return connection.getRtt(); }
bool ab_is_connected() { return connection.isConnected(); }
bool ab_is_dtls_active() { return connection.isDtlsActive(); }

void ab_set_video_frame_ready_handler(ab_video_frame_ready_handler handler) {
    videoFrameReadyHandler = handler;
}
bool ab_video_copy_frame(const uint8_t** buffer, uint32_t* width, uint32_t* height) {
    return videoDecoder.copyLatestFrame(buffer, width, height);
}
bool ab_send_video_request(int32_t op, int32_t quality, int32_t fps, int32_t keep,
                           int32_t kind, uint32_t source, uint32_t stream) {
    if (op < 0 || op > 255 || quality < 0 || quality > 255 || fps < 0 || fps > 255 ||
        keep < 0 || keep > 255 || kind < 0 || kind > 255)
        return false;
    using namespace VideoProtocol;
    uint8_t wire[requestSize]{};
    wire[0] = static_cast<uint8_t>(op);
    wire[1] = static_cast<uint8_t>(quality);
    wire[2] = static_cast<uint8_t>(kind);
    wire[3] = static_cast<uint8_t>(fps);
    wire[12] = static_cast<uint8_t>(keep);
    put32(wire + 4, source);
    put32(wire + 8, stream);
    Request request;
    if (!decode(wire, sizeof(wire), request)) return false;
    if (request.op == Op::Start) {
        {
            std::lock_guard<std::mutex> lock(inputMutex);
            if (inputSender.stream() != request.stream) inputSender.begin(request.stream);
        }
        videoDecoder.begin(request.stream);
    }
    if (request.op == Op::Stop) {
        {
            std::lock_guard<std::mutex> lock(inputMutex);
            inputSender.begin(0);
        }
        videoDecoder.end();
    }
    return connection.sendVideoRequest(request);
}
void ab_stop_video() {
    {
        std::lock_guard<std::mutex> lock(inputMutex);
        inputSender.begin(0);
    }
    VideoProtocol::Request request;
    request.op = VideoProtocol::Op::Stop;
    request.stream = videoDecoder.end();
    if (request.stream) connection.sendVideoRequest(request);
}
void ab_video_mouse(int32_t kind, int32_t a, int32_t b) {
    std::lock_guard<std::mutex> lock(inputMutex);
    if (!inputSender.stream()) return;
    if (kind == 0) inputSender.move(a, b);
    else if (kind == 1) inputSender.scroll(a, b);
    else if (kind == 2 && a >= 0 && a < static_cast<int32_t>(InputProtocol::buttonCount))
        inputSender.button(InputProtocol::Button(a), b != 0);
    else return;
    connection.sendInput(inputSender);
}
void ab_video_gamepad(bool connected, uint16_t buttons, uint8_t left_trigger,
                      uint8_t right_trigger, int16_t left_x, int16_t left_y,
                      int16_t right_x, int16_t right_y) {
    InputProtocol::Pad pad;
    pad.buttons = buttons;
    pad.leftTrigger = left_trigger;
    pad.rightTrigger = right_trigger;
    pad.leftX = left_x;
    pad.leftY = left_y;
    pad.rightX = right_x;
    pad.rightY = right_y;
    std::lock_guard<std::mutex> lock(inputMutex);
    inputSender.pad(connected, pad);
    if (inputSender.stream()) connection.sendInput(inputSender);
}
void ab_input_tick() {
    std::lock_guard<std::mutex> lock(inputMutex);
    if (inputSender.due(InputProtocol::Sender::Clock::now()))
        connection.sendInput(inputSender);
}
ab_video_stats ab_get_video_stats() {
    const auto s = videoDecoder.stats();
    return {s.rendered, s.bytes, s.recoveries, s.hostMs, s.decodeMs, s.idleMs,
            connection.getRtt()};
}
