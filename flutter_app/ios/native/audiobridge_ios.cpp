// AudioBridge iOS engine: one RemoteIO unit for playback and microphone, plus the C API
// that Swift calls. The protocol, jitter buffer, decoding/rendering and microphone
// encoding are shared with Android in common/client_*.h; this file owns only the
// iOS audio unit and the bridge to Swift.
#include "audiobridge_ios.h"

#include <AudioToolbox/AudioToolbox.h>
#include <os/log.h>
#include <pthread.h>
#include <pthread/qos.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "client_connection.h"
#include "client_log.h"
#include "client_mic.h"
#include "client_playback.h"

using abclient::MIC_CHANNELS;
using abclient::PLAYBACK_CHANNELS;
using abclient::SAMPLE_RATE;

// --- Logging (visible in Xcode's console and Console.app, filter "AudioBridge") ---

static void iosLog(abclient::LogLevel level, const char* message) {
    os_log_with_type(OS_LOG_DEFAULT,
                     level == abclient::LogLevel::Error ? OS_LOG_TYPE_ERROR : OS_LOG_TYPE_DEFAULT,
                     "[AudioBridge] %{public}s", message);
}
[[maybe_unused]] static const bool g_logSinkInstalled = [] {
    abclient::setLogSink(iosLog);
    return true;
}();

// --- Events to Dart ---

static std::atomic<ab_event_handler> g_eventHandler{nullptr};
static std::atomic<ab_video_frame_handler> g_videoFrameHandler{nullptr};

static void notifyDart(uint64_t generation, const char* method, const char* data) {
    if (ab_event_handler handler = g_eventHandler.load()) handler(generation, method, data);
}

// --- Audio engine: one RemoteIO unit for playback (bus 0) and microphone (bus 1) ---

// iOS raises the slice size to 4096 frames while the screen is locked.
static constexpr UInt32 MAX_IO_FRAMES = 4096;

// Enqueue into the authenticated connection; never perform socket I/O on the audio thread.
static void sendEncryptedMic(const uint8_t* data, size_t len, void*);

static AudioStreamBasicDescription pcm16Format(UInt32 channels) {
    AudioStreamBasicDescription format{};
    format.mSampleRate = SAMPLE_RATE;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    format.mChannelsPerFrame = channels;
    format.mBitsPerChannel = 16;
    format.mBytesPerFrame = static_cast<UInt32>(sizeof(int16_t)) * channels;
    format.mFramesPerPacket = 1;
    format.mBytesPerPacket = format.mBytesPerFrame;
    return format;
}

class IosAudioEngine {
public:
    ~IosAudioEngine() {
        halt();
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        pipeline_.close();
        mic_.close();
    }

    // Called on the Swift audio queue after AVAudioSession is configured and active.
    // Rebuilds the unit; playback and microphone sessions survive a rebuild (route change).
    bool apply(bool playback, bool capture) {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        teardownUnitLocked();

        bool ok = true;
        if (playback && !pipeline_.isOpen() && !pipeline_.open()) {
            playback = false;
            ok = false;
        }
        if (!playback) pipeline_.close();
        playbackWanted_.store(playback);

        if (capture && !mic_.isOpen() && !mic_.open()) {
            capture = false;
            ok = false;
        }
        if (!capture) {
            // Preserve micMuted_ across temporary capture pauses (e.g. route recovery).
            // Swift clears micMuted_ explicitly when recording is stopped or abandoned.
            mic_.close();
        }
        captureWanted_.store(capture);

        if (!playback && !capture) return ok;
        if (!buildUnitLocked(capture)) return false;
        pipeline_.trimPreStartBacklog();
        return ok;
    }

    // Temporarily suspends capture while keeping captureWanted_ and micMuted_ intact
    // so Dart continues to show the microphone as waiting/cancellable during route recovery.
    bool suspendCapture(bool playback) {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        teardownUnitLocked();

        bool ok = true;
        if (playback && !pipeline_.isOpen() && !pipeline_.open()) {
            playback = false;
            ok = false;
        }
        if (!playback) pipeline_.close();
        playbackWanted_.store(playback);
        mic_.close();

        if (!playback) return ok;
        if (!buildUnitLocked(false)) return false;
        pipeline_.trimPreStartBacklog();
        return ok;
    }

