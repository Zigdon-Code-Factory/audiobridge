#include "h264_encoder.h"
#include <dxgi.h>
#include <mferror.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace {
void setCodec(ICodecAPI* codec, const GUID& property, ULONG value, bool boolean = false) {
    VARIANT v;
    VariantInit(&v);
    if (boolean) { v.vt = VT_BOOL; v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE; }
    else { v.vt = VT_UI4; v.ulVal = value; }
    codec->SetValue(&property, &v); // Optional properties differ by vendor.
}

// Which NAL unit types an Annex B buffer contains, as a bit mask.
uint32_t nalTypes(const uint8_t* data, size_t size) {
    uint32_t types = 0;
    for (size_t i = 0; i + 3 < size; ++i)
        if (!data[i] && !data[i + 1] && data[i + 2] == 1) {
            types |= 1u << (data[i + 3] & 31);
            i += 3;
        }
    return types;
}
constexpr uint32_t idr = 1u << 5, sps = 1u << 7;
}

bool H264Encoder::open(ID3D11Device* device, unsigned width, unsigned height, unsigned fps, unsigned bitrate,
                       std::string& error) {
    close();
    const MFT_REGISTER_TYPE_INFO input{MFMediaType_Video, MFVideoFormat_NV12};
    const MFT_REGISTER_TYPE_INFO output{MFMediaType_Video, MFVideoFormat_H264};
    for (const bool hardware : {true, false}) {
        IMFActivate** list = nullptr;
        UINT32 count = 0;
        winrt::com_ptr<IMFAttributes> filter;
        if (hardware) {
            // Only encoders on the GPU that holds the captured textures.
            winrt::com_ptr<IDXGIDevice> dxgi;
            winrt::com_ptr<IDXGIAdapter> adapter;
            DXGI_ADAPTER_DESC description{};
            if (FAILED(device->QueryInterface(dxgi.put())) || FAILED(dxgi->GetAdapter(adapter.put())) ||
                FAILED(adapter->GetDesc(&description)) || FAILED(MFCreateAttributes(filter.put(), 1)) ||
                FAILED(filter->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const UINT8*>(&description.AdapterLuid),
                                       sizeof(LUID))))
                continue;
        }
        const UINT32 flags = hardware ? MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER
                                      : MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER;
        if (FAILED(MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, flags, &input, &output, filter.get(), &list, &count)))
            continue;
        bool opened = false;
        for (UINT32 i = 0; i < count; ++i) {
            if (!opened) {
                opened = configure(list[i], hardware, device, width, height, fps, bitrate);
                if (!opened) close();
            }
            list[i]->Release();
        }
        CoTaskMemFree(list);
        if (opened) return true;
    }
    error = "No usable H.264 encoder was found on this PC.";
    return false;
}

