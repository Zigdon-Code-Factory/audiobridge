#include "h264_encoder.h"
#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <VideoToolbox/VideoToolbox.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

constexpr uint8_t kStartCode[4] = {0x00, 0x00, 0x00, 0x01};

void setIntProperty(VTCompressionSessionRef session, CFStringRef key, int32_t value) {
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &value);
    if (!num) return;
    VTSessionSetProperty(session, key, num);
    CFRelease(num);
}

void setDoubleProperty(VTCompressionSessionRef session, CFStringRef key, double value) {
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &value);
    if (!num) return;
    VTSessionSetProperty(session, key, num);
    CFRelease(num);
}

void vtOutputCallback(void* outputCallbackRefCon,
                      void* /*sourceFrameRefCon*/,
                      OSStatus status,
                      VTEncodeInfoFlags infoFlags,
                      CMSampleBufferRef sampleBuffer) {
    if (infoFlags & kVTEncodeInfo_FrameDropped) return;
    auto* self = static_cast<H264Encoder*>(outputCallbackRefCon);
    if (self) self->onEncodedSample(static_cast<int32_t>(status), static_cast<void*>(sampleBuffer));
}

} // namespace

H264Encoder::H264Encoder() = default;

H264Encoder::~H264Encoder() {
    close();
}

bool H264Encoder::open(unsigned width, unsigned height, unsigned fps, unsigned bitrate, std::string& error) {
    close();
    if (!width || !height || !fps) {
        error = "Invalid H.264 encoder parameters.";
        return false;
    }

    CFMutableDictionaryRef encoderSpec = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (encoderSpec) {
        CFDictionarySetValue(encoderSpec,
                             kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder,
                             kCFBooleanTrue);
    }

    VTCompressionSessionRef session = nullptr;
    OSStatus status = VTCompressionSessionCreate(
        kCFAllocatorDefault,
        static_cast<int32_t>(width),
        static_cast<int32_t>(height),
        kCMVideoCodecType_H264,
        encoderSpec,
        nullptr,
        nullptr,
        vtOutputCallback,
        this,
        &session);
    if (encoderSpec) CFRelease(encoderSpec);

    if (status != noErr || !session) {
        char buf[128];
        snprintf(buf, sizeof(buf), "VideoToolbox H.264 encoder unavailable (OSStatus %d).", int(status));
        error = buf;
        return false;
    }

    VTSessionSetProperty(session, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_H264_Baseline_AutoLevel);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    setIntProperty(session, kVTCompressionPropertyKey_ExpectedFrameRate, static_cast<int32_t>(fps));
    setIntProperty(session, kVTCompressionPropertyKey_MaxKeyFrameInterval, static_cast<int32_t>(fps * 5));
    setDoubleProperty(session, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, 5.0);
    setIntProperty(session, kVTCompressionPropertyKey_AverageBitRate, static_cast<int32_t>(bitrate));

    // BT.709 video range color signaling (matching ScreenCaptureKit NV12 VideoRange output).
    VTSessionSetProperty(session, kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_709_2);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_TransferFunction, kCVImageBufferTransferFunction_ITU_R_709_2);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_YCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2);

    status = VTCompressionSessionPrepareToEncodeFrames(session);
    if (status != noErr) {
        VTCompressionSessionInvalidate(session);
        CFRelease(session);
        char buf[128];
        snprintf(buf, sizeof(buf), "VideoToolbox encoder failed to prepare (OSStatus %d).", int(status));
        error = buf;
        return false;
    }

    CFBooleanRef hwFlag = nullptr;
    hardware_ = false;
    if (VTSessionCopyProperty(session,
                              kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
                              kCFAllocatorDefault,
                              &hwFlag) == noErr &&
        hwFlag) {
        hardware_ = CFBooleanGetValue(hwFlag);
        CFRelease(hwFlag);
    }

    session_ = session;
    width_ = width;
    height_ = height;
    fps_ = fps;
    bitrate_ = bitrate;
    name_ = hardware_ ? "Apple VideoToolbox H.264" : "Apple VideoToolbox H.264 (software)";
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.clear();
        callbackError_ = false;
    }
    return true;
}

void H264Encoder::setBitrate(unsigned bitrate) {
    if (!session_ || !bitrate || bitrate == bitrate_) return;
    bitrate_ = bitrate;
    setIntProperty(static_cast<VTCompressionSessionRef>(session_),
                   kVTCompressionPropertyKey_AverageBitRate,
                   static_cast<int32_t>(bitrate));
}

bool H264Encoder::idle() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_.empty();
}