    void halt() {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        teardownUnitLocked();
    }

    ab_audio_state state() const {
        ab_audio_state s{};
        s.playing = playbackActive_.load();
        s.muted = pipeline_.isMuted();
        s.volume = pipeline_.volume();
        s.mic_requested = captureWanted_.load();
        s.mic_capturing = captureActive_.load() && receivedFrames_.load();
        s.mic_muted = s.mic_requested && micMuted_.load();
        return s;
    }

    void setMuted(bool muted) { pipeline_.setMuted(muted); }
    void setVolume(float vol) { pipeline_.setVolume(vol); }
    void setMicMuted(bool muted) { micMuted_.store(muted); }

    void applyStreamSettings(const abclient::StreamSettings& settings) {
        pipeline_.setJitterTargetMs(settings.jitterMs);
        pipeline_.setPacketFrames(settings.frameSamples);
        if (settings.frameMsValid) mic_.setFrameSizeMs(settings.frameMs);
    }

    double getLatency() const { return pipeline_.latencyMs(); }
    float getOutputPeakLevel() const { return pipeline_.outputPeakLevel(); }

    void feedPacket(const uint8_t* data, int length) {
        // Serialize decoder lifetime with apply()/halt() without blocking the receive
        // worker during a rebuild. The real-time render callback never takes this lock.
        std::unique_lock<std::recursive_mutex> lifecycle(lifecycleMutex_, std::try_to_lock);
        if (!lifecycle.owns_lock() || !playbackActive_.load()) return;
        pipeline_.decode(data, length);
    }

private:
    bool buildUnitLocked(bool capture) {
        AudioComponentDescription description{};
        description.componentType = kAudioUnitType_Output;
        description.componentSubType = kAudioUnitSubType_RemoteIO;
        description.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent component = AudioComponentFindNext(nullptr, &description);
        if (!component) {
            AB_LOGE("RemoteIO component not found");
            return false;
        }

        AudioComponentInstance unit = nullptr;
        OSStatus status = AudioComponentInstanceNew(component, &unit);
        if (status != noErr || !unit) {
            AB_LOGE("AudioComponentInstanceNew failed: %d", (int)status);
            return false;
        }

        auto fail = [&](const char* step, OSStatus err) {
            AB_LOGE("RemoteIO %s failed: %d (capture=%d)", step, (int)err, capture ? 1 : 0);
            AudioComponentInstanceDispose(unit);
            return false;
        };

        // The output element always runs (it drives timing for capture-only use too).
        UInt32 enable = 1;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                      kAudioUnitScope_Output, 0, &enable, sizeof(enable));
        if (status != noErr) return fail("enable output", status);