bool H264Encoder::configure(IMFActivate* activate, bool hardware, ID3D11Device* device, unsigned width,
                            unsigned height, unsigned fps, unsigned bitrate) {
    wchar_t friendly[128]{};
    activate->GetString(MFT_FRIENDLY_NAME_Attribute, friendly, 128, nullptr);
    char utf8[256]{};
    WideCharToMultiByte(CP_UTF8, 0, friendly, -1, utf8, sizeof(utf8), nullptr, nullptr);
    name_ = utf8;
    if (FAILED(activate->ActivateObject(IID_PPV_ARGS(transform_.put())))) return false;
    activate_.copy_from(activate);
    device_.copy_from(device);
    device->GetImmediateContext(context_.put());
    width_ = width;
    height_ = height;
    fps_ = fps;
    hardware_ = hardware;

    winrt::com_ptr<IMFAttributes> attributes;
    if (SUCCEEDED(transform_->GetAttributes(attributes.put()))) {
        attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        if (hardware) attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
    }
    if (hardware) {
        UINT token = 0;
        if (!transform_.try_as(events_) || FAILED(MFCreateDXGIDeviceManager(&token, manager_.put())) ||
            FAILED(manager_->ResetDevice(device, token)) ||
            FAILED(transform_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                              reinterpret_cast<ULONG_PTR>(manager_.get()))))
            return false;
    }
    transform_.try_as(codec_);
    applySettings(bitrate);

    winrt::com_ptr<IMFMediaType> outputType;
    if (FAILED(MFCreateMediaType(outputType.put()))) return false;
    outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outputType->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
    outputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    // Baseline has no frame reordering, so no decoder adds a reordering delay.
    outputType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base);
    MFSetAttributeSize(outputType.get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(outputType.get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(outputType.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    outputType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    outputType->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    outputType->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    outputType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    if (FAILED(transform_->SetOutputType(0, outputType.get(), 0))) return false;
    applySettings(bitrate); // Vendors differ in whether these must precede or follow the type.

    winrt::com_ptr<IMFMediaType> inputType;
    if (FAILED(MFCreateMediaType(inputType.put()))) return false;
    inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inputType.get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(inputType.get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(inputType.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    inputType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    inputType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    if (FAILED(transform_->SetInputType(0, inputType.get(), 0))) return false;

    inputCredits_ = 0;
    return SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) &&
           SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
}

void H264Encoder::applySettings(unsigned bitrate) {
    if (!codec_) return;
    setCodec(codec_.get(), CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
    setCodec(codec_.get(), CODECAPI_AVEncCommonMeanBitRate, bitrate);
    setCodec(codec_.get(), CODECAPI_AVLowLatencyMode, 1, true);
    setCodec(codec_.get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    // Keyframes are sent on request; this is only a slow safety net.
    setCodec(codec_.get(), CODECAPI_AVEncMPVGOPSize, fps_ * 10);
}

void H264Encoder::setBitrate(unsigned bitrate) {
    if (codec_) setCodec(codec_.get(), CODECAPI_AVEncCommonMeanBitRate, bitrate);
}

// Handles encoder events until it accepts input (untilInput) or has delivered a frame.
bool H264Encoder::pump(bool untilInput, unsigned timeoutMs, std::vector<Output>& out) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    const size_t before = out.size();
    for (;;) {
        winrt::com_ptr<IMFMediaEvent> event;
        const HRESULT hr = events_->GetEvent(MF_EVENT_FLAG_NO_WAIT, event.put());
        if (hr == MF_E_NO_EVENTS_AVAILABLE) {
            if (untilInput ? inputCredits_ > 0 : out.size() > before) return true;
            if (std::chrono::steady_clock::now() >= deadline) return !untilInput;
            // A plain sleep takes 15.6 ms while this app's windows are covered or minimized,
            // which would halve the frame rate and triple the delay.
            LARGE_INTEGER due;
            due.QuadPart = -5000; // 0.5 ms
            if (timer_ && SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE))
                WaitForSingleObject(timer_.get(), 5);
            else std::this_thread::sleep_for(std::chrono::microseconds(500));
            continue;
        }
        MediaEventType type = MEUnknown;
        HRESULT status = S_OK;
        if (FAILED(hr) || FAILED(event->GetType(&type)) || FAILED(event->GetStatus(&status)) || FAILED(status))
            return false;
        if (type == METransformNeedInput) ++inputCredits_;
        else if (type == METransformHaveOutput) {
            HRESULT taken = takeOutput(out);
            // The event for this picture is spent, so collect it right after the type change.
            if (taken == MF_E_TRANSFORM_STREAM_CHANGE) taken = takeOutput(out);
            if (FAILED(taken) && taken != MF_E_TRANSFORM_STREAM_CHANGE && taken != MF_E_TRANSFORM_NEED_MORE_INPUT)
                return false;
        }
    }
}

HRESULT H264Encoder::takeOutput(std::vector<Output>& out) {
    MFT_OUTPUT_STREAM_INFO info{};
    transform_->GetOutputStreamInfo(0, &info);
    MFT_OUTPUT_DATA_BUFFER data{};
    winrt::com_ptr<IMFSample> own;
    if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
        winrt::com_ptr<IMFMediaBuffer> buffer;
        const DWORD size = info.cbSize ? info.cbSize : width_ * height_ * 2;
        if (FAILED(MFCreateSample(own.put())) || FAILED(MFCreateMemoryBuffer(size, buffer.put())) ||
            FAILED(own->AddBuffer(buffer.get())))
            return E_OUTOFMEMORY;
        data.pSample = own.get();
    }
    DWORD status = 0;
    const HRESULT hr = transform_->ProcessOutput(0, 1, &data, &status);
    winrt::com_ptr<IMFCollection> collection;
    collection.attach(data.pEvents);
    winrt::com_ptr<IMFSample> sample;
    if (own) sample = own;
    else sample.attach(data.pSample);
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        winrt::com_ptr<IMFMediaType> type;
        if (SUCCEEDED(transform_->GetOutputAvailableType(0, 0, type.put())))
            transform_->SetOutputType(0, type.get(), 0);
        return hr;
    }
    if (FAILED(hr) || !sample) return FAILED(hr) ? hr : E_FAIL;

    winrt::com_ptr<IMFMediaBuffer> buffer;
    BYTE* bytes = nullptr;
    DWORD length = 0;
    if (FAILED(sample->ConvertToContiguousBuffer(buffer.put())) || FAILED(buffer->Lock(&bytes, nullptr, &length)))
        return E_FAIL;
    Output frame;
    const uint32_t types = nalTypes(bytes, length);
    frame.key = (types & idr) != 0;
    if (frame.key && !(types & sps)) {
        // Some encoders publish SPS/PPS only through the media type.
        if (parameterSets_.empty()) {
            winrt::com_ptr<IMFMediaType> type;
            UINT32 size = 0;
            if (SUCCEEDED(transform_->GetOutputCurrentType(0, type.put())) &&
                SUCCEEDED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) && size) {
                parameterSets_.resize(size);
                type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, parameterSets_.data(), size, nullptr);
            }
        }
        frame.bytes = parameterSets_;
    }
    frame.bytes.insert(frame.bytes.end(), bytes, bytes + length);
    buffer->Unlock();
    --inFlight_;
    if (!frame.bytes.empty()) out.push_back(std::move(frame));
    return S_OK;
}

