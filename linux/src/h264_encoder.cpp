#include "h264_encoder.h"
#include "codec_api.h"
#include "codec_app_def.h"
#include "codec_def.h"

#include <algorithm>
#include <cstring>
#include <future>
#include <thread>

namespace {

// Which NAL unit types an Annex B buffer contains, as a bit mask.
uint32_t nalTypes(const uint8_t* data, size_t size) {
    uint32_t types = 0;
    for (size_t i = 0; i + 3 < size; ++i) {
        if (!data[i] && !data[i + 1] && data[i + 2] == 1) {
            types |= 1u << (data[i + 3] & 31);
            i += 3;
        }
    }
    return types;
}

constexpr uint32_t kNalIdr = 1u << 5;
constexpr uint32_t kNalSps = 1u << 7;
constexpr uint32_t kNalPps = 1u << 8;
constexpr unsigned maxRate = 60; // the most OpenH264 plans for

inline uint8_t clampByte(int v, int lo, int hi) {
    return uint8_t(v < lo ? lo : (v > hi ? hi : v));
}

// BT.709 limited-range (Y: 16..235, Cb/Cr: 16..240) from full-range RGB [0..255].
inline uint8_t rgbToY709(int r, int g, int b) {
    return clampByte(((187 * r + 629 * g + 63 * b + 512) >> 10) + 16, 16, 235);
}
inline uint8_t rgbToU709(int r, int g, int b) {
    return clampByte(((-103 * r - 347 * g + 450 * b + 512) >> 10) + 128, 16, 240);
}
inline uint8_t rgbToV709(int r, int g, int b) {
    return clampByte(((450 * r - 409 * g - 41 * b + 512) >> 10) + 128, 16, 240);
}

void appendBitstream(const SFrameBSInfo& info, std::vector<uint8_t>& out) {
    for (int layer = 0; layer < info.iLayerNum; ++layer) {
        const SLayerBSInfo& infoLayer = info.sLayerInfo[layer];
        size_t layerSize = 0;
        for (int nal = 0; nal < infoLayer.iNalCount; ++nal) {
            if (infoLayer.pNalLengthInByte[nal] > 0)
                layerSize += size_t(infoLayer.pNalLengthInByte[nal]);
        }
        if (layerSize && infoLayer.pBsBuf)
            out.insert(out.end(), infoLayer.pBsBuf, infoLayer.pBsBuf + layerSize);
    }
}

} // namespace

bool H264Encoder::open(unsigned width, unsigned height, unsigned fps, unsigned bitrate, std::string& error) {
    close();
    if (width < 16 || height < 16 || (width & 1u) || (height & 1u)) {
        error = "Invalid H.264 encoder dimensions.";
        return false;
    }
    fps = std::clamp(fps, 1u, 120u);
    bitrate = std::clamp(bitrate, 250000u, 40000000u);

    fps_ = fps;
    // Small pictures are done sooner than threads are started.
    threads_ = width * height < 640 * 360 ? 1 : int(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u));

    ISVCEncoder* enc = nullptr;
    if (WelsCreateSVCEncoder(&enc) != 0 || !enc) {
        error = "Could not create OpenH264 encoder.";
        return false;
    }

    int traceLevel = WELS_LOG_QUIET;
    enc->SetOption(ENCODER_OPTION_TRACE_LEVEL, &traceLevel);

    SEncParamExt param{};
    enc->GetDefaultParams(&param);
    param.iUsageType = SCREEN_CONTENT_REAL_TIME;
    param.iPicWidth = int(width);
    param.iPicHeight = int(height);
    param.iTargetBitrate = encoderBitrate(bitrate);
    param.iMaxBitrate = encoderBitrate(bitrate);
    // Screen content defaults to a narrow range that ignores most of the bitrate setting.
    param.iMinQp = 12;
    param.iMaxQp = 51;
    param.iRCMode = RC_BITRATE_MODE;
    param.fMaxFrameRate = float(std::min(fps, maxRate));
    param.iTemporalLayerNum = 1;
    param.iSpatialLayerNum = 1;
    param.iComplexityMode = LOW_COMPLEXITY;
    param.uiIntraPeriod = fps * 10;
    param.iNumRefFrame = 1;
    param.eSpsPpsIdStrategy = CONSTANT_ID;
    param.bPrefixNalAddingCtrl = false;
    param.bEnableSSEI = false;
    param.bSimulcastAVC = false;
    param.iEntropyCodingModeFlag = 0; // CAVLC for Baseline profile
    param.bEnableFrameSkip = false;
    param.bEnableDenoise = false;
    param.bEnableBackgroundDetection = false;
    param.bEnableAdaptiveQuant = false;
    param.bEnableSceneChangeDetect = false;
    param.bEnableFrameCroppingFlag = true;
    param.iLoopFilterDisableIdc = 0;
    param.iMultipleThreadIdc = uint16_t(threads_);

    auto& layer = param.sSpatialLayers[0];
    layer.iVideoWidth = int(width);
    layer.iVideoHeight = int(height);
    layer.fFrameRate = float(std::min(fps, maxRate));
    layer.iSpatialBitrate = encoderBitrate(bitrate);
    layer.iMaxSpatialBitrate = encoderBitrate(bitrate);
    layer.uiProfileIdc = PRO_BASELINE;
    layer.uiLevelIdc = LEVEL_UNKNOWN;
    layer.sSliceArgument.uiSliceMode = threads_ > 1 ? SM_FIXEDSLCNUM_SLICE : SM_SINGLE_SLICE;
    layer.sSliceArgument.uiSliceNum = unsigned(threads_);
    layer.bVideoSignalTypePresent = true;
    layer.uiVideoFormat = VF_UNDEF;
    layer.bFullRange = false;
    layer.bColorDescriptionPresent = true;
    layer.uiColorPrimaries = CP_BT709;
    layer.uiTransferCharacteristics = TRC_BT709;
    layer.uiColorMatrix = CM_BT709;
    layer.bAspectRatioPresent = true;
    layer.eAspectRatio = ASP_1x1;

    if (enc->InitializeExt(&param) != cmResultSuccess) {
        WelsDestroySVCEncoder(enc);
        error = "OpenH264 rejected the encoder configuration.";
        return false;
    }

    int videoFormat = videoFormatI420;
    enc->SetOption(ENCODER_OPTION_DATAFORMAT, &videoFormat);

    // Capture initial SPS/PPS NALUs so we can guarantee they precede any IDR.
    SFrameBSInfo psInfo{};
    if (enc->EncodeParameterSets(&psInfo) == cmResultSuccess) {
        appendBitstream(psInfo, parameterSets_);
    }

    encoder_ = enc;
    width_ = width;
    height_ = height;
    bitrate_ = bitrate;
    cachedSrcWidth_ = 0;
    yPlane_.resize(size_t(width) * height);
    uPlane_.resize(size_t(width / 2) * (height / 2));
    vPlane_.resize(size_t(width / 2) * (height / 2));
    return true;
}