        UInt32 enableInput = capture ? 1 : 0;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                      kAudioUnitScope_Input, 1, &enableInput, sizeof(enableInput));
        if (status != noErr) return fail("enable input", status);

        // Client formats; RemoteIO converts to and from the hardware rate (e.g. 16/24 kHz HFP).
        AudioStreamBasicDescription outputFormat = pcm16Format(PLAYBACK_CHANNELS);
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                                      kAudioUnitScope_Input, 0, &outputFormat, sizeof(outputFormat));
        if (status != noErr) return fail("output format", status);

        UInt32 maxFrames = MAX_IO_FRAMES;
        AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice,
                             kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));

        AURenderCallbackStruct render{};
        render.inputProc = &IosAudioEngine::renderCallback;
        render.inputProcRefCon = this;
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback,
                                      kAudioUnitScope_Input, 0, &render, sizeof(render));
        if (status != noErr) return fail("render callback", status);

        if (capture) {
            AudioStreamBasicDescription inputFormat = pcm16Format(MIC_CHANNELS);
            status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                                          kAudioUnitScope_Output, 1, &inputFormat, sizeof(inputFormat));
            if (status != noErr) return fail("input format", status);

            AURenderCallbackStruct input{};
            input.inputProc = &IosAudioEngine::inputCallback;
            input.inputProcRefCon = this;
            status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_SetInputCallback,
                                          kAudioUnitScope_Global, 1, &input, sizeof(input));
            if (status != noErr) return fail("input callback", status);
        }

        status = AudioUnitInitialize(unit);
        if (status != noErr) return fail("initialize", status);

        // Reset state owned by the real-time callbacks before they can run.
        pipeline_.resetCursor();
        mic_.resetAccumulator();
        receivedFrames_.store(false);
        ioUnit_.store(unit);
        playbackActive_.store(playbackWanted_.load());
        captureActive_.store(capture);

        status = AudioOutputUnitStart(unit);
        if (status != noErr) {
            playbackActive_.store(false);
            captureActive_.store(false);
            ioUnit_.store(nullptr);
            AudioUnitUninitialize(unit);
            return fail("start", status);
        }

        // Output scope of bus 0 is the hardware side of the output element.
        AudioStreamBasicDescription hardwareFormat{};
        UInt32 size = sizeof(hardwareFormat);
        AudioUnitGetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0,
                             &hardwareFormat, &size);
        AB_LOGI("RemoteIO started: playback=%d, capture=%d, hardwareRate=%.0f",
                playbackWanted_.load() ? 1 : 0, capture ? 1 : 0, hardwareFormat.mSampleRate);
        return true;
    }

    void teardownUnitLocked() {
        AudioComponentInstance unit = ioUnit_.load();
        if (!unit) return;
        // AudioOutputUnitStop returns after the I/O thread has left the callbacks.
        AudioOutputUnitStop(unit);
        playbackActive_.store(false);
        captureActive_.store(false);
        AudioUnitUninitialize(unit);
        AudioComponentInstanceDispose(unit);
        ioUnit_.store(nullptr);
        receivedFrames_.store(false);
        pipeline_.resetCursor();
        mic_.resetAccumulator();
        AB_LOGI("RemoteIO stopped");
    }

    static OSStatus renderCallback(void* refCon, AudioUnitRenderActionFlags* flags,
                                   const AudioTimeStamp*, UInt32, UInt32 numFrames,
                                   AudioBufferList* ioData) {
        auto* self = static_cast<IosAudioEngine*>(refCon);
        if (!ioData || ioData->mNumberBuffers < 1 || !ioData->mBuffers[0].mData) return noErr;
        auto* output = static_cast<int16_t*>(ioData->mBuffers[0].mData);
        const UInt32 capacity = ioData->mBuffers[0].mDataByteSize / (PLAYBACK_CHANNELS * sizeof(int16_t));
        const int frames = static_cast<int>(std::min(numFrames, capacity));
        if (!self->playbackActive_.load(std::memory_order_relaxed)) {
            std::memset(ioData->mBuffers[0].mData, 0, ioData->mBuffers[0].mDataByteSize);
            if (flags) *flags |= kAudioUnitRenderAction_OutputIsSilence;
            return noErr;
        }
        self->pipeline_.render(output, frames);
        return noErr;
    }

    static OSStatus inputCallback(void* refCon, AudioUnitRenderActionFlags* flags,
                                  const AudioTimeStamp* timeStamp, UInt32 bus, UInt32 numFrames,
                                  AudioBufferList*) {
        auto* self = static_cast<IosAudioEngine*>(refCon);
        AudioUnit unit = self->ioUnit_.load(std::memory_order_acquire);
        if (!unit || numFrames == 0 || numFrames > MAX_IO_FRAMES) return noErr;

        AudioBufferList buffers{};
        buffers.mNumberBuffers = 1;
        buffers.mBuffers[0].mNumberChannels = MIC_CHANNELS;
        buffers.mBuffers[0].mDataByteSize = numFrames * MIC_CHANNELS * static_cast<UInt32>(sizeof(int16_t));
        buffers.mBuffers[0].mData = self->micInput_;
        OSStatus status = AudioUnitRender(unit, flags, timeStamp, bus, numFrames, &buffers);
        if (status != noErr) {
            if (++self->micRenderErrors_ <= 10) AB_LOGE("Microphone AudioUnitRender failed: %d", (int)status);
            return status;
        }
        if (!self->mic_.isOpen() || !self->captureActive_.load(std::memory_order_relaxed)) return noErr;
        self->receivedFrames_.store(true, std::memory_order_relaxed);
        self->mic_.push(self->micInput_, static_cast<int>(numFrames), MIC_CHANNELS,
                        self->micMuted_.load(std::memory_order_relaxed));
        return noErr;
    }

    std::recursive_mutex lifecycleMutex_;
    std::atomic<AudioComponentInstance> ioUnit_{nullptr};
    std::atomic<bool> playbackWanted_{false};
    std::atomic<bool> captureWanted_{false};
    std::atomic<bool> playbackActive_{false};
    std::atomic<bool> captureActive_{false};

    abclient::PlaybackPipeline pipeline_{"IO"};

    abclient::MicEncoder mic_{&sendEncryptedMic, nullptr};
    std::atomic<bool> micMuted_{false};
    std::atomic<bool> receivedFrames_{false};
    int16_t micInput_[MAX_IO_FRAMES * MIC_CHANNELS]{}; // input callback only
    uint32_t micRenderErrors_ = 0;
};

