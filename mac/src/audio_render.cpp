#include "audio_render.h"
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

static constexpr OSStatus kRenderConverterNoMoreInput = 0x6E6D6F72; // 'nmor'

struct RenderConverterInput {
    const float* data = nullptr;
    UInt32 framesRemaining = 0;
};

static OSStatus caRenderConverterProc(AudioConverterRef, UInt32* ioNumberDataPackets,
                                      AudioBufferList* ioData, AudioStreamPacketDescription**,
                                      void* userData) {
    auto* st = static_cast<RenderConverterInput*>(userData);
    if (st->framesRemaining == 0) {
        *ioNumberDataPackets = 0;
        return kRenderConverterNoMoreInput;
    }
    const UInt32 toProvide = std::min(*ioNumberDataPackets, st->framesRemaining);
    ioData->mNumberBuffers = 1;
    ioData->mBuffers[0].mNumberChannels = 1;
    ioData->mBuffers[0].mDataByteSize = toProvide * static_cast<UInt32>(sizeof(float));
    ioData->mBuffers[0].mData = const_cast<float*>(st->data);
    st->data += toProvide;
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

AudioRender::AudioRender() {}

AudioRender::~AudioRender() {
    stop();
    cleanup();
}

std::vector<std::pair<std::wstring, std::wstring>> AudioRender::getDevices() {
    std::vector<std::pair<std::wstring, std::wstring>> devices;

    AudioObjectPropertyAddress prop = {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    UInt32 dataSize = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &prop, 0, nullptr, &dataSize) != noErr)
        return devices;

    int deviceCount = dataSize / sizeof(AudioDeviceID);
    std::vector<AudioDeviceID> deviceIds(deviceCount);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &prop, 0, nullptr, &dataSize, deviceIds.data()) != noErr)
        return devices;

    for (AudioDeviceID devId : deviceIds) {
        // Check if device has output streams
        AudioObjectPropertyAddress streamProp = {
            kAudioDevicePropertyStreams,
            kAudioDevicePropertyScopeOutput,
            kAudioObjectPropertyElementMain
        };

        UInt32 streamSize = 0;
        if (AudioObjectGetPropertyDataSize(devId, &streamProp, 0, nullptr, &streamSize) != noErr || streamSize == 0)
            continue;

        CFStringRef nameRef = nullptr;
        UInt32 nameSize = sizeof(nameRef);
        AudioObjectPropertyAddress nameProp = {
            kAudioObjectPropertyName,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        if (AudioObjectGetPropertyData(devId, &nameProp, 0, nullptr, &nameSize, &nameRef) != noErr || !nameRef)
            continue;

        char nameBuf[256];
        CFStringGetCString(nameRef, nameBuf, sizeof(nameBuf), kCFStringEncodingUTF8);
        CFRelease(nameRef);

        devices.push_back({utf8ToWide(std::to_string(devId)), utf8ToWide(nameBuf)});
    }

    return devices;
}

bool AudioRender::initialize(const std::wstring& deviceId) {
    if (!deviceId.empty()) {
        try {
            deviceId_ = std::stoul(wideToUtf8(deviceId));
        } catch (...) {
            deviceId_ = 0;
        }
    }

    if (deviceId_ == 0) {
        AudioObjectPropertyAddress prop = {
            kAudioHardwarePropertyDefaultOutputDevice,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        UInt32 size = sizeof(deviceId_);
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &prop, 0, nullptr, &size, &deviceId_);
    }

    return deviceId_ != 0;
}

void AudioRender::cleanup() {
    stop();
    if (audioUnit_) {
        AudioComponentInstance au = (AudioComponentInstance)audioUnit_;
        AudioUnitUninitialize(au);
        AudioComponentInstanceDispose(au);
        audioUnit_ = nullptr;
    }
    std::lock_guard<std::mutex> lock(bufferMutex_);
    if (converter_) {
        AudioConverterDispose(converter_);
        converter_ = nullptr;
    }
    audioBuffer_.clear();
}

