#pragma once
// Keep the exact production Windows UI as the baseline; adapt only Linux
// platform terminology and routing/update guidance. The controls/JS stay shared.
#include "../../windows/src/gui_html.h"
#include <string>
namespace gui_html {
inline void replaceAll(std::string& text,const std::string& from,const std::string& to) {
    for(size_t p=0;(p=text.find(from,p))!=std::string::npos;p+=to.size())text.replace(p,from.size(),to);
}
inline std::string linuxHtml(){
    std::string html=HTML_CONTENT;
    replaceAll(html,"Windows desktop","Linux desktop");
    replaceAll(html,"Windows Firewall","your Linux firewall (UDP 4011 and 4012)");
    replaceAll(html,"Windows playback bus","system playback device");
    replaceAll(html,"Windows default","System default");
    replaceAll(html,"Windows privacy settings","Linux sound and application permission settings");
    replaceAll(html,"Windows microphone access","Linux microphone permissions");
    replaceAll(html,"AudioBridge Server / Windows","AudioBridge Server / Linux");
    replaceAll(html,"This updates Windows only; your phone has its own update button.","This updates a user-owned Linux server bundle only; packaged installs use your package manager.");
    replaceAll(html,"The complete Windows release","The matching Linux server bundle");
    replaceAll(html,"installed drivers","system audio configuration");
    replaceAll(html,"onnxruntime.dll","lib/libonnxruntime.so.1");
    replaceAll(html,"audiobridge-server.exe","audiobridge-server");
    replaceAll(html,"DirectML","Linux GPU provider");
    replaceAll(html,"<div class=\"model-table-wrap\">","<p class=\"route-note\">GPU variants require a GPU-enabled ONNX Runtime (CUDA or ROCm/MIGraphX). Model timing recommendations are from the Windows baseline; measure Linux performance on your hardware.</p><div class=\"model-table-wrap\">");
    replaceAll(html,"Wi-Fi voice priority","DSCP EF voice priority");
    replaceAll(html,"VB-CABLE","AudioBridge virtual microphone");
    replaceAll(html,"CABLE Output guide","Linux virtual microphone");
    // Rewrite Windows routing instructions without altering the control IDs.
    auto a=html.find("<details class=\"subdrawer\"><summary><span>Headset setup checklist");
    if(a!=std::string::npos){
        auto b=html.find("</details>",a);
        if(b!=std::string::npos)html.replace(a,b+10-a,R"html(<details class="subdrawer"><summary><span>Headset setup checklist</span><span class="summary-info">Linux virtual microphone</span></summary><div class="details-content help-copy"><ol><li>Use <strong>System audio</strong> and choose the playback device used by games and calls.</li><li>Choose <strong>AudioBridge Microphone</strong> as the microphone destination. AudioBridge creates a virtual source through PulseAudio or pipewire-pulse.</li><li>Choose AudioBridge Microphone in the calling app. Enable the receiver microphone or select a PC microphone.</li><li>Use headphones and verify the calling app's input meter. Do not route the microphone bus back into the captured output.</li></ol><p>If the virtual source is unavailable, check the audio service or choose another destination.</p></div></details>)html");
    }
    a=html.find("function updateDriverGuidance(");
    auto b=html.find("function updatePairRequest(",a);
    if(a!=std::string::npos&&b!=std::string::npos)html.replace(a,b-a,R"js(function updateDriverGuidance(outDevices) {
    var select = document.getElementById('outDeviceSelect');
    var selected = select.selectedOptions.length ? select.selectedOptions[0].textContent : '';
    var ready = outDevices.some(name => /^AudioBridge Microphone$/.test(name));
    var unavailable = outputUnavailable(confirmedState) || /unavailable/i.test(selected);
    document.getElementById('outputReadiness').hidden = !unavailable;
    setText('outputReadiness', 'Microphone destination unavailable. Audio is not reaching this destination. Reconnect it or select a working output.');
    document.getElementById('missingMicWarning').hidden = ready;
    document.getElementById('driverSetupStatus').hidden = unavailable;
    setText('driverSetupStatus', ready ? 'AudioBridge virtual microphone available.' : 'Virtual microphone unavailable. Check PulseAudio or PipeWire.');
    setText('routeMicStatus', /^AudioBridge Microphone$/.test(selected) ? 'Choose AudioBridge Microphone in your calling app.' : 'This route sends audio to the selected output. For calls, choose AudioBridge Microphone here and in your calling app.');
}
)js");
    a=html.find("<dialog id=\"micSetupDialog\"");
    b=html.find("</dialog>",a);
    if(a!=std::string::npos&&b!=std::string::npos)html.replace(a,b+9-a,R"html(<dialog id="micSetupDialog" aria-labelledby="micSetupTitle"><h2 id="micSetupTitle">Set up your receiver as a PC microphone</h2><p>AudioBridge creates a virtual microphone through PulseAudio or PipeWire. No Windows driver or virtual cable is required.</p><ol><li>Make sure PulseAudio or the pipewire-pulse compatibility service is running under your desktop session.</li><li>Select <strong>AudioBridge Microphone</strong> under Microphone destination and choose the same input in your calling app.</li><li>Enable the receiver microphone or choose a local PC microphone. Check the calling app input meter and avoid feedback.</li></ol><p>An unavailable entry is not ready. Check your sound service, or select another receiving destination.</p><p class="local-feedback" id="setupOpenError" role="status" hidden></p><div class="btn-row"><button class="btn primary" id="openCableDownload">Open Linux setup guide</button><button class="btn" id="closeMicSetup" autofocus>Done</button></div></dialog>)html");
    replaceAll(html,"Open https://vb-audio.com/Cable/ in your browser for the official installer and instructions.","Open the AudioBridge Linux README for setup instructions.");
    replaceAll(html,"Install a virtual input to send your phone mic into a calling app.","Check your PulseAudio or PipeWire service to enable the virtual input.");
    replaceAll(html,"Get AudioBridge virtual microphone","Linux microphone setup");
    replaceAll(html,"CABLE Input","AudioBridge Microphone");
    replaceAll(html,"CABLE Output","AudioBridge Microphone");
    replaceAll(html,"Controllers need the ViGEmBus driver.","Controllers need Linux /dev/uinput access.");
    // GPU enumeration determines whether accelerated variants are possible;
    // the default bundled runtime is CPU-only, external CUDA/ROCm builds can expose devices.
    replaceAll(html,"formatUsagePct(lastVoiceState.gpuUsagePct)","(lastVoiceState.gpuTelemetryReady === false ? 'unavailable' : formatUsagePct(lastVoiceState.gpuUsagePct))");
    replaceAll(html,"formatUsagePct(voice.gpuUsagePct)","(voice.gpuTelemetryReady === false ? 'unavailable' : formatUsagePct(voice.gpuUsagePct))");
    replaceAll(html,"GPU · Linux GPU provider FP32","GPU · Linux provider");
    replaceAll(html,"GPU · Linux GPU provider FP16","GPU · Linux provider");
    replaceAll(html,"voiceKnownGpus = devices || [];","voiceKnownGpus = devices || []; Array.from(document.getElementById('voiceModel').options).forEach(function(option) { if (String(option.value) === '3') option.disabled = !voiceKnownGpus.length; });");
    return html;
}
}