// --- Video session: fragment assembly, loss recovery, stats (decoded in Swift via VideoToolbox) ---

class VideoSession {
public:
    using Clock = std::chrono::steady_clock;

    struct Callbacks {
        std::function<void(uint32_t stream)> requestKeyframe;
        std::function<void(uint32_t stream)> stopStream;
        std::function<void(const std::string& json)> formatChanged;
    };

    explicit VideoSession(Callbacks callbacks) : callbacks_(std::move(callbacks)) {
        stats_.idle_ms = -1.0;
    }

    ab_video_stats stats() {
        std::lock_guard<std::mutex> lock(mutex_);
        ab_video_stats result = stats_;
        if (lastFragment_ != Clock::time_point{}) {
            result.idle_ms = ms(Clock::now() - lastFragment_);
        } else {
            result.idle_ms = -1.0;
        }
        return result;
    }

    // Repeating the current stream's request keeps what already arrived.
    void begin(uint32_t stream) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (active_ && stream == stream_) return;
        active_ = true;
        stats_ = {};
        stats_.idle_ms = -1.0;
        lastFragment_ = {};
        stream_ = stream;
        assembler_.reset(stream);
        format_ = {};
        lastKeyRequest_ = Clock::now(); // A new stream starts with a keyframe by itself.
    }

    // Returns the stream that was being watched, or 0.
    uint32_t end() {
        std::lock_guard<std::mutex> lock(mutex_);
        const uint32_t stream = active_ ? stream_ : 0;
        active_ = false;
        lastStop_ = Clock::now();
        return stream;
    }

    void recordDecoded(double decodeMs, double hostMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_) return;
        ++stats_.rendered;
        if (decodeMs >= 0.0) {
            const double alpha = stats_.decode_ms == 0.0 ? 1.0 : 0.1;
            stats_.decode_ms += (decodeMs - stats_.decode_ms) * alpha;
        }
        if (hostMs > 0.0) {
            const double alpha = stats_.host_ms == 0.0 ? 1.0 : 0.1;
            stats_.host_ms += (hostMs - stats_.host_ms) * alpha;
        }
    }

    void decoderError(uint32_t stream) {
        uint32_t keyStream = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!active_ || (stream != 0 && stream != stream_)) return;
            assembler_.requireKey();
            const auto now = Clock::now();
            if (now - lastKeyRequest_ > std::chrono::milliseconds(300)) {
                lastKeyRequest_ = now;
                ++stats_.recoveries;
                keyStream = stream_;
            }
        }
        if (keyStream) callbacks_.requestKeyframe(keyStream);
    }

    void feed(const uint8_t* data, size_t length) {
        if (length < VideoProtocol::fragmentHeader) return;
        std::string format;
        uint32_t keyStream = 0;
        uint32_t stop = 0;
        std::vector<VideoProtocol::Frame> ready;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto now = Clock::now();
            if (!active_) {
                if (now - lastStop_ > std::chrono::seconds(1)) {
                    lastStop_ = now;
                    stop = VideoProtocol::get32(data);
                }
            } else {
                lastFragment_ = now;
                stats_.bytes += length;
                assembler_.push(data, length, ready);
                for (const auto& frame : ready) {
                    const auto& i = frame.info;
                    if (i.width != format_.width || i.height != format_.height ||
                        i.sourceWidth != format_.sourceWidth || i.sourceHeight != format_.sourceHeight) {
                        format_ = i;
                        format = "{\"stream\":" + std::to_string(i.stream) +
                                 ",\"width\":" + std::to_string(i.width) +
                                 ",\"height\":" + std::to_string(i.height) +
                                 ",\"sourceWidth\":" + std::to_string(i.sourceWidth) +
                                 ",\"sourceHeight\":" + std::to_string(i.sourceHeight) + "}";
                    }
                }
                if (assembler_.waitingForKey() && now - lastKeyRequest_ > std::chrono::milliseconds(300)) {
                    lastKeyRequest_ = now;
                    ++stats_.recoveries;
                    keyStream = stream_;
                }
            }
        }
        if (!format.empty()) callbacks_.formatChanged(format);
        if (ab_video_frame_handler handler = g_videoFrameHandler.load()) {
            for (const auto& frame : ready) {
                const auto& i = frame.info;
                const double hostMs = i.age ? (i.age / 10.0) : 0.0;
                const int64_t arrivedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                    frame.arrived.time_since_epoch()).count();
                handler(i.stream, i.width, i.height, i.key, hostMs, arrivedUs,
                        frame.bytes.data(), frame.bytes.size());
            }
        }
        if (keyStream) callbacks_.requestKeyframe(keyStream);
        if (stop) callbacks_.stopStream(stop);
    }

