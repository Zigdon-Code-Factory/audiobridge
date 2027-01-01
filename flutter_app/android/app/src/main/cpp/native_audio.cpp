// AudioBridge Android engine: Oboe playback and microphone streams plus the JNI bridge.
// The protocol, jitter buffer, decoding/rendering and microphone encoding are shared
// with iOS in common/client_*.h; this file owns only Android audio devices and JNI.
#include <jni.h>
#include <android/log.h>
#include <oboe/Oboe.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <pthread.h>
#include <sys/resource.h>

#include "client_connection.h"
#include "client_log.h"
#include "client_mic.h"
#include "client_playback.h"
#include "video_decoder.h"

#include <android/native_window_jni.h>

#define LOG_TAG "AudioBridge"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

using abclient::MIC_CHANNELS;
using abclient::PLAYBACK_CHANNELS;
using abclient::SAMPLE_RATE;

static void androidLog(abclient::LogLevel level, const char* message) {
    __android_log_write(level == abclient::LogLevel::Error ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO,
                        LOG_TAG, message);
}

class AudioPlayer : public oboe::AudioStreamDataCallback, public oboe::AudioStreamErrorCallback {
public:
    bool isRunning() const { return running_.load(); }
    bool isMuted() const { return pipeline_.isMuted(); }
    float volume() const { return pipeline_.volume(); }
    float systemVolume() const { return systemVolume_.load(); }

    void setMuted(bool muted) { pipeline_.setMuted(muted); }
    void setVolume(float vol) { pipeline_.setVolume(vol); }
    void setSystemVolume(float vol) { systemVolume_.store(vol < 0.0f ? 0.0f : (vol > 1.0f ? 1.0f : vol)); }

    void applyStreamSettings(const abclient::StreamSettings& settings) {
        pipeline_.setJitterTargetMs(settings.jitterMs);
        pipeline_.setPacketFrames(settings.frameSamples);
    }

    void setVoiceCommunication(bool enabled) {
        {
            std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
            if (voiceCommunication_.load() == enabled) return;
            voiceCommunication_.store(enabled);
            if (!wanted_.load()) return;
            stopStreamLocked();
        }
        restartWithRetry(enabled);
    }

    bool start() {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        if (running_) return true;
        wanted_ = true;
        if (!startStreamLocked()) {
            wanted_ = false;
            return false;
        }
        return true;
    }