void H264Encoder::setBitrate(unsigned bitrate) {
    if (!encoder_) return;
    bitrate = std::clamp(bitrate, 250000u, 40000000u);
    bitrate_ = bitrate;
    SBitrateInfo info{};
    info.iLayer = SPATIAL_LAYER_ALL;
    info.iBitrate = encoderBitrate(bitrate);
    encoder_->SetOption(ENCODER_OPTION_BITRATE, &info);
    encoder_->SetOption(ENCODER_OPTION_MAX_BITRATE, &info);
}

// Above 60 fps it would give every picture the bits meant for 1/60 s.
int H264Encoder::encoderBitrate(unsigned bitrate) const {
    return int(fps_ > maxRate ? uint64_t(bitrate) * maxRate / fps_ : bitrate);
}

void H264Encoder::convertRows(const uint8_t* pixels, int srcWidth, int srcHeight, int srcStride, bool isRgba,
                              int from, int to) {
    const int dstW = int(width_);
    const int dstH = int(height_);
    const int halfW = dstW / 2;
    const int rIdx = isRgba ? 0 : 2;
    const int gIdx = 1;
    const int bIdx = isRgba ? 2 : 0;

    if (srcWidth == dstW && srcHeight == dstH) {
        for (int y = from; y < to; y += 2) {
            const uint8_t* row0 = pixels + size_t(y) * size_t(srcStride);
            const uint8_t* row1 = pixels + size_t(y + 1) * size_t(srcStride);
            uint8_t* yOut0 = yPlane_.data() + size_t(y) * size_t(dstW);
            uint8_t* yOut1 = yPlane_.data() + size_t(y + 1) * size_t(dstW);
            uint8_t* uOut = uPlane_.data() + size_t(y / 2) * size_t(halfW);
            uint8_t* vOut = vPlane_.data() + size_t(y / 2) * size_t(halfW);
            for (int x = 0; x < dstW; x += 2) {
                const uint8_t* p00 = row0 + size_t(x) * 4;
                const uint8_t* p01 = p00 + 4;
                const uint8_t* p10 = row1 + size_t(x) * 4;
                const uint8_t* p11 = p10 + 4;

                const int r00 = p00[rIdx], g00 = p00[gIdx], b00 = p00[bIdx];
                const int r01 = p01[rIdx], g01 = p01[gIdx], b01 = p01[bIdx];
                const int r10 = p10[rIdx], g10 = p10[gIdx], b10 = p10[bIdx];
                const int r11 = p11[rIdx], g11 = p11[gIdx], b11 = p11[bIdx];

                yOut0[x]     = rgbToY709(r00, g00, b00);
                yOut0[x + 1] = rgbToY709(r01, g01, b01);
                yOut1[x]     = rgbToY709(r10, g10, b10);
                yOut1[x + 1] = rgbToY709(r11, g11, b11);

                const int rAvg = (r00 + r01 + r10 + r11 + 2) >> 2;
                const int gAvg = (g00 + g01 + g10 + g11 + 2) >> 2;
                const int bAvg = (b00 + b01 + b10 + b11 + 2) >> 2;
                uOut[x >> 1] = rgbToU709(rAvg, gAvg, bAvg);
                vOut[x >> 1] = rgbToV709(rAvg, gAvg, bAvg);
            }
        }
        return;
    }

    auto samplePixel = [&](const uint8_t* rowA, const uint8_t* rowB, int yf, int dstX,
                           int& outR, int& outG, int& outB) {
        const int x0 = xMap_[size_t(dstX)];
        const int x1 = std::min(x0 + 1, srcWidth - 1);
        const int xf = xFrac_[size_t(dstX)];
        const int ixf = 256 - xf;
        const int iyf = 256 - yf;

        const uint8_t* p00 = rowA + size_t(x0) * 4;
        const uint8_t* p01 = rowA + size_t(x1) * 4;
        const uint8_t* p10 = rowB + size_t(x0) * 4;
        const uint8_t* p11 = rowB + size_t(x1) * 4;

        const int w00 = ixf * iyf;
        const int w01 = xf * iyf;
        const int w10 = ixf * yf;
        const int w11 = xf * yf;

        outR = (p00[rIdx] * w00 + p01[rIdx] * w01 + p10[rIdx] * w10 + p11[rIdx] * w11 + 32768) >> 16;
        outG = (p00[gIdx] * w00 + p01[gIdx] * w01 + p10[gIdx] * w10 + p11[gIdx] * w11 + 32768) >> 16;
        outB = (p00[bIdx] * w00 + p01[bIdx] * w01 + p10[bIdx] * w10 + p11[bIdx] * w11 + 32768) >> 16;
    };

    for (int y = from; y < to; y += 2) {
        auto yCoord = [&](int dstY, const uint8_t*& rowA, const uint8_t*& rowB, int& yf) {
            const double srcY = (double(dstY) + 0.5) * double(srcHeight) / double(dstH) - 0.5;
            const double clamped = std::clamp(srcY, 0.0, double(std::max(0, srcHeight - 1)));
            const int y0 = int(clamped);
            const int y1 = std::min(y0 + 1, srcHeight - 1);
            yf = int((clamped - double(y0)) * 256.0 + 0.5);
            rowA = pixels + size_t(y0) * size_t(srcStride);
            rowB = pixels + size_t(y1) * size_t(srcStride);
        };

        const uint8_t *r0a = nullptr, *r0b = nullptr, *r1a = nullptr, *r1b = nullptr;
        int yf0 = 0, yf1 = 0;
        yCoord(y, r0a, r0b, yf0);
        yCoord(y + 1, r1a, r1b, yf1);

        uint8_t* yOut0 = yPlane_.data() + size_t(y) * size_t(dstW);
        uint8_t* yOut1 = yPlane_.data() + size_t(y + 1) * size_t(dstW);
        uint8_t* uOut = uPlane_.data() + size_t(y / 2) * size_t(halfW);
        uint8_t* vOut = vPlane_.data() + size_t(y / 2) * size_t(halfW);

        for (int x = 0; x < dstW; x += 2) {
            int r00, g00, b00, r01, g01, b01, r10, g10, b10, r11, g11, b11;
            samplePixel(r0a, r0b, yf0, x, r00, g00, b00);
            samplePixel(r0a, r0b, yf0, x + 1, r01, g01, b01);
            samplePixel(r1a, r1b, yf1, x, r10, g10, b10);
            samplePixel(r1a, r1b, yf1, x + 1, r11, g11, b11);

            yOut0[x]     = rgbToY709(r00, g00, b00);
            yOut0[x + 1] = rgbToY709(r01, g01, b01);
            yOut1[x]     = rgbToY709(r10, g10, b10);
            yOut1[x + 1] = rgbToY709(r11, g11, b11);

            const int rAvg = (r00 + r01 + r10 + r11 + 2) >> 2;
            const int gAvg = (g00 + g01 + g10 + g11 + 2) >> 2;
            const int bAvg = (b00 + b01 + b10 + b11 + 2) >> 2;
            uOut[x >> 1] = rgbToU709(rAvg, gAvg, bAvg);
            vOut[x >> 1] = rgbToV709(rAvg, gAvg, bAvg);
        }
    }
}

