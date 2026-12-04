// AudioBridge macOS client engine: independent CoreAudio DefaultOutput (playback) and
// HALOutput + AudioConverter (microphone) units, plus the C API that Swift calls.
// Protocol, jitter buffer, Opus/PCM decode and microphone encoding are shared with
// Android and iOS in common/client_*.h and common/client_connection.cpp.
#include "audiobridge_macos.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <os/log.h>
#include <pthread.h>
#include <pthread/qos.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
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

static void macLog(abclient::LogLevel level, const char* message) {
    os_log_with_type(OS_LOG_DEFAULT,
                     level == abclient::LogLevel::Error ? OS_LOG_TYPE_ERROR : OS_LOG_TYPE_DEFAULT,
                     "[AudioBridge] %{public}s", message);
}
[[maybe_unused]] static const bool g_logSinkInstalled = [] {
    abclient::setLogSink(macLog);
    return true;
}();

// --- Events to Dart ---

static std::atomic<ab_event_handler> g_eventHandler{nullptr};

static void notifyDart(uint64_t generation, const char* method, const char* data) {
    if (ab_event_handler handler = g_eventHandler.load()) handler(generation, method, data);
}

// Enqueue into the authenticated connection; never perform socket I/O on an audio thread.
static void sendEncryptedMic(const uint8_t* data, size_t len, void*);

// --- CoreAudio helpers ---

static constexpr UInt32 MAX_IO_FRAMES = 4096;
static constexpr UInt32 MAX_INPUT_CHANNELS = 16;

static AudioStreamBasicDescription pcm16Format(UInt32 channels, double sampleRate = SAMPLE_RATE) {
    AudioStreamBasicDescription format{};
    format.mSampleRate = sampleRate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    format.mChannelsPerFrame = channels;
    format.mBitsPerChannel = 16;
    format.mBytesPerFrame = static_cast<UInt32>(sizeof(int16_t)) * channels;
    format.mFramesPerPacket = 1;
    format.mBytesPerPacket = format.mBytesPerFrame;
    return format;
}

static AudioStreamBasicDescription float32Format(UInt32 channels, double sampleRate) {
    AudioStreamBasicDescription format{};
    format.mSampleRate = sampleRate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    format.mChannelsPerFrame = channels;
    format.mBitsPerChannel = 32;
    format.mBytesPerFrame = static_cast<UInt32>(sizeof(float)) * channels;
    format.mFramesPerPacket = 1;
    format.mBytesPerPacket = format.mBytesPerFrame;
    return format;
}

static AudioDeviceID getDefaultDevice(AudioObjectPropertySelector selector) {
    AudioDeviceID deviceId = kAudioObjectUnknown;
    UInt32 size = sizeof(deviceId);
    AudioObjectPropertyAddress prop{selector, kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &prop, 0, nullptr, &size, &deviceId) != noErr) {
        return kAudioObjectUnknown;
    }
    return deviceId;
}

static bool deviceHasInputStreams(AudioDeviceID deviceId) {
    AudioObjectPropertyAddress prop{kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput,
                                    kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    return AudioObjectGetPropertyDataSize(deviceId, &prop, 0, nullptr, &size) == noErr && size > 0;
}

static UInt32 deviceTransportType(AudioDeviceID deviceId) {
    UInt32 transport = 0;
    UInt32 size = sizeof(transport);
    AudioObjectPropertyAddress prop{kAudioDevicePropertyTransportType, kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(deviceId, &prop, 0, nullptr, &size, &transport) != noErr) {
        return 0;
    }
    return transport;
}

static AudioDeviceID findInputDeviceByTransport(bool builtIn, bool bluetooth) {
    AudioObjectPropertyAddress listProp{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                        kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &listProp, 0, nullptr, &size) != noErr ||
        size == 0) {
        return kAudioObjectUnknown;
    }
    std::vector<AudioDeviceID> devices(size / sizeof(AudioDeviceID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &listProp, 0, nullptr, &size,
                                   devices.data()) != noErr) {
        return kAudioObjectUnknown;
    }
    for (AudioDeviceID dev : devices) {
        if (!deviceHasInputStreams(dev)) continue;
        const UInt32 t = deviceTransportType(dev);
        if (builtIn && t == kAudioDeviceTransportTypeBuiltIn) return dev;
        if (bluetooth &&
            (t == kAudioDeviceTransportTypeBluetooth || t == kAudioDeviceTransportTypeBluetoothLE)) {
            return dev;
        }
    }
    return kAudioObjectUnknown;
}