    void stop() {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        wanted_ = false;
        stopStreamLocked();
    }

private:
    bool startStreamLocked() {
        if (running_) return true;
        if (!pipeline_.open()) return false;

        // AAudio applies Android volume after this callback, including exclusive MMAP.
        // Apply only the independent app gain in our callback.
        // While Bluetooth SCO / self-managed Telecom call is active, use VoiceCommunication
        // so Android's PlaybackActivityMonitor does not mute playback for the active call
        // and hardware volume keys control the active voice stream.
        const bool voiceComm = voiceCommunication_.load(std::memory_order_relaxed);
        oboe::AudioStreamBuilder builder;
        builder.setDirection(oboe::Direction::Output)
               ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
               ->setSharingMode(voiceComm ? oboe::SharingMode::Shared : oboe::SharingMode::Exclusive)
               ->setFormat(oboe::AudioFormat::I16)
               ->setChannelCount(PLAYBACK_CHANNELS)
               ->setSampleRate(SAMPLE_RATE)
               ->setDataCallback(this)
               ->setErrorCallback(this)
               ->setUsage(voiceComm ? oboe::Usage::VoiceCommunication : oboe::Usage::Media)
               ->setContentType(oboe::ContentType::Music);

        std::shared_ptr<oboe::AudioStream> newStream;
        oboe::Result result = builder.openStream(newStream);
        if (result != oboe::Result::OK || !newStream) {
            LOGE("Failed to open stream: %s", oboe::convertToText(result));
            pipeline_.close();
            return false;
        }

        const bool exclusiveGranted = (newStream->getSharingMode() == oboe::SharingMode::Exclusive);
        isExclusiveMmap_.store(exclusiveGranted, std::memory_order_relaxed);

        // Pin active AAudio ring buffer threshold:
        // - Exclusive MMAP (48-frame 1.0ms burst): 3x burst = 144 frames (3.0ms) gives 2.0ms of
        //   SCHED_FIFO scheduling slack for zero XRuns while halving output latency vs Shared!
        // - Shared MMAP (96-frame 2.0ms burst): 2x burst = 192 frames (4.0ms).
        int32_t burst = newStream->getFramesPerBurst();
        if (burst > 0) {
            int32_t targetBuf = (burst <= 48)
                ? std::max<int32_t>(burst * 3, 144)
                : std::max<int32_t>(burst * 2, 144);
            int32_t cap = newStream->getBufferCapacityInFrames();
            if (cap > 0 && targetBuf > cap) targetBuf = cap;
            newStream->setBufferSizeInFrames(targetBuf);
        }

        {
            std::lock_guard<std::mutex> lock(streamMutex_);
            stream_ = newStream;
        }

        // Trim any packets accumulated while AAudioStreamBuilder_openStream() was opening
        pipeline_.trimPreStartBacklog();

        running_ = true;
        result = newStream->requestStart();
        if (result != oboe::Result::OK) {
            running_ = false;
            LOGE("Failed to start stream: %s", oboe::convertToText(result));
            {
                std::lock_guard<std::mutex> lock(streamMutex_);
                stream_.reset();
            }
            newStream->close();
            pipeline_.close();
            return false;
        }

        LOGI("Audio player started: api=%s, usage=%s, perf=%d, sharing=%s, rate=%d, burst=%d, bufSize=%d, cap=%d",
             newStream->getAudioApi() == oboe::AudioApi::AAudio ? "AAudio" : "OpenSLES",
             voiceComm ? "VOICE_COMM" : "MEDIA",
             (int)newStream->getPerformanceMode(),
             exclusiveGranted ? "EXCLUSIVE" : "SHARED",
             newStream->getSampleRate(),
             newStream->getFramesPerBurst(),
             newStream->getBufferSizeInFrames(),
             newStream->getBufferCapacityInFrames());
        return true;
    }

    void stopStreamLocked() {
        running_ = false;
        isExclusiveMmap_.store(false, std::memory_order_relaxed);
        std::shared_ptr<oboe::AudioStream> oldStream;
        {
            std::lock_guard<std::mutex> lock(streamMutex_);
            oldStream = std::move(stream_);
        }
        if (oldStream) {
            oldStream->requestStop();
            oldStream->close();
            oldStream.reset();
        }
        pipeline_.close();
    }

    void restartWithRetry(bool expectedVoiceComm, bool checkVoiceComm = true) {
        for (int attempt = 0; attempt < 6; ++attempt) {
            {
                std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
                if (!wanted_.load() || running_.load()) return;
                if (checkVoiceComm && voiceCommunication_.load() != expectedVoiceComm) return;
                if (startStreamLocked()) {
                    if (attempt > 0) {
                        LOGI("Audio player restarted after %d attempt(s)", attempt + 1);
                    }
                    return;
                }
            }
            if (attempt < 5) {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
            }
        }
        LOGE("Audio player failed to restart after route/usage change");
    }

public:
    void feedPacket(const uint8_t* data, int length) {
        // Serialize decoder lifetime with start/stop without blocking the receive
        // worker during device teardown. The real-time output callback never takes this lock.
        std::unique_lock<std::recursive_mutex> lifecycle(lifecycleMutex_, std::try_to_lock);
        if (!lifecycle.owns_lock() || !running_) return;
        pipeline_.decode(data, length);
    }

    double getLatency() const { return pipeline_.latencyMs(); }

    double getOutputBufferMs() const {
        if (!running_.load(std::memory_order_relaxed)) return 0.0;
        std::shared_ptr<oboe::AudioStream> s;
        {
            std::lock_guard<std::mutex> lock(streamMutex_);
            s = stream_;
        }
        if (!s) return 0.0;
        auto latResult = s->calculateLatencyMillis();
        if (latResult) {
            double ms = latResult.value();
            if (ms > 0.0 && ms < 500.0) {
                return ms;
            }
        }
        int32_t rate = s->getSampleRate();
        if (rate <= 0) rate = SAMPLE_RATE;
        return s->getBufferSizeInFrames() * 1000.0 / rate;
    }