private:
    template <class Duration> static double ms(Duration value) {
        return std::chrono::duration<double, std::milli>(value).count();
    }

    const Callbacks callbacks_;
    std::mutex mutex_;
    bool active_ = false;
    uint32_t stream_ = 0;
    VideoProtocol::Assembler assembler_;
    VideoProtocol::FrameInfo format_{};
    ab_video_stats stats_{};
    Clock::time_point lastKeyRequest_{}, lastStop_{}, lastFragment_{};
};

// --- Runtime (deterministic teardown: stop RemoteIO -> disconnect network -> close codecs) ---

class IosConnectionHost final : public abclient::ClientConnection::Host {
public:
    IosConnectionHost(IosAudioEngine& engine, VideoSession& video) : engine_(engine), video_(video) {}
    void onEvent(const char* method, const char* data) override { notifyDart(0, method, data); }
    void onSessionEvent(uint64_t generation, const char* method, const char* data) override {
        notifyDart(generation, method, data);
    }
    void onAudioPacket(const uint8_t* packet, int length) override { engine_.feedPacket(packet, length); }
    void onVideoFragment(const uint8_t* data, size_t length) override { video_.feed(data, length); }
    void onStreamSettings(const abclient::StreamSettings& settings) override {
        engine_.applyStreamSettings(settings);
    }
    void onWorkerThreadStart(Worker) override {
        // Highest non-realtime QoS so UI work doesn't delay packets into the jitter buffer.
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    }
private:
    IosAudioEngine& engine_;
    VideoSession& video_;
};

static void requestVideo(const VideoProtocol::Request& request);

struct IosRuntime {
    IosAudioEngine engine;
    VideoSession video{{
        [](uint32_t stream) {
            VideoProtocol::Request request;
            request.op = VideoProtocol::Op::Keyframe;
            request.stream = stream;
            requestVideo(request);
        },
        [](uint32_t stream) {
            VideoProtocol::Request request;
            request.op = VideoProtocol::Op::Stop;
            request.stream = stream;
            requestVideo(request);
        },
        [](const std::string& json) { notifyDart(0, "onVideoFormat", json.c_str()); }}};
    IosConnectionHost host;
    abclient::ClientConnection connection;