static double queryDefaultOutputLatencyMs() {
    const AudioDeviceID dev = getDefaultDevice(kAudioHardwarePropertyDefaultOutputDevice);
    if (dev == kAudioObjectUnknown) return 0.0;

    Float64 sampleRate = SAMPLE_RATE;
    UInt32 size = sizeof(sampleRate);
    AudioObjectPropertyAddress rateProp{kAudioDevicePropertyNominalSampleRate,
                                        kAudioObjectPropertyScopeOutput,
                                        kAudioObjectPropertyElementMain};
    AudioObjectGetPropertyData(dev, &rateProp, 0, nullptr, &size, &sampleRate);
    if (sampleRate <= 0.0) sampleRate = SAMPLE_RATE;

    auto readU32 = [&](AudioObjectPropertySelector sel) -> UInt32 {
        UInt32 val = 0;
        UInt32 sz = sizeof(val);
        AudioObjectPropertyAddress p{sel, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain};
        return AudioObjectGetPropertyData(dev, &p, 0, nullptr, &sz, &val) == noErr ? val : 0;
    };

    const UInt32 devLatency = readU32(kAudioDevicePropertyLatency);
    const UInt32 safetyOffset = readU32(kAudioDevicePropertySafetyOffset);
    const UInt32 bufferFrames = readU32(kAudioDevicePropertyBufferFrameSize);
    return (static_cast<double>(devLatency + safetyOffset + bufferFrames) / sampleRate) * 1000.0;
}

static float querySystemOutputVolume() {
    const AudioDeviceID dev = getDefaultDevice(kAudioHardwarePropertyDefaultOutputDevice);
    if (dev == kAudioObjectUnknown) return 1.0f;

    Float32 vol = 1.0f;
    UInt32 size = sizeof(vol);
    AudioObjectPropertyAddress mainProp{kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
                                        kAudioObjectPropertyScopeOutput,
                                        kAudioObjectPropertyElementMain};
    if (AudioObjectHasProperty(dev, &mainProp) &&
        AudioObjectGetPropertyData(dev, &mainProp, 0, nullptr, &size, &vol) == noErr) {
        return std::clamp(static_cast<float>(vol), 0.0f, 1.0f);
    }

    // Fallback to channel 1 scalar volume if the device lacks VirtualMainVolume.
    AudioObjectPropertyAddress chProp{kAudioDevicePropertyVolumeScalar,
                                      kAudioObjectPropertyScopeOutput, 1};
    size = sizeof(vol);
    if (AudioObjectHasProperty(dev, &chProp) &&
        AudioObjectGetPropertyData(dev, &chProp, 0, nullptr, &size, &vol) == noErr) {
        return std::clamp(static_cast<float>(vol), 0.0f, 1.0f);
    }
    return 1.0f;
}

// --- CoreAudio playback + capture engine ---

class MacAudioEngine {
public:
    ~MacAudioEngine() {
        stopCapture();
        stopPlayback();
    }

    bool startPlayback() {
        std::lock_guard<std::recursive_mutex> lk(playbackMutex_);
        teardownPlaybackLocked();

        if (!pipeline_.isOpen() && !pipeline_.open()) {
            AB_LOGE("Failed to open playback pipeline");
            return false;
        }

        AudioComponentDescription desc{};
        desc.componentType = kAudioUnitType_Output;
        desc.componentSubType = kAudioUnitSubType_DefaultOutput;
        desc.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
        if (!comp) {
            AB_LOGE("DefaultOutput AudioComponent not found");
            return false;
        }

        AudioComponentInstance unit = nullptr;
        OSStatus status = AudioComponentInstanceNew(comp, &unit);
        if (status != noErr || !unit) {
            AB_LOGE("DefaultOutput AudioComponentInstanceNew failed: %d", (int)status);
            return false;
        }

        auto fail = [&](const char* step, OSStatus err) {
            AB_LOGE("DefaultOutput %s failed: %d", step, (int)err);
            AudioComponentInstanceDispose(unit);
            return false;
        };

        // DefaultOutput automatically converts from our 48 kHz stereo PCM16 format to the
        // current system default output device's hardware format and follows device switches.
        AudioStreamBasicDescription clientFmt = pcm16Format(PLAYBACK_CHANNELS, SAMPLE_RATE);
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                                      kAudioUnitScope_Input, 0, &clientFmt, sizeof(clientFmt));
        if (status != noErr) return fail("stream format", status);