    float getOutputPeakLevel() const { return pipeline_.outputPeakLevel(); }

    // Oboe callback
    oboe::DataCallbackResult onAudioReady(
            oboe::AudioStream* stream,
            void* audioData,
            int32_t numFrames) override {
        if (pipeline_.render(static_cast<int16_t*>(audioData), numFrames)) {
            const int32_t xruns = stream ? stream->getXRunCount().value() : 0;
            LOGI("[OBOE] Stream: sharing=%s, xruns=%d",
                 isExclusiveMmap_.load(std::memory_order_relaxed) ? "EXCL" : "SHRD", xruns);
        }
        return oboe::DataCallbackResult::Continue;
    }

    // Oboe error callback — handle device disconnection
    void onErrorAfterClose(oboe::AudioStream* stream, oboe::Result error) override {
        if (error == oboe::Result::ErrorDisconnected) {
            LOGI("Audio device disconnected, restarting stream...");
            // Restart on a new thread — callbacks must not block
            std::thread([this, stream]() {
                {
                    std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
                    {
                        std::lock_guard<std::mutex> lock(streamMutex_);
                        if (!wanted_.load() || !running_ || stream_.get() != stream) return;
                    }
                    stopStreamLocked();
                }
                restartWithRetry(false, false);
            }).detach();
        } else {
            LOGE("Audio stream error: %s", oboe::convertToText(error));
        }
    }

private:
    abclient::PlaybackPipeline pipeline_{"OBOE"};
    std::recursive_mutex lifecycleMutex_;
    mutable std::mutex streamMutex_;
    std::shared_ptr<oboe::AudioStream> stream_;
    std::atomic<bool> running_{false};
    std::atomic<bool> wanted_{false};
    std::atomic<bool> voiceCommunication_{false};
    std::atomic<bool> isExclusiveMmap_{false};
    std::atomic<float> systemVolume_{1.0f};
};

// --- AudioRecorder (Microphone to PC) ---

// Enqueue into the authenticated connection; never perform socket I/O on Oboe.
static void sendEncryptedMic(const uint8_t* data, size_t len, void*);

class AudioRecorder : public oboe::AudioStreamDataCallback, public oboe::AudioStreamErrorCallback {
public:
    bool isRunning() const { return running_.load(); }
    bool isRequested() const { return wanted_.load(); }
    bool isCapturing() const { return running_.load() && receivedFrames_.load(); }
    bool isMuted() const { return muted_.load(); }
    // Soft mute: the stream stays open (Bluetooth route and background mic access are kept)
    // and silence is sent instead of the microphone signal.
    void setMuted(bool muted) { muted_.store(muted); }
    void setFrameSizeMs(int frameSizeMs) { mic_.setFrameSizeMs(frameSizeMs); }

    // Requested by the app: keep the microphone running until stopRequested().
    // Retries briefly if Bluetooth SCO or another route change disconnects the stream mid-start.
    uint64_t prepareStart(int inputDeviceId, bool muted) {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        inputDeviceId_ = inputDeviceId;
        muted_ = muted;
        wanted_ = true;
        return ++requestToken_;
    }

    bool startRequested(uint64_t token, const char* serverIp, int serverPort) {
        for (int attempt = 0; attempt < 6; ++attempt) {
            {
                std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
                if (!wanted_.load() || requestToken_.load() != token) return false;
                if (start(serverIp, serverPort)) {
                    if (attempt > 0) {
                        LOGI("Recording stream started after %d attempt(s)", attempt + 1);
                    }
                    return true;
                }
            }
            if (attempt < 5) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        }
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        if (requestToken_.load() == token) {
            wanted_ = false;
        }
        return false;
    }

    void stopRequested(uint64_t onlyForToken = 0) {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        if (onlyForToken && requestToken_.load() != onlyForToken) return;
        ++requestToken_;
        wanted_ = false;
        muted_ = false;
        stop();
    }