    IosRuntime()
        : host(engine, video),
          connection(
              host,
              // iOS blocks LAN traffic until the user allows Local Network access.
              abclient::ClientConnection::Options{
                  "Could not reach the PC. Check that Local Network access is on for AudioBridge Client "
                  "(Settings > Privacy & Security > Local Network) and that both devices are on the "
                  "same network."}) {}

    ~IosRuntime() {
        // Stop RemoteIO callbacks before tearing down the connection so inputCallback
        // cannot call enqueueMic() while ClientConnection is shutting down.
        engine.halt();
        video.end();
        connection.disconnect();
        engine.apply(false, false);
    }
};

static IosRuntime g_runtime;

// Mouse and controller input for the PC window being watched. Guarded by g_inputMutex
// because GameController callbacks and main-thread mouse/tick calls can interleave.
static std::mutex g_inputMutex;
static InputProtocol::Sender g_input;

static void sendEncryptedMic(const uint8_t* data, size_t len, void*) {
    g_runtime.connection.enqueueMic(data, len);
}

static void requestVideo(const VideoProtocol::Request& request) {
    g_runtime.connection.sendVideoRequest(request);
}

// --- C API ---

extern "C" {

void ab_set_event_handler(ab_event_handler handler) { g_eventHandler.store(handler); }

void ab_audio_halt(void) { g_runtime.engine.halt(); }
bool ab_audio_apply(bool playback, bool capture) { return g_runtime.engine.apply(playback, capture); }
bool ab_audio_suspend_capture(bool playback) { return g_runtime.engine.suspendCapture(playback); }
ab_audio_state ab_get_audio_state(void) { return g_runtime.engine.state(); }

void ab_player_feed(const uint8_t* data, int32_t length) {
    if (data && length > 0) g_runtime.engine.feedPacket(data, length);
}
void ab_player_set_muted(bool muted) { g_runtime.engine.setMuted(muted); }
void ab_player_set_volume(float volume) { g_runtime.engine.setVolume(volume); }
double ab_player_latency_ms(void) { return g_runtime.engine.getLatency(); }
float ab_player_output_peak(void) { return g_runtime.engine.getOutputPeakLevel(); }
void ab_mic_set_muted(bool muted) { g_runtime.engine.setMicMuted(muted); }

uint64_t ab_begin_network_op(void) { return g_runtime.connection.beginLifecycleOp(); }
uint64_t ab_current_network_op(void) { return g_runtime.connection.currentLifecycleOp(); }

char* ab_connect(const char* server_ip, int32_t server_port, const char* device_name,
                 const char* device_id, const char* psk_hex) {
    return ab_connect_gen(server_ip, server_port, device_name, device_id, psk_hex,
                          g_runtime.connection.beginLifecycleOp());
}
char* ab_connect_gen(const char* server_ip, int32_t server_port, const char* device_name,
                     const char* device_id, const char* psk_hex, uint64_t generation) {
    const std::string result = g_runtime.connection.connectWithGeneration(
        server_ip ? server_ip : "", server_port,
        device_name ? device_name : "",
        device_id ? device_id : "",
        psk_hex ? psk_hex : "",
        generation);
    return strdup(result.c_str());
}
void ab_free_string(char* value) { free(value); }
void ab_disconnect(void) { g_runtime.connection.disconnect(); }
void ab_disconnect_gen(uint64_t generation) { g_runtime.connection.disconnectWithGeneration(generation); }
void ab_send_control(int32_t command) { g_runtime.connection.sendControl(static_cast<uint8_t>(command)); }
bool ab_send_desktop_control(int32_t request, int32_t revision, int32_t command, int32_t value) {
    return g_runtime.connection.sendDesktopControl(static_cast<uint32_t>(request), static_cast<uint32_t>(revision),
                                                   static_cast<uint32_t>(command), value);
}
void ab_send_keepalive(void) { g_runtime.connection.sendKeepalive(); }
void ab_send_ping(void) { g_runtime.connection.sendPing(); }
double ab_get_rtt(void) { return g_runtime.connection.rttMs(); }
bool ab_is_connected(void) { return g_runtime.connection.isConnected(); }
bool ab_is_dtls_active(void) { return g_runtime.connection.isDtlsActive(); }

void ab_set_video_frame_handler(ab_video_frame_handler handler) {
    g_videoFrameHandler.store(handler);
}

int64_t ab_monotonic_us(void) {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void ab_video_record_decoded(double decode_ms, double host_ms) {
    g_runtime.video.recordDecoded(decode_ms, host_ms);
}

void ab_video_decoder_error(uint32_t stream) {
    g_runtime.video.decoderError(stream);
}

bool ab_send_video_request(int32_t op, int32_t quality, int32_t fps, int32_t keep,
                           int32_t kind, uint32_t source, uint32_t stream) {
    using namespace VideoProtocol;
    if (op < 0 || op > 255 || quality < 0 || quality > 255 || fps < 0 || fps > 255 ||
        keep < 0 || keep > 255 || kind < 0 || kind > 255) {
        return false;
    }
    uint8_t wire[requestSize]{};
    wire[0] = uint8_t(op);
    wire[1] = uint8_t(quality);
    wire[2] = uint8_t(kind);
    wire[3] = uint8_t(fps);
    wire[12] = uint8_t(keep);
    put32(wire + 4, source);
    put32(wire + 8, stream);
    Request request;
    if (!decode(wire, sizeof(wire), request)) return false;
    if (request.op == Op::Start) {
        {
            std::lock_guard<std::mutex> lock(g_inputMutex);
            // A repeated request must not restart the input's running totals.
            if (g_input.stream() != request.stream) g_input.begin(request.stream);
        }
        g_runtime.video.begin(request.stream);
    }
    if (request.op == Op::Stop) {
        {
            std::lock_guard<std::mutex> lock(g_inputMutex);
            g_input.begin(0);
        }
        g_runtime.video.end();
    }
    return g_runtime.connection.sendVideoRequest(request);
}

void ab_stop_video(void) {
    {
        std::lock_guard<std::mutex> lock(g_inputMutex);
        g_input.begin(0);
    }
    VideoProtocol::Request request;
    request.op = VideoProtocol::Op::Stop;
    request.stream = g_runtime.video.end();
    if (request.stream) requestVideo(request);
}

void ab_video_mouse(int32_t kind, int32_t a, int32_t b) {
    std::lock_guard<std::mutex> lock(g_inputMutex);
    if (!g_input.stream()) return;
    if (kind == 0) g_input.move(a, b);
    else if (kind == 1) g_input.scroll(a, b);
    else if (kind == 2 && a >= 0 && a < int32_t(InputProtocol::buttonCount))
        g_input.button(InputProtocol::Button(a), b != 0);
    else return;
    g_runtime.connection.sendInput(g_input);
}

void ab_video_gamepad(bool connected, uint16_t buttons, uint8_t left_trigger,
                      uint8_t right_trigger, int16_t left_x, int16_t left_y,
                      int16_t right_x, int16_t right_y) {
    std::lock_guard<std::mutex> lock(g_inputMutex);
    InputProtocol::Pad pad;
    pad.buttons = buttons;
    pad.leftTrigger = left_trigger;
    pad.rightTrigger = right_trigger;
    pad.leftX = left_x;
    pad.leftY = left_y;
    pad.rightX = right_x;
    pad.rightY = right_y;
    g_input.pad(connected, pad);
    if (g_input.stream()) g_runtime.connection.sendInput(g_input);
}

void ab_input_tick(void) {
    std::lock_guard<std::mutex> lock(g_inputMutex);
    if (g_input.due(InputProtocol::Sender::Clock::now())) g_runtime.connection.sendInput(g_input);
}

ab_video_stats ab_get_video_stats(void) {
    ab_video_stats s = g_runtime.video.stats();
    s.rtt_ms = g_runtime.connection.rttMs();
    return s;
}

} // extern "C"