        UInt32 maxFrames = MAX_IO_FRAMES;
        AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice,
                             kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));

        AURenderCallbackStruct cb{};
        cb.inputProc = &MacAudioEngine::renderCallback;
        cb.inputProcRefCon = this;
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback,
                                      kAudioUnitScope_Input, 0, &cb, sizeof(cb));
        if (status != noErr) return fail("render callback", status);

        status = AudioUnitInitialize(unit);
        if (status != noErr) return fail("initialize", status);

        pipeline_.resetCursor();
        outputUnit_.store(unit);
        playbackActive_.store(true);

        status = AudioOutputUnitStart(unit);
        if (status != noErr) {
            playbackActive_.store(false);
            outputUnit_.store(nullptr);
            AudioUnitUninitialize(unit);
            return fail("start", status);
        }

        pipeline_.trimPreStartBacklog();
        AB_LOGI("CoreAudio DefaultOutput started (48kHz stereo, latency=%.1fms)",
                queryDefaultOutputLatencyMs());
        return true;
    }

    void stopPlayback() {
        std::lock_guard<std::recursive_mutex> lk(playbackMutex_);
        teardownPlaybackLocked();
        pipeline_.close();
    }

    // Return: 0 = ok, 1 = NO_HANDSET_MIC, 2 = failed, 3 = NO_BLUETOOTH_MIC
    int32_t startCapture(const char* micSource) {
        std::lock_guard<std::recursive_mutex> lk(captureMutex_);
        teardownCaptureLocked();
        captureWanted_.store(false);
        mic_.close();

        const std::string source = micSource ? micSource : "auto";
        AudioDeviceID deviceId = kAudioObjectUnknown;
        if (source == "phone") {
            deviceId = findInputDeviceByTransport(/*builtIn=*/true, /*bluetooth=*/false);
            if (deviceId == kAudioObjectUnknown) {
                AB_LOGE("Built-in microphone not found");
                return 1;
            }
        } else if (source == "bluetooth") {
            deviceId = findInputDeviceByTransport(/*builtIn=*/false, /*bluetooth=*/true);
            if (deviceId == kAudioObjectUnknown) {
                AB_LOGE("Bluetooth microphone not found");
                return 3;
            }
        } else {
            deviceId = getDefaultDevice(kAudioHardwarePropertyDefaultInputDevice);
        }

        if (deviceId == kAudioObjectUnknown) {
            AB_LOGE("No macOS CoreAudio input device available");
            return 2;
        }

        if (!mic_.isOpen() && !mic_.open()) {
            AB_LOGE("Failed to open MicEncoder");
            return 2;
        }

        AudioComponentDescription desc{};
        desc.componentType = kAudioUnitType_Output;
        desc.componentSubType = kAudioUnitSubType_HALOutput;
        desc.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
        if (!comp) {
            AB_LOGE("HALOutput AudioComponent not found");
            mic_.close();
            return 2;
        }

        AudioComponentInstance unit = nullptr;
        OSStatus status = AudioComponentInstanceNew(comp, &unit);
        if (status != noErr || !unit) {
            AB_LOGE("HALOutput AudioComponentInstanceNew failed: %d", (int)status);
            mic_.close();
            return 2;
        }

        auto fail = [&](const char* step, OSStatus err) -> int32_t {
            AB_LOGE("HALOutput %s failed: %d (device=%u)", step, (int)err, (unsigned)deviceId);
            if (converter_) {
                AudioConverterDispose(converter_);
                converter_ = nullptr;
            }
            AudioComponentInstanceDispose(unit);
            captureWanted_.store(false);
            mic_.close();
            return 2;
        };

        UInt32 enableInput = 1;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                      kAudioUnitScope_Input, 1, &enableInput, sizeof(enableInput));
        if (status != noErr) return fail("enable input", status);

        UInt32 disableOutput = 0;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                      kAudioUnitScope_Output, 0, &disableOutput, sizeof(disableOutput));
        if (status != noErr) return fail("disable output", status);

        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice,
                                      kAudioUnitScope_Global, 0, &deviceId, sizeof(deviceId));
        if (status != noErr) return fail("set input device", status);

        // Query the device's native input format (rate + channel count).
        AudioStreamBasicDescription hwFmt{};
        UInt32 fmtSize = sizeof(hwFmt);
        status = AudioUnitGetProperty(unit, kAudioUnitProperty_StreamFormat,
                                      kAudioUnitScope_Input, 1, &hwFmt, &fmtSize);
        if (status != noErr || hwFmt.mSampleRate <= 0.0 || hwFmt.mChannelsPerFrame == 0) {
            return fail("query hardware input format", status);
        }

        const UInt32 capChannels = std::min<UInt32>(hwFmt.mChannelsPerFrame, MAX_INPUT_CHANNELS);
        captureFormat_ = float32Format(capChannels, hwFmt.mSampleRate);
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                                      kAudioUnitScope_Output, 1, &captureFormat_, sizeof(captureFormat_));
        if (status != noErr) return fail("set capture client format", status);

        UInt32 maxFrames = MAX_IO_FRAMES;
        AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice,
                             kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));

        // Build AudioConverter from (hwSampleRate, capChannels, float32) -> (48 kHz, mono, int16).
        AudioStreamBasicDescription dstFmt = pcm16Format(MIC_CHANNELS, SAMPLE_RATE);
        status = AudioConverterNew(&captureFormat_, &dstFmt, &converter_);
        if (status != noErr || !converter_) return fail("AudioConverterNew", status);

        // Pre-allocate real-time callback buffers (no heap allocations on audio thread).
        captureBuf_.assign(static_cast<size_t>(MAX_IO_FRAMES) * capChannels, 0.0f);
        const double ratio = static_cast<double>(SAMPLE_RATE) / std::max(8000.0, captureFormat_.mSampleRate);
        const size_t maxOutFrames = static_cast<size_t>(std::ceil(MAX_IO_FRAMES * ratio)) + 128;
        convertedMicBuf_.assign(maxOutFrames * MIC_CHANNELS, 0);

        AURenderCallbackStruct cb{};
        cb.inputProc = &MacAudioEngine::inputCallback;
        cb.inputProcRefCon = this;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_SetInputCallback,
                                      kAudioUnitScope_Global, 1, &cb, sizeof(cb));
        if (status != noErr) return fail("input callback", status);

        status = AudioUnitInitialize(unit);
        if (status != noErr) return fail("initialize", status);

        mic_.resetAccumulator();
        receivedFrames_.store(false);
        micRenderErrors_ = 0;
        inputUnit_.store(unit);
        captureWanted_.store(true);
        captureActive_.store(true);

        status = AudioOutputUnitStart(unit);
        if (status != noErr) {
            captureActive_.store(false);
            captureWanted_.store(false);
            inputUnit_.store(nullptr);
            AudioUnitUninitialize(unit);
            return fail("start", status);
        }

        AB_LOGI("CoreAudio HALOutput capture started: device=%u, rate=%.0f, ch=%u -> 48kHz mono",
                (unsigned)deviceId, captureFormat_.mSampleRate, (unsigned)capChannels);
        return 0;
    }

    void stopCapture() {
        std::lock_guard<std::recursive_mutex> lk(captureMutex_);
        teardownCaptureLocked();
        captureWanted_.store(false);
        mic_.close();
        micMuted_.store(false);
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
        std::unique_lock<std::recursive_mutex> lk(playbackMutex_, std::try_to_lock);
        if (!lk.owns_lock() || !playbackActive_.load()) return;
        pipeline_.decode(data, length);
    }