OSStatus caRenderCallback(void* inRefCon,
                          AudioUnitRenderActionFlags* ioActionFlags,
                          const AudioTimeStamp* inTimeStamp,
                          UInt32 inBusNumber,
                          UInt32 inNumberFrames,
                          AudioBufferList* ioData) {
    AudioRender* render = (AudioRender*)inRefCon;
    if (!ioData || ioData->mNumberBuffers < 1 || !ioData->mBuffers[0].mData) return noErr;

    float* outBuf = (float*)ioData->mBuffers[0].mData;
    const uint32_t outChannels = std::max<uint32_t>(1, render->outFmt_.mChannelsPerFrame);
    const size_t neededSamples = static_cast<size_t>(inNumberFrames) * outChannels;
    const size_t capSamples = ioData->mBuffers[0].mDataByteSize / sizeof(float);
    const size_t samples = std::min(neededSamples, capSamples);

    std::lock_guard<std::mutex> lock(render->bufferMutex_);

    if (render->audioBuffer_.size() >= samples) {
        memcpy(outBuf, render->audioBuffer_.data(), samples * sizeof(float));
        render->audioBuffer_.erase(render->audioBuffer_.begin(),
                                    render->audioBuffer_.begin() + static_cast<ptrdiff_t>(samples));
    } else {
        // Underrun — output silence
        memset(outBuf, 0, ioData->mBuffers[0].mDataByteSize);
        if (ioActionFlags) *ioActionFlags |= kAudioUnitRenderAction_OutputIsSilence;
    }

    return noErr;
}

bool AudioRender::start() {
    if (running_) return false;
    cleanup();
    if (deviceId_ == 0 && !initialize()) return false;

    // Use HALOutput so we explicitly bind to the selected output device (e.g. a virtual mic bus).
    AudioComponentDescription desc = {
        kAudioUnitType_Output,
        kAudioUnitSubType_HALOutput,
        kAudioUnitManufacturer_Apple,
        0, 0
    };

    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (!comp) return false;

    AudioComponentInstance au = nullptr;
    if (AudioComponentInstanceNew(comp, &au) != noErr || !au) return false;
    auto failUnit = [&](const char* step, OSStatus err) {
        printf("AudioRender %s failed: %d (device=%u)\n", step, (int)err, deviceId_);
        {
            std::lock_guard<std::mutex> lock(bufferMutex_);
            if (converter_) {
                AudioConverterDispose(converter_);
                converter_ = nullptr;
            }
        }
        AudioComponentInstanceDispose(au);
        audioUnit_ = nullptr;
        return false;
    };

    UInt32 enableOutput = 1;
    OSStatus status = AudioUnitSetProperty(au, kAudioOutputUnitProperty_EnableIO,
                                           kAudioUnitScope_Output, 0, &enableOutput, sizeof(enableOutput));
    if (status != noErr) return failUnit("enable output", status);

    UInt32 disableInput = 0;
    status = AudioUnitSetProperty(au, kAudioOutputUnitProperty_EnableIO,
                                  kAudioUnitScope_Input, 1, &disableInput, sizeof(disableInput));
    if (status != noErr) return failUnit("disable input", status);

    AudioDeviceID selectedDevice = static_cast<AudioDeviceID>(deviceId_);
    status = AudioUnitSetProperty(au, kAudioOutputUnitProperty_CurrentDevice,
                                  kAudioUnitScope_Global, 0, &selectedDevice, sizeof(selectedDevice));
    if (status != noErr) return failUnit("set output device", status);

    // Match the selected output device's native hardware sample rate & channel count
    // so non-48 kHz devices (e.g. 44.1 kHz / 96 kHz) succeed cleanly.
    AudioStreamBasicDescription hwFmt = {};
    UInt32 fmtSize = sizeof(hwFmt);
    status = AudioUnitGetProperty(au, kAudioUnitProperty_StreamFormat,
                                  kAudioUnitScope_Output, 0, &hwFmt, &fmtSize);
    if (status != noErr || hwFmt.mSampleRate <= 0.0 || hwFmt.mChannelsPerFrame == 0) {
        return failUnit("query hardware output format", status);
    }

    const UInt32 outChannels = std::clamp<UInt32>(hwFmt.mChannelsPerFrame, 1, 16);
    outFmt_ = {};
    outFmt_.mSampleRate = hwFmt.mSampleRate;
    outFmt_.mFormatID = kAudioFormatLinearPCM;
    outFmt_.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    outFmt_.mBitsPerChannel = 32;
    outFmt_.mChannelsPerFrame = outChannels;
    outFmt_.mFramesPerPacket = 1;
    outFmt_.mBytesPerFrame = outChannels * static_cast<UInt32>(sizeof(float));
    outFmt_.mBytesPerPacket = outFmt_.mBytesPerFrame;

    status = AudioUnitSetProperty(au, kAudioUnitProperty_StreamFormat,
                                  kAudioUnitScope_Input, 0, &outFmt_, sizeof(outFmt_));
    if (status != noErr) return failUnit("set stream format", status);

    // Convert decoded 48 kHz mono float32 mic audio into the device's native rate/channels on pushAudio().
    AudioStreamBasicDescription srcFmt = {};
    srcFmt.mSampleRate = 48000.0;
    srcFmt.mFormatID = kAudioFormatLinearPCM;
    srcFmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    srcFmt.mBitsPerChannel = 32;
    srcFmt.mChannelsPerFrame = 1;
    srcFmt.mFramesPerPacket = 1;
    srcFmt.mBytesPerFrame = 4;
    srcFmt.mBytesPerPacket = 4;

    {
        std::lock_guard<std::mutex> lock(bufferMutex_);
        status = AudioConverterNew(&srcFmt, &outFmt_, &converter_);
        if (status != noErr || !converter_) {
            converter_ = nullptr;
        }
    }
    if (status != noErr || !converter_) return failUnit("create AudioConverter", status);

    AURenderCallbackStruct callbackStruct;
    callbackStruct.inputProc = caRenderCallback;
    callbackStruct.inputProcRefCon = this;
    status = AudioUnitSetProperty(au, kAudioUnitProperty_SetRenderCallback,
                                  kAudioUnitScope_Input, 0, &callbackStruct, sizeof(callbackStruct));
    if (status != noErr) return failUnit("set render callback", status);

    status = AudioUnitInitialize(au);
    if (status != noErr) return failUnit("initialize", status);

    audioUnit_ = au;
    running_ = true;
    status = AudioOutputUnitStart(au);
    if (status != noErr) {
        running_ = false;
        AudioUnitUninitialize(au);
        AudioComponentInstanceDispose(au);
        audioUnit_ = nullptr;
        {
            std::lock_guard<std::mutex> lock(bufferMutex_);
            if (converter_) {
                AudioConverterDispose(converter_);
                converter_ = nullptr;
            }
        }
        printf("AudioRender start failed: %d (device=%u)\n", (int)status, deviceId_);
        return false;
    }
    printf("Audio render started (48kHz mono -> %.0fHz %uch, device=%u)\n",
           outFmt_.mSampleRate, (unsigned)outChannels, deviceId_);
    return true;
}