void H264Encoder::onEncodedSample(int32_t status, void* sampleBufferPtr) {
    if (status != noErr || !sampleBufferPtr) {
        std::lock_guard<std::mutex> lock(mutex_);
        callbackError_ = true;
        return;
    }
    CMSampleBufferRef sampleBuffer = static_cast<CMSampleBufferRef>(sampleBufferPtr);
    if (!CMSampleBufferDataIsReady(sampleBuffer)) return;

    bool isKey = true;
    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, false);
    if (attachments && CFArrayGetCount(attachments) > 0) {
        CFDictionaryRef dict = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(attachments, 0));
        if (dict) {
            CFBooleanRef notSync = static_cast<CFBooleanRef>(
                CFDictionaryGetValue(dict, kCMSampleAttachmentKey_NotSync));
            if (notSync && CFBooleanGetValue(notSync)) isKey = false;
        }
    }

    CMFormatDescriptionRef formatDesc = CMSampleBufferGetFormatDescription(sampleBuffer);
    if (!formatDesc) return;

    size_t paramCount = 0;
    int naluHeaderLen = 4;
    if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
            formatDesc, 0, nullptr, nullptr, &paramCount, &naluHeaderLen) != noErr) {
        naluHeaderLen = 4;
        paramCount = 0;
    }
    if (naluHeaderLen != 1 && naluHeaderLen != 2 && naluHeaderLen != 4) naluHeaderLen = 4;

    CMBlockBufferRef blockBuffer = CMSampleBufferGetDataBuffer(sampleBuffer);
    if (!blockBuffer) return;

    size_t totalLength = 0;
    size_t lengthAtOffset = 0;
    char* dataPtr = nullptr;
    std::vector<uint8_t> contiguous;
    const uint8_t* avcc = nullptr;

    OSStatus bbStatus = CMBlockBufferGetDataPointer(blockBuffer, 0, &lengthAtOffset, &totalLength, &dataPtr);
    if (bbStatus != noErr || totalLength == 0) return;

    if (lengthAtOffset == totalLength && dataPtr) {
        avcc = reinterpret_cast<const uint8_t*>(dataPtr);
    } else {
        contiguous.resize(totalLength);
        if (CMBlockBufferCopyDataBytes(blockBuffer, 0, totalLength, contiguous.data()) != noErr) return;
        avcc = contiguous.data();
    }

    Output frame;
    frame.key = isKey;
    frame.bytes.reserve(totalLength + 128);

    // Prepend SPS and PPS (with Annex B 4-byte start codes) on every keyframe.
    if (isKey) {
        for (size_t i = 0; i < paramCount; ++i) {
            const uint8_t* paramPtr = nullptr;
            size_t paramSize = 0;
            if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                    formatDesc, i, &paramPtr, &paramSize, nullptr, nullptr) == noErr &&
                paramPtr && paramSize > 0) {
                frame.bytes.insert(frame.bytes.end(), kStartCode, kStartCode + 4);
                frame.bytes.insert(frame.bytes.end(), paramPtr, paramPtr + paramSize);
            }
        }
    }

    // Convert AVCC length-prefixed NALUs to Annex B.
    size_t offset = 0;
    while (offset + size_t(naluHeaderLen) <= totalLength) {
        uint32_t naluLen = 0;
        for (int b = 0; b < naluHeaderLen; ++b) {
            naluLen = (naluLen << 8) | avcc[offset + size_t(b)];
        }
        offset += size_t(naluHeaderLen);
        if (naluLen == 0 || offset + naluLen > totalLength) break;
        frame.bytes.insert(frame.bytes.end(), kStartCode, kStartCode + 4);
        frame.bytes.insert(frame.bytes.end(), avcc + offset, avcc + offset + naluLen);
        offset += naluLen;
    }

    if (frame.bytes.empty()) return;

    std::lock_guard<std::mutex> lock(mutex_);
    pending_.push_back(std::move(frame));
}

bool H264Encoder::encode(CVPixelBufferRef pixelBuffer, bool forceKey, int64_t ptsUs, std::vector<Output>& out) {
    if (!session_ || !pixelBuffer) return false;
    auto session = static_cast<VTCompressionSessionRef>(session_);

    CFMutableDictionaryRef frameProps = nullptr;
    if (forceKey) {
        frameProps = CFDictionaryCreateMutable(
            kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (frameProps) {
            CFDictionarySetValue(frameProps, kVTEncodeFrameOptionKey_ForceKeyFrame, kCFBooleanTrue);
        }
    }

    CMTime pts = CMTimeMake(ptsUs, 1000000);
    CMTime duration = CMTimeMake(1000000 / static_cast<int64_t>(fps_), 1000000);
    VTEncodeInfoFlags infoFlags = 0;

    OSStatus status = VTCompressionSessionEncodeFrame(
        session, pixelBuffer, pts, duration, frameProps, nullptr, &infoFlags);
    if (frameProps) CFRelease(frameProps);
    if (status != noErr) return false;

    // Complete immediately for minimum latency (no B-frames / reordering).
    status = VTCompressionSessionCompleteFrames(session, pts);
    if (status != noErr) return false;

    std::lock_guard<std::mutex> lock(mutex_);
    const bool err = callbackError_;
    callbackError_ = false;
    for (auto& frame : pending_) {
        out.push_back(std::move(frame));
    }
    pending_.clear();
    return !err;
}

void H264Encoder::close() {
    if (!session_) return;
    auto session = static_cast<VTCompressionSessionRef>(session_);
    session_ = nullptr;
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
    std::lock_guard<std::mutex> lock(mutex_);
    pending_.clear();
    callbackError_ = false;
    width_ = height_ = bitrate_ = 0;
}