private:
    // Private non-zero OSStatus signaling "no more input frames right now" without
    // telling AudioConverterFillComplexBuffer that the stream reached EOF.
    static constexpr OSStatus kConverterNoMoreInput = 0x6E6D6F72; // 'nmor'

    struct ConverterInputState {
        const float* data = nullptr;
        UInt32 framesRemaining = 0;
        UInt32 channels = 1;
    };

    static OSStatus converterInputProc(AudioConverterRef, UInt32* ioNumberDataPackets,
                                       AudioBufferList* ioData, AudioStreamPacketDescription**,
                                       void* userData) {
        auto* st = static_cast<ConverterInputState*>(userData);
        if (st->framesRemaining == 0) {
            *ioNumberDataPackets = 0;
            return kConverterNoMoreInput;
        }
        const UInt32 toProvide = std::min(*ioNumberDataPackets, st->framesRemaining);
        ioData->mNumberBuffers = 1;
        ioData->mBuffers[0].mNumberChannels = st->channels;
        ioData->mBuffers[0].mDataByteSize = toProvide * st->channels * static_cast<UInt32>(sizeof(float));
        ioData->mBuffers[0].mData = const_cast<float*>(st->data);
        st->data += static_cast<size_t>(toProvide) * st->channels;
        st->framesRemaining -= toProvide;
        *ioNumberDataPackets = toProvide;
        return noErr;
    }

    void teardownPlaybackLocked() {
        AudioComponentInstance unit = outputUnit_.load();
        if (!unit) return;
        AudioOutputUnitStop(unit);
        playbackActive_.store(false);
        AudioUnitUninitialize(unit);
        AudioComponentInstanceDispose(unit);
        outputUnit_.store(nullptr);
        pipeline_.resetCursor();
        AB_LOGI("CoreAudio DefaultOutput stopped");
    }

    void teardownCaptureLocked() {
        AudioComponentInstance unit = inputUnit_.load();
        if (unit) {
            AudioOutputUnitStop(unit);
            captureActive_.store(false);
            AudioUnitUninitialize(unit);
            AudioComponentInstanceDispose(unit);
            inputUnit_.store(nullptr);
        }
        if (converter_) {
            AudioConverterDispose(converter_);
            converter_ = nullptr;
        }
        receivedFrames_.store(false);
        mic_.resetAccumulator();
    }

    static OSStatus renderCallback(void* refCon, AudioUnitRenderActionFlags* flags,
                                   const AudioTimeStamp*, UInt32, UInt32 numFrames,
                                   AudioBufferList* ioData) {
        auto* self = static_cast<MacAudioEngine*>(refCon);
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
        auto* self = static_cast<MacAudioEngine*>(refCon);
        AudioUnit unit = self->inputUnit_.load(std::memory_order_acquire);
        if (!unit || !self->converter_ || numFrames == 0 || numFrames > MAX_IO_FRAMES) return noErr;

        const UInt32 ch = self->captureFormat_.mChannelsPerFrame;
        AudioBufferList inBuffers{};
        inBuffers.mNumberBuffers = 1;
        inBuffers.mBuffers[0].mNumberChannels = ch;
        inBuffers.mBuffers[0].mDataByteSize = numFrames * ch * static_cast<UInt32>(sizeof(float));
        inBuffers.mBuffers[0].mData = self->captureBuf_.data();

        OSStatus status = AudioUnitRender(unit, flags, timeStamp, bus, numFrames, &inBuffers);
        if (status != noErr) {
            if (++self->micRenderErrors_ <= 10) {
                AB_LOGE("macOS mic AudioUnitRender failed: %d", (int)status);
            }
            return status;
        }
        if (!self->mic_.isOpen() || !self->captureActive_.load(std::memory_order_relaxed)) return noErr;

        ConverterInputState state{self->captureBuf_.data(), numFrames, ch};
        const UInt32 capacityFrames = static_cast<UInt32>(self->convertedMicBuf_.size() / MIC_CHANNELS);
        const bool micMuted = self->micMuted_.load(std::memory_order_relaxed);
        while (state.framesRemaining > 0) {
            UInt32 outFrames = capacityFrames;
            AudioBufferList outBuffers{};
            outBuffers.mNumberBuffers = 1;
            outBuffers.mBuffers[0].mNumberChannels = MIC_CHANNELS;
            outBuffers.mBuffers[0].mDataByteSize = outFrames * MIC_CHANNELS * static_cast<UInt32>(sizeof(int16_t));
            outBuffers.mBuffers[0].mData = self->convertedMicBuf_.data();

            status = AudioConverterFillComplexBuffer(self->converter_, &MacAudioEngine::converterInputProc,
                                                     &state, &outFrames, &outBuffers, nullptr);
            if (status != noErr && status != kConverterNoMoreInput) break;
            if (outFrames > 0) {
                self->receivedFrames_.store(true, std::memory_order_relaxed);
                self->mic_.push(self->convertedMicBuf_.data(), static_cast<int>(outFrames), MIC_CHANNELS, micMuted);
            }
            if (status == kConverterNoMoreInput || outFrames == 0) break;
        }
        return noErr;
    }

    std::recursive_mutex playbackMutex_;
    std::recursive_mutex captureMutex_;
    std::atomic<AudioComponentInstance> outputUnit_{nullptr};
    std::atomic<AudioComponentInstance> inputUnit_{nullptr};
    std::atomic<bool> playbackActive_{false};
    std::atomic<bool> captureWanted_{false};
    std::atomic<bool> captureActive_{false};

    abclient::PlaybackPipeline pipeline_{"MacIO"};
    abclient::MicEncoder mic_{&sendEncryptedMic, nullptr};
    std::atomic<bool> micMuted_{false};
    std::atomic<bool> receivedFrames_{false};

    AudioStreamBasicDescription captureFormat_{};
    AudioConverterRef converter_ = nullptr;
    std::vector<float> captureBuf_;
    std::vector<int16_t> convertedMicBuf_;
    uint32_t micRenderErrors_ = 0;
};

