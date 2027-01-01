#pragma once
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <codecapi.h>
#include <winrt/base.h>
#include <cstdint>
#include <string>
#include <vector>

// Low-latency H.264 through Media Foundation: the GPU's encoder when it has one, otherwise
// Microsoft's software encoder. Produces Annex B with SPS/PPS on every keyframe and no
// B-frames. Used by one thread that has initialized COM and MFStartup.
class H264Encoder {
public:
    struct Output {
        std::vector<uint8_t> bytes;
        bool key = false;
    };
    ~H264Encoder() { close(); }
    // Dimensions must be multiples of 16, so decoders have no cropping to apply.
    bool open(ID3D11Device* device, unsigned width, unsigned height, unsigned fps, unsigned bitrate,
              std::string& error);
    // `nv12` must stay unchanged until a few later frames have been encoded.
    bool encode(ID3D11Texture2D* nv12, bool key, int64_t time100ns, std::vector<Output>& out);
    void close();
    bool isOpen() const { return transform_ != nullptr; }
    // Whether every submitted picture has come out again.
    bool idle() const { return inFlight_ <= 0; }
    void setBitrate(unsigned bitrate);
    bool isHardware() const { return hardware_; }
    const std::string& name() const { return name_; }

private:
    bool configure(IMFActivate* activate, bool hardware, ID3D11Device* device, unsigned width, unsigned height,
                   unsigned fps, unsigned bitrate);
    bool pump(bool untilInput, unsigned timeoutMs, std::vector<Output>& out);
    HRESULT takeOutput(std::vector<Output>& out);
    void applySettings(unsigned bitrate);
    bool readback(ID3D11Texture2D* texture, IMFMediaBuffer** buffer);

    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<ID3D11Texture2D> staging_;
    winrt::com_ptr<IMFDXGIDeviceManager> manager_;
    winrt::com_ptr<IMFActivate> activate_;
    winrt::com_ptr<IMFTransform> transform_;
    winrt::com_ptr<IMFMediaEventGenerator> events_;
    winrt::com_ptr<ICodecAPI> codec_;
    std::vector<uint8_t> parameterSets_;
    std::string name_;
    unsigned width_ = 0, height_ = 0, fps_ = 60;
    int inputCredits_ = 0, inFlight_ = 0;
    winrt::handle timer_{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                TIMER_ALL_ACCESS)};
    bool hardware_ = false;
};