void H264Encoder::convertAndScaleToI420(const uint8_t* pixels, int srcWidth, int srcHeight,
                                        int srcStride, bool isRgba) {
    const int dstW = int(width_), dstH = int(height_);
    // Precompute bilinear horizontal interpolation coordinates (8-bit fraction).
    if (cachedSrcWidth_ != srcWidth || int(xMap_.size()) != dstW) {
        cachedSrcWidth_ = srcWidth;
        xMap_.resize(size_t(dstW));
        xFrac_.resize(size_t(dstW));
        for (int x = 0; x < dstW; ++x) {
            const double srcX = (double(x) + 0.5) * double(srcWidth) / double(dstW) - 0.5;
            const double clamped = std::clamp(srcX, 0.0, double(std::max(0, srcWidth - 1)));
            const int idx = int(clamped);
            xMap_[size_t(x)] = idx;
            xFrac_[size_t(x)] = int((clamped - double(idx)) * 256.0 + 0.5);
        }
    }

    std::vector<std::future<void>> others;
    const int part = (dstH / threads_ + 1) & ~1;
    for (int from = part; from < dstH; from += part)
        others.push_back(std::async(std::launch::async, [=] {
            convertRows(pixels, srcWidth, srcHeight, srcStride, isRgba, from, std::min(from + part, dstH));
        }));
    convertRows(pixels, srcWidth, srcHeight, srcStride, isRgba, 0, std::min(part, dstH));
    for (auto& other : others) other.get();
}

