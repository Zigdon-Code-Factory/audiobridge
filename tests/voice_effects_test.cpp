#include "voice_effects.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <random>
#include <thread>

static float rms(const std::vector<float>& x, size_t start=0) {
    double sum=0; for(size_t i=start;i<x.size();++i) sum+=x[i]*x[i];
    return static_cast<float>(std::sqrt(sum/(x.size()-start)));
}
static std::vector<float> speechLike(size_t count=48000) {
    // Voiced speech-like harmonic bursts (modulated pitch + syllable envelope) so denoisers preserve it.
    std::vector<float> x(count, 0.f);
    double phase = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const double t = static_cast<double>(i) / 48000.0;
        const double env = (t >= 0.15 && t <= 0.85) ? std::max(0.0, std::sin(6.283185307179586 * 3.0 * (t - 0.15))) : 0.0;
        const double f0 = 140.0 + 40.0 * std::sin(6.283185307179586 * 2.2 * t);
        phase += 6.283185307179586 * f0 / 48000.0;
        double s = 0.0;
        for (int h = 1; h <= 10; ++h) s += std::sin(h * phase) / (h * (1.0 + 0.12 * h));
        x[i] = static_cast<float>(0.18 * env * s);
    }
    return x;
}
static std::vector<float> tone(float hz, size_t count=48000) {
    std::vector<float> x(count);
    for(size_t i=0;i<count;++i) x[i]=.2f*std::sin(6.283185307179586*hz*i/48000);
    return x;
}
template<class F> void waitFor(F f) {
    auto until=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while (!f()) { assert(std::chrono::steady_clock::now()<until); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
}
int main(int argc,char** argv) {
    assert(argc==2);
    auto dir=std::filesystem::path(argv[1]).wstring();
    VoiceDsp dsp(dir);
    VoiceSettings bypass; bypass.noise=false; bypass.gate=false;
    auto x=tone(180,12345);
    auto y=dsp.render(x,bypass);
    assert(x==y);
    assert(dsp.render({},bypass).empty());
    // Arbitrary phone packet sizes must preserve every sample across 512-hop boundaries.
    dsp.reset(); std::vector<float> streamed;
    for(size_t i=0;i<x.size();) {
        auto n=std::min<size_t>((i%3+1)*120,x.size()-i);
        auto out=dsp.process(x.data()+i,n,bypass); streamed.insert(streamed.end(),out.begin(),out.end()); i+=n;
    }
    assert(streamed.size()==x.size()/512*512);
    assert(std::equal(streamed.begin(),streamed.end(),x.begin()));
    VoiceSettings low=bypass; low.lowCut=true;
    auto rumble=tone(25); auto filtered=dsp.render(rumble,low);
    assert(rms(filtered,24000)<.12f*rms(rumble,24000));
    auto voice=tone(300); filtered=dsp.render(voice,low);
    assert(std::abs(rms(filtered,24000)/rms(voice,24000)-1)<.03);
    auto voiceClip = speechLike(48000);
    std::mt19937 noiseRng(123);
    std::normal_distribution<float> whiteDist(0.f, 0.03f);
    std::vector<float> whiteNoise(48000);
    for (float& v : whiteNoise) v = whiteDist(noiseRng);

    // The dry/wet blend must line up after compensating each model's delay.
    std::vector<int> modelsToTest = {VoiceSettings::ModelDeepFilterNet3, VoiceSettings::ModelFastEnhancerL, VoiceSettings::ModelDpdfNet8};
    modelsToTest.push_back(VoiceSettings::ModelFastEnhancerV5);
    modelsToTest.push_back(VoiceSettings::ModelOpenAlTiny);
    modelsToTest.push_back(VoiceSettings::ModelFastEnhancerOpenAl);
    modelsToTest.push_back(VoiceSettings::ModelOpenAlTinyRefined);
    if (!VoiceDsp::enumerateGpuDevices().empty() && std::filesystem::exists(std::filesystem::path(dir) / L"inworld_realtime_fp16.onnx"))
        modelsToTest.push_back(VoiceSettings::ModelInworldGpu);
    if (VoiceDsp::enumerateGpuDevices().empty()) {
        VoiceSettings gpu = bypass; gpu.noise = true; gpu.model = VoiceSettings::ModelFastEnhancerV5Gpu;
        bool rejected = false;
        try { (void)dsp.render(x, gpu); } catch (const std::exception&) { rejected = true; }
        assert(rejected);
    }
    for (int model : modelsToTest) {
        VoiceSettings full = bypass; full.noise = true; full.model = model;
        auto wet = dsp.render(x, full); // warms session
        VoiceSettings blend = full; blend.strength = 20;
        auto mixed = dsp.render(x, blend);
        assert(wet.size() == x.size() && mixed.size() == x.size());
        for (size_t i = 0; i < x.size(); ++i) {
            assert(std::isfinite(wet[i]));
            assert(std::abs(mixed[i] - (.9f * wet[i] + .1f * x[i])) < 1e-5);
        }
        // Measure warm 1-second render time, speech preservation, noise suppression, and exact lag.
        auto t0 = std::chrono::steady_clock::now();
        auto cleanVoice = dsp.render(voiceClip, full);
        auto t1 = std::chrono::steady_clock::now();
        auto cleanNoise = dsp.render(whiteNoise, full);
        int bestLag = 0; double bestCorr = -1.0;
        for (int lag = -3000; lag <= 3000; ++lag) {
            double c = 0;
            for (size_t i = 7200; i < 40800; ++i)
                c += voiceClip[i] * cleanVoice[static_cast<size_t>(static_cast<int>(i) + lag)];
            if (c > bestCorr) { bestCorr = c; bestLag = lag; }
        }
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const float speechInRms = rms(voiceClip, 7200), speechOutRms = rms(cleanVoice, 7200);
        const float noiseInRms = rms(whiteNoise, 9600), noiseOutRms = rms(cleanNoise, 9600);
        std::cout << "Model " << model << ": warm 1.0s=" << ms << "ms (RTF=" << (ms / 1000.0)
                  << "), peakLag=" << bestLag
                  << ", speechRatio=" << (speechOutRms / speechInRms)
                  << ", noiseAtten=" << (noiseOutRms / noiseInRms) << "\n";
        assert(speechOutRms > 0.35f * speechInRms);
        assert(noiseOutRms < 0.25f * noiseInRms);
        assert(std::abs(bestLag) <= 24);
        // Verify arbitrary packet sizes work cleanly across each model's hop boundary.
        dsp.reset();
        std::vector<float> modelStreamed;
        for (size_t i = 0; i < x.size();) {
            auto n = std::min<size_t>((i % 3 + 1) * 120, x.size() - i);
            auto out = dsp.process(x.data() + i, n, full);
            modelStreamed.insert(modelStreamed.end(), out.begin(), out.end());
            i += n;
        }
        assert(!modelStreamed.empty());
        for (float v : modelStreamed) assert(std::isfinite(v));
    }
    // Switch the same live DSP between CPU and each DirectML adapter, checking
    // that waveform/state ordering and delay compensation agree across exports.
    for (const auto& entry : {std::pair{VoiceSettings::ModelFastEnhancerV5, VoiceSettings::ModelFastEnhancerV5Gpu},
                              std::pair{VoiceSettings::ModelGarbleV6, VoiceSettings::ModelGarbleV6Gpu},
                              std::pair{VoiceSettings::ModelOpenAlTiny, VoiceSettings::ModelOpenAlTinyGpu},
                              std::pair{VoiceSettings::ModelFastEnhancerOpenAl, VoiceSettings::ModelFastEnhancerOpenAlGpu},
                              std::pair{VoiceSettings::ModelOpenAlTinyRefined, VoiceSettings::ModelOpenAlTinyRefinedGpu}}) {
        VoiceSettings cpu = bypass; cpu.noise = true; cpu.model = entry.first;
        const auto reference = dsp.render(voiceClip, cpu);
        assert(dsp.activeGpuDevice() == -1 && reference.size() == voiceClip.size() && rms(reference) > .001f);
        for (const auto& device : VoiceDsp::enumerateGpuDevices()) {
            VoiceSettings gpu = cpu; gpu.model = entry.second; gpu.gpuDevice = device.id;
            auto restored = dsp.render(voiceClip, gpu);
            assert(dsp.activeGpuDevice() == device.id && restored.size() == reference.size());
            // v5 uses a different STFT implementation on GPU. Compare the
            // whole clip so a transient at a silence boundary cannot dominate.
            std::vector<float> difference(restored.size());
            for (size_t i = 0; i < restored.size(); ++i)
                difference[i] = restored[i] - reference[i];
            const bool usesDmlStft = entry.first == VoiceSettings::ModelFastEnhancerV5 ||
                                     entry.first == VoiceSettings::ModelFastEnhancerOpenAl;
            const float tolerance = usesDmlStft ? .01f : .0001f;
            assert(rms(difference) < tolerance * rms(reference));
            assert(VoiceSettings::parse(gpu.serialize()) == gpu);
        }
        assert(dsp.render(voiceClip, cpu) == reference && dsp.activeGpuDevice() == -1);
    }
    VoiceSettings full=bypass; full.noise=true;
    VoiceSettings blend=full; blend.strength=20;
    auto mixed=dsp.render(x,blend);
    auto boostedSettings = blend;
    boostedSettings.makeupDb = 6;
    auto boosted = dsp.render(x, boostedSettings);
    assert(std::abs(rms(boosted) / rms(mixed) - std::pow(10.f, 6.f/20)) < .001f);
    assert(VoiceSettings::parse(boostedSettings.serialize()) == boostedSettings);
    // Large boosts are soft-limited instead of hard-clipped at full scale.
    auto loud = x; for (float& v : loud) v *= 2.5f;
    boostedSettings.makeupDb = 12;
    auto limited = dsp.render(loud, boostedSettings);
    float limitedPeak = 0;
    for (float v : limited) { assert(std::isfinite(v)); limitedPeak = std::max(limitedPeak, std::abs(v)); }
    assert(limitedPeak <= .9f && limitedPeak > .8f);   // held near the -1 dBFS ceiling
    // Gain reduction follows peaks and releases, so only a few samples sit at the ceiling.
    const auto atCeiling = std::count_if(limited.begin(), limited.end(), [](float v) { return std::abs(v) >= .885f; });
    assert(atCeiling < static_cast<long long>(limited.size() / 50));
    assert(VoiceSettings::parse("1 6 1 50 300 0 99").makeupDb == 12);
    assert(VoiceSettings::parse("1 6 1 50 300 0").makeupDb == 0);
    assert(VoiceSettings::parse("1 6 1 50 300 0").model == VoiceSettings::ModelDeepFilterNet3);
    assert(VoiceSettings::parse("1 6 1 50 300 0 0 1").model == VoiceSettings::ModelFastEnhancerL);
    assert(VoiceSettings::parse("1 6 1 50 300 0 3 2").model == VoiceSettings::ModelDpdfNet8);
    assert(VoiceSettings::parse("1 6 1 50 300 0 3 3").model == VoiceSettings::ModelInworldGpu);
    assert(VoiceSettings::parse("1 6 1 50 300 0 3 4").model == VoiceSettings::ModelFastEnhancerV5);
    assert(VoiceSettings::parse("1 6 1 50 300 0 3 4").serialize() == "1 6 1 50 300 0 3 4");
    assert(VoiceSettings::parse("1 6 1 50 300 0 3 99").model == VoiceSettings::ModelCount - 1);
    assert(VoiceSettings::parse("1 6 1 50 300 0 0 1").serialize() == "1 6 1 50 300 0 0 1");
    assert(VoiceSettings::parse("1 6 1 50 300 0 4 2").serialize() == "1 6 1 50 300 0 4 2");
    assert(VoiceSettings::parse("1 6 1 50 300 0 0 0").serialize() == "1 6 1 50 300 0");
    assert(VoiceSettings::parse("1 6 1 50 300 0 6 3 1").gpuDevice == 1);
    assert(VoiceSettings::parse("1 6 1 50 300 0 6 3 1").serialize() == "1 6 1 50 300 0 6 3 1");
    assert(VoiceSettings::parse("1 6 1 50 300 0 6 3 -1").serialize() == "1 6 1 50 300 0 6 3");
    assert(VoiceSettings::parse("1 6 1 50 300 0 6 3 99").gpuDevice == 31);
    // Real VAD must eventually close on sustained silence and reset reproducibly.
    auto silence=std::vector<float>(48000,0.f);
    VoiceSettings gated; gated.noise=false;
    assert(rms(dsp.render(silence,gated))==0);
    std::mt19937 rng(42); std::normal_distribution<float> noise(0,.01f);
    auto background=silence;
    for(float& v : background) v=noise(rng);
    auto gatedNoise=dsp.render(background,gated);
    assert(rms(gatedNoise,36000)<.05f*rms(background,36000));
    auto a=dsp.render(x,gated), b=dsp.render(x,gated); assert(a==b);
    assert(VoiceSettings::parse("0 20 1 35 800 1").serialize()=="0 20 1 35 800 1");
    assert(VoiceSettings::parse("1 -10 1 500 9000 1").serialize()=="1 0 1 90 1500 1");
    {
        std::mutex mutex; size_t received=0;
        VoiceEffects effects(dir,bypass,[&](const float*,unsigned frames) {
            assert(frames <= 960);
            std::lock_guard<std::mutex> lock(mutex); received+=frames;
        });
        waitFor([&]{return effects.stateJson().find("\"ready\":true")!=std::string::npos;});
        effects.push(x.data(),4096);
        waitFor([&]{std::lock_guard<std::mutex> lock(mutex); return received==4096;});
        effects.record(true);
        for(int i=0;i<8;++i) { effects.push(x.data(),512); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
        effects.record(false);
        waitFor([&]{return effects.stateJson().find("\"processed\":true")!=std::string::npos;});
        assert(effects.clipJson(false).find("data:audio/wav;base64,UklGR")!=std::string::npos);
        assert(effects.clipJson(false)==effects.clipJson(true));
        effects.setSettings(low);
        waitFor([&]{return effects.stateJson().find("\"processed\":true")!=std::string::npos;});
        assert(effects.clipJson(false)!=effects.clipJson(true));
        // Bound recordings even if the network sends faster than the inference worker.
        effects.record(true);
        for(int i=0;i<500;++i) effects.push(x.data(),960);
        assert(effects.stateJson().find("\"recording\":false")!=std::string::npos);
        assert(effects.stateJson().find("\"duration\":10.000000")!=std::string::npos);
        waitFor([&]{return effects.stateJson().find("\"processed\":true")!=std::string::npos;});
        effects.record(true); effects.push(x.data(),512); effects.reset();
        assert(effects.stateJson().find("\"recording\":false")!=std::string::npos);
        // Verify live CPU/GPU telemetry and CPU vs GPU active-device reporting.
        waitFor([&]{return effects.stateJson().find("\"telemetryReady\":true")!=std::string::npos;});
        VoiceSettings feCpu = bypass; feCpu.noise = true; feCpu.model = VoiceSettings::ModelFastEnhancerL;
        effects.setSettings(feCpu);
        for (int i = 0; i < 40; ++i) { effects.push(x.data(), 480); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        auto cpuState = effects.stateJson();
        std::cout << "Telemetry (FastEnhancer-L CPU): " << cpuState << "\n";
        assert(cpuState.find("\"cpuName\":\"") != std::string::npos);
        assert(cpuState.find("\"runningOn\":\"cpu\"") != std::string::npos);
        assert(cpuState.find("\"activeGpu\":-1") != std::string::npos);
        assert(cpuState.find("\"cpuUsagePct\":") != std::string::npos);
        assert(cpuState.find("\"gpuUsagePct\":") != std::string::npos);
        if (!VoiceDsp::enumerateGpuDevices().empty()) {
            for (int model : {VoiceSettings::ModelGarbleV6Gpu, VoiceSettings::ModelFastEnhancerV5Gpu}) {
                auto config = feCpu;
                config.model = model;
                config.gpuDevice = VoiceDsp::enumerateGpuDevices().front().id;
                effects.setSettings(config);
                waitFor([&]{return effects.stateJson().find("\"runningOn\":\"gpu\"") != std::string::npos;});
                effects.push(voiceClip.data(), 2400);
                config.model = VoiceSettings::ModelFastEnhancerV5;
                effects.setSettings(config);
                waitFor([&]{return effects.stateJson().find("\"runningOn\":\"cpu\"") != std::string::npos;});
                assert(effects.stateJson().find("\"activeGpu\":-1") != std::string::npos);
            }
        }
        if (!VoiceDsp::enumerateGpuDevices().empty() && std::filesystem::exists(std::filesystem::path(dir) / L"inworld_realtime_fp16.onnx")) {
            VoiceSettings gpuCfg = bypass; gpuCfg.noise = true; gpuCfg.model = VoiceSettings::ModelInworldGpu; gpuCfg.gpuDevice = -1;
            effects.setSettings(gpuCfg);
            waitFor([&]{return effects.stateJson().find("\"runningOn\":\"gpu\"") != std::string::npos;});
            for (int i = 0; i < 150; ++i) { effects.push(voiceClip.data() + ((i * 480) % 40000), 480); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
            auto gpuState = effects.stateJson();
            std::cout << "Telemetry (Inworld GPU): " << gpuState << "\n";
            assert(gpuState.find("\"activeGpu\":-1") == std::string::npos);
            assert(gpuState.find("\"runningOn\":\"gpu\"") != std::string::npos);
            // Switching back to a CPU model must release the GPU and report activeGpu = -1.
            effects.setSettings(feCpu);
            waitFor([&]{return effects.stateJson().find("\"activeGpu\":-1") != std::string::npos;});
            assert(effects.stateJson().find("\"runningOn\":\"cpu\"") != std::string::npos);
        }
#ifndef _WIN32
        if (VoiceDsp::enumerateGpuDevices().empty()) {
            // A GPU runtime without a usable device must not report GPU
            // acceleration or silence the microphone while recovery is needed.
            auto config = feCpu;
            config.model = VoiceSettings::ModelFastEnhancerV5Gpu;
            effects.setSettings(config);
            waitFor([&]{return effects.stateJson().find("\"recoverable\":true")!=std::string::npos;});
            auto unavailable = effects.stateJson();
            assert(unavailable.find("\"ready\":false") != std::string::npos);
            assert(unavailable.find("\"activeGpu\":-1") != std::string::npos);
            size_t before;
            { std::lock_guard<std::mutex> lock(mutex); before = received; }
            effects.push(x.data(),480);
            waitFor([&]{std::lock_guard<std::mutex> lock(mutex);return received>before;});
            effects.setSettings(feCpu);
            waitFor([&]{return effects.stateJson().find("\"ready\":true")!=std::string::npos;});
            assert(effects.stateJson().find("\"runningOn\":\"cpu\"") != std::string::npos);
        }
#endif
        effects.stop();
        assert(received>0);
    }
    {
        std::atomic<unsigned> received{0};
        VoiceEffects missing(dir+L"/missing",{},[&](const float*,unsigned n) { received+=n; });
        waitFor([&]{return missing.stateJson().find("\"error\":\"\"")==std::string::npos;});
        missing.push(x.data(),120);
        waitFor([&]{return received.load()==120;});
        assert(missing.stateJson().find("\"ready\":false")!=std::string::npos);
    }
    std::cout << "Voice effects: real models, packet boundaries, alignment, rumble, VAD, recording, rerender and fallback passed\n";
}