    bool start(const char* serverIp, int serverPort) {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        if (running_) return true;
        // Save connection info for restart on device change
        serverIp_ = serverIp;
        serverPort_ = serverPort;

        if (!mic_.open()) return false;

        oboe::AudioStreamBuilder builder;
        builder.setDirection(oboe::Direction::Input)
               ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
               ->setSharingMode(oboe::SharingMode::Shared)
               ->setFormat(oboe::AudioFormat::I16)
               ->setChannelCount(MIC_CHANNELS)
               ->setSampleRate(SAMPLE_RATE)
               ->setInputPreset(oboe::InputPreset::Unprocessed)
               ->setDataCallback(this)
               ->setErrorCallback(this);
        if (inputDeviceId_ != oboe::Unspecified) {
            builder.setDeviceId(inputDeviceId_);
            if (oboe::AudioStreamBuilder::isAAudioSupported()) builder.setAudioApi(oboe::AudioApi::AAudio);
        }

        oboe::Result result = builder.openStream(stream_);
        if (result != oboe::Result::OK) {
            LOGE("Failed to open recording stream: %s", oboe::convertToText(result));
            mic_.close();
            return false;
        }

        if (inputDeviceId_ != oboe::Unspecified && stream_->getDeviceId() != inputDeviceId_) {
            LOGE("Requested handset input %d, Android opened %d", inputDeviceId_, stream_->getDeviceId());
            stream_->close();
            stream_.reset();
            mic_.close();
            return false;
        }
        int32_t burst = stream_->getFramesPerBurst();
        if (burst > 0) {
            int32_t targetBuf = std::max<int32_t>(burst * 2, 96);
            int32_t cap = stream_->getBufferCapacityInFrames();
            if (cap > 0 && targetBuf > cap) targetBuf = cap;
            stream_->setBufferSizeInFrames(targetBuf);
        }

        // Verify actual channel count matches what we requested
        actualChannels_ = stream_->getChannelCount();
        if (actualChannels_ != MIC_CHANNELS) {
            LOGI("Requested %d channels, got %d — will adapt", MIC_CHANNELS, actualChannels_);
        }

        receivedFrames_ = false;
        running_ = true;
        result = stream_->requestStart();
        if (result != oboe::Result::OK) {
            running_ = false;
            LOGE("Failed to start recording stream: %s", oboe::convertToText(result));
            stream_->close();
            stream_.reset();
            mic_.close();
            return false;
        }

        LOGI("Audio recording started to %s:%d (deviceId=%d, channels=%d, burst=%d, bufSize=%d)",
             serverIp, serverPort, stream_->getDeviceId(), actualChannels_,
             stream_->getFramesPerBurst(), stream_->getBufferSizeInFrames());
        return true;
    }

    void stop() {
        std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
        running_ = false;
        if (stream_) {
            stream_->requestStop();
            stream_->close();
            stream_.reset();
        }
        mic_.close();
        LOGI("Audio recording stopped");
    }

    oboe::DataCallbackResult onAudioReady(
            oboe::AudioStream* stream,
            void* audioData,
            int32_t numFrames) override {
        if (!running_ || !mic_.isOpen()) {
            return oboe::DataCallbackResult::Stop;
        }
        if (numFrames > 0) receivedFrames_.store(true, std::memory_order_relaxed);
        mic_.push(static_cast<const int16_t*>(audioData), numFrames, actualChannels_,
                  muted_.load(std::memory_order_relaxed));
        return oboe::DataCallbackResult::Continue;
    }