void AudioRender::stop() {
    running_ = false;
    if (audioUnit_) {
        AudioOutputUnitStop((AudioComponentInstance)audioUnit_);
    }
}

void AudioRender::pushAudio(const float* data, uint32_t frameCount) {
    if (!data || frameCount == 0 || !running_) return;
    std::lock_guard<std::mutex> lock(bufferMutex_);
    if (!converter_ || outFmt_.mSampleRate <= 0.0 || outFmt_.mChannelsPerFrame == 0) return;

    const UInt32 outChannels = outFmt_.mChannelsPerFrame;
    const double ratio = outFmt_.mSampleRate / 48000.0;
    const UInt32 maxOutFrames = static_cast<UInt32>(std::ceil(frameCount * ratio)) + 64;
    if (pushScratch_.size() < static_cast<size_t>(maxOutFrames) * outChannels) {
        pushScratch_.resize(static_cast<size_t>(maxOutFrames) * outChannels);
    }

    RenderConverterInput input{data, frameCount};
    while (input.framesRemaining > 0) {
        UInt32 outFrames = maxOutFrames;
        AudioBufferList outList;
        outList.mNumberBuffers = 1;
        outList.mBuffers[0].mNumberChannels = outChannels;
        outList.mBuffers[0].mDataByteSize = outFrames * outChannels * static_cast<UInt32>(sizeof(float));
        outList.mBuffers[0].mData = pushScratch_.data();

        OSStatus status = AudioConverterFillComplexBuffer(converter_, &caRenderConverterProc,
                                                          &input, &outFrames, &outList, nullptr);
        if (status != noErr && status != kRenderConverterNoMoreInput) break;
        if (outFrames > 0) {
            audioBuffer_.insert(audioBuffer_.end(),
                                pushScratch_.data(),
                                pushScratch_.data() + static_cast<size_t>(outFrames) * outChannels);
        }
        if (status == kRenderConverterNoMoreInput || outFrames == 0) break;
    }

    // Cap buffer at 1 second of hardware-rate output to prevent unbounded growth.
    const size_t maxSamples = static_cast<size_t>(std::lround(outFmt_.mSampleRate)) * outChannels;
    if (maxSamples > 0 && audioBuffer_.size() > maxSamples) {
        audioBuffer_.erase(audioBuffer_.begin(),
                           audioBuffer_.end() - static_cast<ptrdiff_t>(maxSamples));
    }
}
