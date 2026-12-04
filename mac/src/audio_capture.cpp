#include "audio_capture.h"
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <cstdio>
#include <cstring>

static std::wstring utf8ToWide(const std::string& s) {
    std::wstring ws;
    ws.reserve(s.size());
    for (unsigned char c : s) ws += (wchar_t)c;
    return ws;
}

static std::string wideToUtf8(const std::wstring& ws) {
    std::string s;
    s.reserve(ws.size());
    for (wchar_t wc : ws) {
        if (wc < 0x80) s += (char)wc;
        else s += '?';
    }
    return s;
}

AudioCapture::AudioCapture() {}

AudioCapture::~AudioCapture() {
    stop();
    cleanup();
}

std::vector<AudioDeviceInfo> AudioCapture::getDevices() {
    std::vector<AudioDeviceInfo> devices;

    AudioObjectPropertyAddress prop = {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    UInt32 dataSize = 0;
    OSStatus status = AudioObjectGetPropertyDataSize(
        kAudioObjectSystemObject, &prop, 0, nullptr, &dataSize);
    if (status != noErr) return devices;

    int deviceCount = dataSize / sizeof(AudioDeviceID);
    std::vector<AudioDeviceID> deviceIds(deviceCount);

    status = AudioObjectGetPropertyData(
        kAudioObjectSystemObject, &prop, 0, nullptr, &dataSize, deviceIds.data());
    if (status != noErr) return devices;

    for (AudioDeviceID devId : deviceIds) {
        // Check if device has input streams
        AudioObjectPropertyAddress streamProp = {
            kAudioDevicePropertyStreams,
            kAudioDevicePropertyScopeInput,
            kAudioObjectPropertyElementMain
        };

        UInt32 streamSize = 0;
        status = AudioObjectGetPropertyDataSize(devId, &streamProp, 0, nullptr, &streamSize);
        if (status != noErr || streamSize == 0) continue;

        // Get device name
        CFStringRef nameRef = nullptr;
        UInt32 nameSize = sizeof(nameRef);
        AudioObjectPropertyAddress nameProp = {
            kAudioObjectPropertyName,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        status = AudioObjectGetPropertyData(devId, &nameProp, 0, nullptr, &nameSize, &nameRef);
        if (status != noErr || !nameRef) continue;

        char nameBuf[256];
        CFStringGetCString(nameRef, nameBuf, sizeof(nameBuf), kCFStringEncodingUTF8);
        CFRelease(nameRef);

        AudioDeviceInfo info;
        info.id = utf8ToWide(std::to_string(devId));
        info.name = utf8ToWide(nameBuf);
        devices.push_back(info);
    }

    return devices;
}

bool AudioCapture::initialize(const std::wstring& deviceId) {
    if (!deviceId.empty()) {
        try {
            deviceId_ = std::stoul(wideToUtf8(deviceId));
        } catch (...) {
            deviceId_ = 0;
        }
    }

    if (deviceId_ == 0) {
        // Get default input device
        AudioObjectPropertyAddress prop = {
            kAudioHardwarePropertyDefaultInputDevice,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        UInt32 size = sizeof(deviceId_);
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &prop, 0, nullptr, &size, &deviceId_);
    }

    if (deviceId_ == 0) {
        printf("No input device found\n");
        return false;
    }

    printf("Using input device ID: %u\n", deviceId_);
    return true;
}

void AudioCapture::cleanup() {
    stop();
    if (audioUnit_) {
        AudioComponentInstance au = (AudioComponentInstance)audioUnit_;
        AudioUnitUninitialize(au);
        AudioComponentInstanceDispose(au);
        audioUnit_ = nullptr;
    }
}

// CoreAudio input callback
OSStatus caInputCallback(void* inRefCon,
                         AudioUnitRenderActionFlags* ioActionFlags,
                         const AudioTimeStamp* inTimeStamp,
                         UInt32 inBusNumber,
                         UInt32 inNumberFrames,
                         AudioBufferList* ioData) {
    AudioCapture* capture = (AudioCapture*)inRefCon;
    AudioComponentInstance au = (AudioComponentInstance)capture->audioUnit_;
    if (!au || inNumberFrames == 0 || inNumberFrames > AudioCapture::kMaxCaptureFrames) {
        return noErr;
    }

    AudioBufferList bufList;
    bufList.mNumberBuffers = 1;
    bufList.mBuffers[0].mDataByteSize = inNumberFrames * 2 * sizeof(float); // stereo
    bufList.mBuffers[0].mNumberChannels = 2;
    bufList.mBuffers[0].mData = capture->captureScratch_.data();

    OSStatus status = AudioUnitRender(au, ioActionFlags, inTimeStamp,
                                       inBusNumber, inNumberFrames, &bufList);
    if (status != noErr) return status;

    if (capture->callback_ && capture->running_) {
        // Accumulate arbitrary CoreAudio callback sizes (e.g. 128, 256, 512 frames)
        // and emit complete 480-frame (10 ms @ 48 kHz) stereo chunks without dropping remainders.
        const size_t newSamples = static_cast<size_t>(inNumberFrames) * 2;
        capture->frameAccum_.insert(capture->frameAccum_.end(),
                                    capture->captureScratch_.data(),
                                    capture->captureScratch_.data() + newSamples);
        constexpr size_t chunkSamples = static_cast<size_t>(AudioCapture::kChunkFrames) * 2;
        size_t offset = 0;
        while (capture->frameAccum_.size() - offset >= chunkSamples) {
            capture->callback_(capture->frameAccum_.data() + offset, AudioCapture::kChunkFrames);
            offset += chunkSamples;
        }
        if (offset > 0) {
            capture->frameAccum_.erase(capture->frameAccum_.begin(),
                                       capture->frameAccum_.begin() + static_cast<ptrdiff_t>(offset));
        }
    }

    return noErr;
}

bool AudioCapture::start(FrameCallback callback) {
    if (running_) return false;
    cleanup();
    callback_ = callback;
    captureScratch_.assign(static_cast<size_t>(kMaxCaptureFrames) * 2, 0.0f);
    frameAccum_.clear();
    frameAccum_.reserve((static_cast<size_t>(kMaxCaptureFrames) + kChunkFrames) * 2);

    // Set up AudioUnit for input
    AudioComponentDescription desc = {
        kAudioUnitType_Output,
        kAudioUnitSubType_HALOutput,
        kAudioUnitManufacturer_Apple,
        0, 0
    };

    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (!comp) {
        printf("Failed to find HAL output component\n");
        return false;
    }

    AudioComponentInstance au = nullptr;
    OSStatus status = AudioComponentInstanceNew(comp, &au);
    if (status != noErr || !au) {
        printf("Failed to create audio unit: %d\n", (int)status);
        return false;
    }
    auto failUnit = [&](const char* step, OSStatus err) {
        printf("Failed to %s audio unit: %d\n", step, (int)err);
        AudioComponentInstanceDispose(au);
        audioUnit_ = nullptr;
        return false;
    };

    // Enable input, disable output
    UInt32 enableIO = 1;
    status = AudioUnitSetProperty(au, kAudioOutputUnitProperty_EnableIO,
                                  kAudioUnitScope_Input, 1, &enableIO, sizeof(enableIO));
    if (status != noErr) return failUnit("enable input on", status);
    enableIO = 0;
    status = AudioUnitSetProperty(au, kAudioOutputUnitProperty_EnableIO,
                                  kAudioUnitScope_Output, 0, &enableIO, sizeof(enableIO));
    if (status != noErr) return failUnit("disable output on", status);

    // Set device
    status = AudioUnitSetProperty(au, kAudioOutputUnitProperty_CurrentDevice,
                                  kAudioUnitScope_Global, 0, &deviceId_, sizeof(deviceId_));
    if (status != noErr) return failUnit("select device on", status);

    // Set format: 48kHz stereo float
    AudioStreamBasicDescription fmt = {};
    fmt.mSampleRate = 48000;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    fmt.mBitsPerChannel = 32;
    fmt.mChannelsPerFrame = 2;
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerFrame = 8;
    fmt.mBytesPerPacket = 8;

    status = AudioUnitSetProperty(au, kAudioUnitProperty_StreamFormat,
                                  kAudioUnitScope_Output, 1, &fmt, sizeof(fmt));
    if (status != noErr) return failUnit("set stream format on", status);

    UInt32 maxFrames = kMaxCaptureFrames;
    AudioUnitSetProperty(au, kAudioUnitProperty_MaximumFramesPerSlice,
                         kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));

    // Set callback
    AURenderCallbackStruct callbackStruct;
    callbackStruct.inputProc = caInputCallback;
    callbackStruct.inputProcRefCon = this;
    status = AudioUnitSetProperty(au, kAudioOutputUnitProperty_SetInputCallback,
                                  kAudioUnitScope_Global, 0, &callbackStruct, sizeof(callbackStruct));
    if (status != noErr) return failUnit("set input callback on", status);

    status = AudioUnitInitialize(au);
    if (status != noErr) return failUnit("initialize", status);

    audioUnit_ = au;
    running_ = true;

    status = AudioOutputUnitStart(au);
    if (status != noErr) {
        printf("Failed to start audio unit: %d\n", (int)status);
        running_ = false;
        AudioUnitUninitialize(au);
        AudioComponentInstanceDispose(au);
        audioUnit_ = nullptr;
        return false;
    }

    printf("Audio capture started (48kHz stereo)\n");
    return true;
}

void AudioCapture::stop() {
    running_ = false;
    if (audioUnit_) {
        AudioOutputUnitStop((AudioComponentInstance)audioUnit_);
    }
    frameAccum_.clear();
}