    void onErrorAfterClose(oboe::AudioStream* stream, oboe::Result error) override {
        // Any stream error (route change, Bluetooth SCO switch, audio server restart) reopens
        // the microphone for as long as the app wants it, retrying until it succeeds.
        LOGI("Recording stream ended (%s), reopening...", oboe::convertToText(error));
        const auto token = requestToken_.load();
        std::thread([this, stream, token]() {
            {
                std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
                if (requestToken_.load() != token || stream_.get() != stream) return;
                stop();
                if (!wanted_) return;
            }
            // A later request owns its own start/recovery and input route.
            for (int attempt = 0; ; ++attempt) {
                {
                    std::lock_guard<std::recursive_mutex> lifecycle(lifecycleMutex_);
                    if (requestToken_.load() != token || !wanted_ || running_ || serverIp_.empty()) return;
                    if (start(serverIp_.c_str(), serverPort_)) {
                        LOGI("Recording stream reopened after %d attempt(s)", attempt + 1);
                        return;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(
                    attempt < 5 ? 200 : (attempt < 30 ? 1000 : 2000)));
            }
        }).detach();
    }

private:
    abclient::MicEncoder mic_{&sendEncryptedMic, nullptr};
    std::recursive_mutex lifecycleMutex_;
    std::shared_ptr<oboe::AudioStream> stream_;
    std::atomic<bool> running_{false};
    std::atomic<bool> muted_{false};
    std::atomic<bool> wanted_{false};   // written under lifecycleMutex_
    std::atomic<bool> receivedFrames_{false};
    int inputDeviceId_ = oboe::Unspecified;
    std::atomic<uint64_t> requestToken_{0};
    int actualChannels_ = MIC_CHANNELS;
    std::string serverIp_;
    int serverPort_ = 0;
};

// --- Runtime (deterministic teardown: stop recorder -> disconnect network -> stop player) ---

// Forward reference for JNI callback
static JavaVM* g_jvm = nullptr;
static std::mutex g_activityMutex;
static jobject g_mainActivity = nullptr;

static void notifyDart(uint64_t generation, const char* method, const char* data) {
    if (!g_jvm) return;
    JNIEnv* env = nullptr;
    bool attached = false;
    if (g_jvm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        if (g_jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    }
    // Pin the recipient while holding the same lock used to replace/delete
    // its global reference. Never hold the lock while calling Java.
    jobject activity = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_activityMutex);
        if (g_mainActivity) activity = env->NewLocalRef(g_mainActivity);
    }
    if (activity) {
        jclass cls = env->GetObjectClass(activity);
        jmethodID mid = cls ? env->GetMethodID(cls, "onNativeEvent",
            "(JLjava/lang/String;Ljava/lang/String;)V") : nullptr;
        if (mid) {
            jstring jMethod = env->NewStringUTF(method);
            jstring jData = jMethod ? env->NewStringUTF(data) : nullptr;
            if (jMethod && jData) {
                env->CallVoidMethod(activity, mid, static_cast<jlong>(generation), jMethod, jData);
            }
            env->DeleteLocalRef(jMethod);
            env->DeleteLocalRef(jData);
        } else {
            LOGE("notifyDart: MainActivity.onNativeEvent not found");
        }
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(activity);
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        LOGE("notifyDart: JNI callback failed");
    }
    if (attached) g_jvm->DetachCurrentThread();
}

static void requestVideo(const VideoProtocol::Request& request);

class AndroidConnectionHost final : public abclient::ClientConnection::Host {
public:
    AndroidConnectionHost(AudioPlayer& player, AudioRecorder& recorder, VideoDecoder& video)
        : player_(player), recorder_(recorder), video_(video) {}
    void onEvent(const char* method, const char* data) override { notifyDart(0, method, data); }
    void onSessionEvent(uint64_t generation, const char* method, const char* data) override {
        notifyDart(generation, method, data);
    }
    void onAudioPacket(const uint8_t* packet, int length) override { player_.feedPacket(packet, length); }
    void onVideoFragment(const uint8_t* data, size_t length) override { video_.feed(data, length); }
    void onStreamSettings(const abclient::StreamSettings& settings) override {
        if (settings.frameMsValid) recorder_.setFrameSizeMs(settings.frameMs);
        player_.applyStreamSettings(settings);
    }
    void onWorkerThreadStart(Worker worker) override {
        if (worker != Worker::Receive) return;
        // Boost receive thread priority to AUDIO level (-16) so Android's scheduler
        // doesn't preempt us for 50-100ms during a UI frame, causing packet gaps.
        struct sched_param sp;
        sp.sched_priority = 0;
        if (pthread_setschedparam(pthread_self(), SCHED_RR, &sp) != 0) {
            // SCHED_RR requires CAP_SYS_NICE, fall back to nice value
            setpriority(PRIO_PROCESS, 0, -16); // ANDROID_PRIORITY_AUDIO
        }
    }
private:
    AudioPlayer& player_;
    AudioRecorder& recorder_;
    VideoDecoder& video_;
};