// --- Runtime (deterministic teardown: stop capture -> disconnect network -> stop playback) ---

class MacConnectionHost final : public abclient::ClientConnection::Host {
public:
    explicit MacConnectionHost(MacAudioEngine& engine) : engine_(engine) {}
    void onEvent(const char* method, const char* data) override { notifyDart(0, method, data); }
    void onSessionEvent(uint64_t generation, const char* method, const char* data) override {
        notifyDart(generation, method, data);
    }
    void onAudioPacket(const uint8_t* packet, int length) override { engine_.feedPacket(packet, length); }
    void onStreamSettings(const abclient::StreamSettings& settings) override {
        engine_.applyStreamSettings(settings);
    }
    void onWorkerThreadStart(Worker) override {
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    }
private:
    MacAudioEngine& engine_;
};

struct MacRuntime {
    MacAudioEngine engine;
    MacConnectionHost host;
    abclient::ClientConnection connection;

    MacRuntime()
        : host(engine),
          connection(
              host,
              abclient::ClientConnection::Options{
                  "Could not reach the PC. Check that Local Network access is on for AudioBridge Client "
                  "(System Settings > Privacy & Security > Local Network) and that both devices are on "
                  "the same network."}) {}

    ~MacRuntime() {
        // Stop mic capture first so inputCallback cannot call enqueueMic() during disconnect;
        // then disconnect so recvLoop cannot call feedPacket() while playback stops.
        engine.stopCapture();
        connection.disconnect();
        engine.stopPlayback();
    }
};