bool H264Encoder::encodeBgra(const uint8_t* pixels, int srcWidth, int srcHeight, int srcStride,
                             bool requestKey, int64_t timestampMs, std::vector<Output>& out,
                             bool isRgba) {
    if (!encoder_ || !pixels || srcWidth <= 0 || srcHeight <= 0 || srcStride < srcWidth * 4)
        return false;
    convertAndScaleToI420(pixels, srcWidth, srcHeight, srcStride, isRgba);
    return encodeI420(yPlane_.data(), int(width_), uPlane_.data(), int(width_ / 2),
                      vPlane_.data(), int(width_ / 2), requestKey, timestampMs, out);
}

bool H264Encoder::encodeI420(const uint8_t* y, int yStride, const uint8_t* u, int uStride,
                             const uint8_t* v, int vStride, bool requestKey, int64_t timestampMs,
                             std::vector<Output>& out) {
    if (!encoder_ || !y || !u || !v) return false;
    if (requestKey) encoder_->ForceIntraFrame(true);

    SSourcePicture pic{};
    pic.iColorFormat = videoFormatI420;
    pic.iPicWidth = int(width_);
    pic.iPicHeight = int(height_);
    pic.iStride[0] = yStride;
    pic.iStride[1] = uStride;
    pic.iStride[2] = vStride;
    pic.pData[0] = const_cast<uint8_t*>(y);
    pic.pData[1] = const_cast<uint8_t*>(u);
    pic.pData[2] = const_cast<uint8_t*>(v);
    pic.uiTimeStamp = timestampMs;

    SFrameBSInfo bsInfo{};
    if (encoder_->EncodeFrame(&pic, &bsInfo) != cmResultSuccess)
        return false;

    if (bsInfo.eFrameType == videoFrameTypeSkip || bsInfo.iFrameSizeInBytes <= 0)
        return true;

    std::vector<uint8_t> raw;
    raw.reserve(size_t(bsInfo.iFrameSizeInBytes));
    appendBitstream(bsInfo, raw);
    if (raw.empty()) return true;

    const uint32_t types = nalTypes(raw.data(), raw.size());
    const bool isKey = (bsInfo.eFrameType == videoFrameTypeIDR) || ((types & kNalIdr) != 0);

    Output frame;
    frame.key = isKey;
    if (isKey && !(types & kNalSps)) {
        if (parameterSets_.empty()) {
            SFrameBSInfo psInfo{};
            if (encoder_->EncodeParameterSets(&psInfo) == cmResultSuccess)
                appendBitstream(psInfo, parameterSets_);
        }
        frame.bytes = parameterSets_;
    } else if ((types & kNalSps) && (types & kNalPps) && parameterSets_.empty()) {
        SFrameBSInfo psInfo{};
        if (encoder_->EncodeParameterSets(&psInfo) == cmResultSuccess)
            appendBitstream(psInfo, parameterSets_);
    }
    frame.bytes.insert(frame.bytes.end(), raw.begin(), raw.end());
    if (!frame.bytes.empty()) out.push_back(std::move(frame));
    return true;
}

void H264Encoder::close() {
    if (encoder_) {
        encoder_->Uninitialize();
        WelsDestroySVCEncoder(encoder_);
        encoder_ = nullptr;
    }
    width_ = 0;
    height_ = 0;
    bitrate_ = 0;
    cachedSrcWidth_ = 0;
    yPlane_.clear();
    uPlane_.clear();
    vPlane_.clear();
    parameterSets_.clear();
    xMap_.clear();
    xFrac_.clear();
}