struct AndroidRuntime {
    AudioPlayer player;
    AudioRecorder recorder;
    VideoDecoder video{{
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
    AndroidConnectionHost host;
    abclient::ClientConnection connection;

    AndroidRuntime() : host(player, recorder, video), connection(host) {}
    ~AndroidRuntime() {
        recorder.stopRequested(0);
        connection.disconnect();
        player.stop();
    }
};

static AndroidRuntime g_runtime;
static AudioPlayer& g_player = g_runtime.player;
static AudioRecorder& g_recorder = g_runtime.recorder;
static abclient::ClientConnection& g_connection = g_runtime.connection;

static void sendEncryptedMic(const uint8_t* data, size_t len, void*) {
    g_connection.enqueueMic(data, len);
}

static void requestVideo(const VideoProtocol::Request& request) {
    g_connection.sendVideoRequest(request);
}

// Mouse and controller input for the PC window being watched. Main thread only.
static InputProtocol::Sender g_input;

// Save JVM reference for JNI callbacks
JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
    g_jvm = vm;
    abclient::setLogSink(androidLog);
    LOGI("JNI_OnLoad: native_audio loaded");
    return JNI_VERSION_1_6;
}

extern "C" {

// Only the UI thread manages the callback recipient, independently of
// connection/audio workers. A late worker cannot restore a destroyed activity.
JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeRegisterActivity(
        JNIEnv* env, jobject thiz) {
    std::lock_guard<std::mutex> lock(g_activityMutex);
    if (g_mainActivity && env->IsSameObject(g_mainActivity, thiz)) return;
    jobject replacement = env->NewGlobalRef(thiz);
    if (!replacement) return;
    if (g_mainActivity) env->DeleteGlobalRef(g_mainActivity);
    g_mainActivity = replacement;
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeUnregisterActivity(
        JNIEnv* env, jobject thiz) {
    std::lock_guard<std::mutex> lock(g_activityMutex);
    // Destruction of a previous activity must not clear its replacement.
    if (g_mainActivity && env->IsSameObject(g_mainActivity, thiz)) {
        env->DeleteGlobalRef(g_mainActivity);
        g_mainActivity = nullptr;
    }
}

JNIEXPORT jboolean JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeStartAudio(
        JNIEnv*, jobject) {
    return g_player.start() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeStopAudio(
        JNIEnv* env, jobject thiz) {
    g_player.stop();
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeFeedAudio(
        JNIEnv* env, jobject thiz, jbyteArray data) {
    jsize len = env->GetArrayLength(data);
    jbyte* bytes = env->GetByteArrayElements(data, nullptr);
    g_player.feedPacket(reinterpret_cast<const uint8_t*>(bytes), len);
    env->ReleaseByteArrayElements(data, bytes, JNI_ABORT);
}

JNIEXPORT jdouble JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeGetLatency(
        JNIEnv* env, jobject thiz) {
    return g_player.getLatency();
}

JNIEXPORT jboolean JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeStartRecording(
        JNIEnv* env, jobject thiz, jlong token, jstring serverIp, jint port) {

    const char* ipStr = env->GetStringUTFChars(serverIp, nullptr);
    bool result = g_recorder.startRequested(token, ipStr, port);
    env->ReleaseStringUTFChars(serverIp, ipStr);

    if (result) {
        LOGI("Audio recorder successfully started");
    }

    return result ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jlong JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativePrepareRecording(
        JNIEnv*, jobject, jint inputDeviceId, jboolean muted) {
    return g_recorder.prepareStart(inputDeviceId, muted == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeStopRecording(
        JNIEnv* env, jobject thiz, jlong token) {
    g_recorder.stopRequested(token);
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_NativeMic_setMuted(JNIEnv*, jobject, jboolean muted) {
    g_recorder.setMuted(muted == JNI_TRUE);
}

JNIEXPORT jint JNICALL
Java_com_audiobridge_audiobridge_NativeMic_stateFlags(JNIEnv*, jobject) {
    if (!g_recorder.isRequested()) return 0;
    return 1 | (g_recorder.isCapturing() ? 2 : 0) | (g_recorder.isMuted() ? 4 : 0);
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSetMuted(
        JNIEnv* env, jobject thiz, jboolean muted) {
    g_player.setMuted(muted == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSetVolume(
        JNIEnv* env, jobject thiz, jfloat volume) {
    g_player.setVolume(volume);
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSetSystemVolume(
        JNIEnv* env, jobject thiz, jfloat volume) {
    g_player.setSystemVolume(volume);
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSetVoiceCommunication(
        JNIEnv* env, jobject thiz, jboolean enabled) {
    g_player.setVoiceCommunication(enabled == JNI_TRUE);
}

JNIEXPORT jdoubleArray JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeGetAudioState(JNIEnv* env, jobject) {
    jdouble values[] = {g_player.isRunning() ? 1.0 : 0.0, g_player.isMuted() ? 1.0 : 0.0,
                       g_player.volume(), g_player.systemVolume()};
    jdoubleArray result = env->NewDoubleArray(4);
    if (result) env->SetDoubleArrayRegion(result, 0, 4, values);
    return result;
}

JNIEXPORT jdoubleArray JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeGetLatencyBreakdown(
        JNIEnv* env, jobject thiz) {
    jdoubleArray result = env->NewDoubleArray(2);
    double values[2] = {
        g_player.getLatency(),        // [0] jitter buffer ms
        g_player.getOutputBufferMs()  // [1] output buffer ms
    };
    env->SetDoubleArrayRegion(result, 0, 2, values);
    return result;
}

JNIEXPORT jfloat JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeGetOutputPeakLevel(
        JNIEnv* env, jobject thiz) {
    return g_player.getOutputPeakLevel();
}

JNIEXPORT jfloat JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeGetInputPeakLevel(
        JNIEnv* env, jobject thiz) {
    return 0.0f;
}

// --- ConnectionManager JNI ---

JNIEXPORT jlong JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeBeginNetworkOp(
        JNIEnv*, jobject) {
    return static_cast<jlong>(g_connection.beginLifecycleOp());
}

JNIEXPORT jlong JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeCurrentNetworkOp(
        JNIEnv*, jobject) {
    return static_cast<jlong>(g_connection.currentLifecycleOp());
}

JNIEXPORT jstring JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeConnectGen(
        JNIEnv* env, jobject, jstring serverIp, jint serverPort,
        jstring deviceName, jstring deviceId, jstring pskHex, jlong generation) {
    const char* ip = env->GetStringUTFChars(serverIp, nullptr);
    const char* name = env->GetStringUTFChars(deviceName, nullptr);
    const char* id = env->GetStringUTFChars(deviceId, nullptr);
    const char* psk = env->GetStringUTFChars(pskHex, nullptr);

    std::string result = g_connection.connectWithGeneration(
        ip, serverPort, name, id, psk, static_cast<uint64_t>(generation));

    env->ReleaseStringUTFChars(serverIp, ip);
    env->ReleaseStringUTFChars(deviceName, name);
    env->ReleaseStringUTFChars(deviceId, id);
    env->ReleaseStringUTFChars(pskHex, psk);

    return env->NewStringUTF(result.c_str());
}

JNIEXPORT jstring JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeConnect(
        JNIEnv* env, jobject thiz, jstring serverIp, jint serverPort,
        jstring deviceName, jstring deviceId, jstring pskHex) {
    return Java_com_audiobridge_audiobridge_MainActivity_nativeConnectGen(
        env, thiz, serverIp, serverPort, deviceName, deviceId, pskHex,
        static_cast<jlong>(g_connection.beginLifecycleOp()));
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeDisconnect(
        JNIEnv*, jobject) {
    g_connection.disconnect();
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeDisconnectGen(
        JNIEnv*, jobject, jlong generation) {
    g_connection.disconnectWithGeneration(static_cast<uint64_t>(generation));
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSendControl(
        JNIEnv* env, jobject thiz, jint cmd) {
    g_connection.sendControl((uint8_t)cmd);
}

JNIEXPORT jboolean JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSendDesktopControl(
        JNIEnv*, jobject, jint request, jint revision, jint command, jint value) {
    return g_connection.sendDesktopControl(uint32_t(request), uint32_t(revision), uint32_t(command), value);
}

JNIEXPORT jboolean JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSendVideoRequest(
        JNIEnv*, jobject, jint op, jint quality, jint fps, jint keep, jint kind, jlong source, jlong stream) {
    using namespace VideoProtocol;
    uint8_t wire[requestSize]{};
    wire[0] = uint8_t(op);
    wire[1] = uint8_t(quality);
    wire[2] = uint8_t(kind);
    wire[3] = uint8_t(fps);
    wire[12] = uint8_t(keep);
    put32(wire + 4, uint32_t(source));
    put32(wire + 8, uint32_t(stream));
    Request request;
    if (!decode(wire, sizeof(wire), request)) return JNI_FALSE;
    if (request.op == Op::Start) {
        // A repeated request must not restart the input's running totals.
        if (g_input.stream() != request.stream) g_input.begin(request.stream);
        g_runtime.video.begin(request.stream);
    }
    if (request.op == Op::Stop) {
        g_input.begin(0);
        g_runtime.video.end();
    }
    return g_connection.sendVideoRequest(request) ? JNI_TRUE : JNI_FALSE;
}

// For a screen that goes away without the app closing the viewer first.
JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeStopVideo(JNIEnv*, jobject) {
    g_input.begin(0);
    VideoProtocol::Request request;
    request.op = VideoProtocol::Op::Stop;
    request.stream = g_runtime.video.end();
    if (request.stream) requestVideo(request);
}

// kind 0: movement (a, b), 1: scrolling (a, b), 2: button a, pressed when b is not 0.
JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeMouse(JNIEnv*, jobject, jint kind, jint a, jint b) {
    if (!g_input.stream()) return;
    if (kind == 0) g_input.move(a, b);
    else if (kind == 1) g_input.scroll(a, b);
    else if (kind == 2 && a >= 0 && a < jint(InputProtocol::buttonCount)) g_input.button(InputProtocol::Button(a), b != 0);
    else return;
    g_connection.sendInput(g_input);
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeGamepad(
        JNIEnv*, jobject, jboolean connected, jint buttons, jint leftTrigger, jint rightTrigger,
        jint leftX, jint leftY, jint rightX, jint rightY) {
    InputProtocol::Pad pad;
    pad.buttons = uint16_t(buttons);
    pad.leftTrigger = uint8_t(leftTrigger);
    pad.rightTrigger = uint8_t(rightTrigger);
    pad.leftX = int16_t(leftX);
    pad.leftY = int16_t(leftY);
    pad.rightX = int16_t(rightX);
    pad.rightY = int16_t(rightY);
    g_input.pad(connected, pad);
    if (g_input.stream()) g_connection.sendInput(g_input);
}

// Called regularly while input is in use; repeats it against packet loss.
JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeInputTick(JNIEnv*, jobject) {
    if (g_input.due(InputProtocol::Sender::Clock::now())) g_connection.sendInput(g_input);
}

JNIEXPORT jdoubleArray JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeVideoStats(JNIEnv* env, jobject) {
    const auto s = g_runtime.video.stats();
    const jdouble values[] = {double(s.rendered), double(s.bytes), double(s.recoveries), s.hostMs, s.decodeMs,
                              s.idleMs, g_connection.rttMs()};
    jdoubleArray result = env->NewDoubleArray(7);
    if (result) env->SetDoubleArrayRegion(result, 0, 7, values);
    return result;
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSetVideoSurface(
        JNIEnv* env, jobject, jobject surface, jint width, jint height) {
    g_runtime.video.setSurface(surface ? ANativeWindow_fromSurface(env, surface) : nullptr, width, height);
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSendKeepalive(
        JNIEnv* env, jobject thiz) {
    g_connection.sendKeepalive();
}

JNIEXPORT void JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeSendPing(
        JNIEnv* env, jobject thiz) {
    g_connection.sendPing();
}

JNIEXPORT jdouble JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeGetRtt(
        JNIEnv* env, jobject thiz) {
    return g_connection.rttMs();
}

JNIEXPORT jboolean JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeIsConnected(
        JNIEnv* env, jobject thiz) {
    return g_connection.isConnected() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_audiobridge_audiobridge_MainActivity_nativeIsDtlsActive(
        JNIEnv* env, jobject thiz) {
    return g_connection.isDtlsActive() ? JNI_TRUE : JNI_FALSE;
}

} // extern "C"