static MacRuntime g_runtime;

static void sendEncryptedMic(const uint8_t* data, size_t len, void*) {
    g_runtime.connection.enqueueMic(data, len);
}

// --- C API ---

extern "C" {

void ab_set_event_handler(ab_event_handler handler) { g_eventHandler.store(handler); }

bool ab_player_start(void) { return g_runtime.engine.startPlayback(); }
void ab_player_stop(void) { g_runtime.engine.stopPlayback(); }
void ab_player_feed(const uint8_t* data, int32_t length) {
    if (data && length > 0) g_runtime.engine.feedPacket(data, length);
}
void ab_player_set_muted(bool muted) { g_runtime.engine.setMuted(muted); }
void ab_player_set_volume(float volume) { g_runtime.engine.setVolume(volume); }
double ab_player_latency_ms(void) { return g_runtime.engine.getLatency(); }
double ab_player_output_latency_ms(void) { return queryDefaultOutputLatencyMs(); }
float ab_player_system_volume(void) { return querySystemOutputVolume(); }
float ab_player_output_peak(void) { return g_runtime.engine.getOutputPeakLevel(); }

int32_t ab_mic_start(const char* mic_source) { return g_runtime.engine.startCapture(mic_source); }
void ab_mic_stop(void) { g_runtime.engine.stopCapture(); }
void ab_mic_set_muted(bool muted) { g_runtime.engine.setMicMuted(muted); }

ab_audio_state ab_get_audio_state(void) { return g_runtime.engine.state(); }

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

} // extern "C"