// Copies an NV12 texture to system memory for the software encoder.
bool H264Encoder::readback(ID3D11Texture2D* texture, IMFMediaBuffer** buffer) {
    if (!staging_) {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.MiscFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, staging_.put()))) return false;
    }
    context_->CopyResource(staging_.get(), texture);
    const DWORD size = width_ * height_ * 3 / 2;
    BYTE* target = nullptr;
    if (FAILED(MFCreateMemoryBuffer(size, buffer)) || FAILED((*buffer)->Lock(&target, nullptr, nullptr))) return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const bool ok = SUCCEEDED(context_->Map(staging_.get(), 0, D3D11_MAP_READ, 0, &mapped));
    if (ok) {
        const auto* source = static_cast<const BYTE*>(mapped.pData);
        // The interleaved chroma plane directly follows the luma plane.
        for (unsigned row = 0; row < height_ * 3 / 2; ++row)
            std::memcpy(target + size_t(row) * width_, source + size_t(row) * mapped.RowPitch, width_);
        context_->Unmap(staging_.get(), 0);
    }
    (*buffer)->Unlock();
    (*buffer)->SetCurrentLength(size);
    return ok;
}

bool H264Encoder::encode(ID3D11Texture2D* nv12, bool key, int64_t time100ns, std::vector<Output>& out) {
    // The caller recycles input textures; never let the encoder fall that far behind.
    if (!transform_ || inFlight_ >= 4) return false;
    winrt::com_ptr<IMFMediaBuffer> buffer;
    if (hardware_) {
        if (!pump(true, 500, out)) return false;
        if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), nv12, 0, FALSE, buffer.put()))) return false;
        winrt::com_ptr<IMF2DBuffer> surface;
        DWORD length = 0;
        if (buffer.try_as(surface) && SUCCEEDED(surface->GetContiguousLength(&length))) buffer->SetCurrentLength(length);
    } else if (!readback(nv12, buffer.put())) return false;

    winrt::com_ptr<IMFSample> sample;
    if (FAILED(MFCreateSample(sample.put())) || FAILED(sample->AddBuffer(buffer.get()))) return false;
    sample->SetSampleTime(time100ns);
    sample->SetSampleDuration(10000000 / fps_);
    if (key && codec_) setCodec(codec_.get(), CODECAPI_AVEncVideoForceKeyFrame, 1);
    if (FAILED(transform_->ProcessInput(0, sample.get(), 0))) return false;
    ++inFlight_;
    if (hardware_) {
        --inputCredits_;
        return pump(false, 40, out);
    }
    for (;;) {
        const HRESULT hr = takeOutput(out);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
        if (FAILED(hr) && hr != MF_E_TRANSFORM_STREAM_CHANGE) return false;
    }
}

void H264Encoder::close() {
    if (transform_) {
        transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }
    codec_ = nullptr;
    events_ = nullptr;
    transform_ = nullptr;
    if (activate_) activate_->ShutdownObject();
    activate_ = nullptr;
    manager_ = nullptr;
    staging_ = nullptr;
    context_ = nullptr;
    device_ = nullptr;
    parameterSets_.clear();
    inputCredits_ = inFlight_ = 0;
}
