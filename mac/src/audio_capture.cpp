#include "audio_capture.h"
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

static constexpr OSStatus kCaptureConverterNoMoreInput = 0x6E6D6F72; // 'nmor'

struct CaptureConverterInput {
    const float* data = nullptr;
    UInt32 framesRemaining = 0;
    UInt32 channels = 2;
};

static OSStatus caCaptureConverterProc(AudioConverterRef, UInt32* ioNumberDataPackets,
                                       AudioBufferList* ioData, AudioStreamPacketDescription**,
                                       void* userData) {
    auto* st = static_cast<CaptureConverterInput*>(userData);
    if (st->framesRemaining == 0) {
        *ioNumberDataPackets = 0;
        return kCaptureConverterNoMoreInput;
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
    if (converter_) {
        AudioConverterDispose(converter_);
        converter_ = nullptr;
    }
    frameAccum_.clear();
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
    if (!au || !capture->converter_ || inNumberFrames == 0 ||
        inNumberFrames > AudioCapture::kMaxCaptureFrames) {
        return noErr;
    }

    const UInt32 ch = capture->hwClientFmt_.mChannelsPerFrame;
    AudioBufferList bufList;
    bufList.mNumberBuffers = 1;
    bufList.mBuffers[0].mDataByteSize = inNumberFrames * ch * static_cast<UInt32>(sizeof(float));
    bufList.mBuffers[0].mNumberChannels = ch;
    bufList.mBuffers[0].mData = capture->captureScratch_.data();

    OSStatus status = AudioUnitRender(au, ioActionFlags, inTimeStamp,
                                       inBusNumber, inNumberFrames, &bufList);
    if (status != noErr) return status;

    if (capture->callback_ && capture->running_) {
        // Convert from the device's native sample rate / channels into 48 kHz stereo float32
        // without signaling EOF when the callback's input buffer is exhausted.
        CaptureConverterInput input{capture->captureScratch_.data(), inNumberFrames, ch};
        const UInt32 capOutFrames = static_cast<UInt32>(capture->convertedBuf_.size() / 2);
        while (input.framesRemaining > 0) {
            UInt32 outFrames = capOutFrames;
            AudioBufferList outList;
            outList.mNumberBuffers = 1;
            outList.mBuffers[0].mNumberChannels = 2;
            outList.mBuffers[0].mDataByteSize = outFrames * 2 * static_cast<UInt32>(sizeof(float));
            outList.mBuffers[0].mData = capture->convertedBuf_.data();

            status = AudioConverterFillComplexBuffer(capture->converter_, &caCaptureConverterProc,
                                                     &input, &outFrames, &outList, nullptr);
            if (status != noErr && status != kCaptureConverterNoMoreInput) break;
            if (outFrames > 0) {
                const size_t newSamples = static_cast<size_t>(outFrames) * 2;
                capture->frameAccum_.insert(capture->frameAccum_.end(),
                                            capture->convertedBuf_.data(),
                                            capture->convertedBuf_.data() + newSamples);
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
            if (status == kCaptureConverterNoMoreInput || outFrames == 0) break;
        }
    }

    return noErr;
}

bool AudioCapture::start(FrameCallback callback) {
    if (running_) return false;
    cleanup();
    callback_ = callback;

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
        if (converter_) {
            AudioConverterDispose(converter_);
            converter_ = nullptr;
        }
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

    // Query device's native hardware input format so AUHAL runs at its native sample rate.
    AudioStreamBasicDescription hwFmt = {};
    UInt32 fmtSize = sizeof(hwFmt);
    status = AudioUnitGetProperty(au, kAudioUnitProperty_StreamFormat,
                                  kAudioUnitScope_Input, 1, &hwFmt, &fmtSize);
    if (status != noErr || hwFmt.mSampleRate <= 0.0 || hwFmt.mChannelsPerFrame == 0) {
        return failUnit("query hardware input format on", status);
    }

    const UInt32 capChannels = std::min<UInt32>(hwFmt.mChannelsPerFrame, kMaxCaptureChannels);
    deviceSampleRate_ = static_cast<uint32_t>(std::lround(hwFmt.mSampleRate));
    deviceChannels_ = capChannels;

    hwClientFmt_ = {};
    hwClientFmt_.mSampleRate = hwFmt.mSampleRate;
    hwClientFmt_.mFormatID = kAudioFormatLinearPCM;
    hwClientFmt_.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    hwClientFmt_.mBitsPerChannel = 32;
    hwClientFmt_.mChannelsPerFrame = capChannels;
    hwClientFmt_.mFramesPerPacket = 1;
    hwClientFmt_.mBytesPerFrame = capChannels * static_cast<UInt32>(sizeof(float));
    hwClientFmt_.mBytesPerPacket = hwClientFmt_.mBytesPerFrame;

    status = AudioUnitSetProperty(au, kAudioUnitProperty_StreamFormat,
                                  kAudioUnitScope_Output, 1, &hwClientFmt_, sizeof(hwClientFmt_));
    if (status != noErr) return failUnit("set stream format on", status);

    UInt32 maxFrames = kMaxCaptureFrames;
    status = AudioUnitSetProperty(au, kAudioUnitProperty_MaximumFramesPerSlice,
                                  kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));
    if (status != noErr) return failUnit("set max frames per slice on", status);

    // Convert from native hardware rate/channels to 48 kHz stereo float32 for Opus encoding.
    AudioStreamBasicDescription dstFmt = {};
    dstFmt.mSampleRate = 48000.0;
    dstFmt.mFormatID = kAudioFormatLinearPCM;
    dstFmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    dstFmt.mBitsPerChannel = 32;
    dstFmt.mChannelsPerFrame = 2;
    dstFmt.mFramesPerPacket = 1;
    dstFmt.mBytesPerFrame = 8;
    dstFmt.mBytesPerPacket = 8;

    status = AudioConverterNew(&hwClientFmt_, &dstFmt, &converter_);
    if (status != noErr || !converter_) return failUnit("create AudioConverter for", status);

    const double ratio = 48000.0 / std::max(8000.0, hwClientFmt_.mSampleRate);
    const size_t maxOutFrames = static_cast<size_t>(std::ceil(kMaxCaptureFrames * ratio)) + 128;
    captureScratch_.assign(static_cast<size_t>(kMaxCaptureFrames) * capChannels, 0.0f);
    convertedBuf_.assign(maxOutFrames * 2, 0.0f);
    frameAccum_.clear();
    frameAccum_.reserve((maxOutFrames + kChunkFrames) * 2);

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
        if (converter_) {
            AudioConverterDispose(converter_);
            converter_ = nullptr;
        }
        return false;
    }

    printf("Audio capture started (hw=%.0fHz %uch -> 48kHz stereo)\n",
           hwClientFmt_.mSampleRate, (unsigned)capChannels);
    return true;
}

void AudioCapture::stop() {
    running_ = false;
    if (audioUnit_) {
        AudioOutputUnitStop((AudioComponentInstance)audioUnit_);
    }
    frameAccum_.clear();
}
