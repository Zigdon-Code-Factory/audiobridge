# AudioBridge Virtual Speakers (`audiobridge_vad.sys`)

For the app-lifetime **AudioBridge Microphone** capture driver, service, build,
signing status, and validation steps, see [MICROPHONE.md](MICROPHONE.md).
The speaker/tap driver documented below is independent.

This experimental Windows 10/11 **WaveRT virtual speaker driver** is intended
to reduce loopback capture buffering by providing a direct tap. It is not
installed by the 0.3.2 release. The normal server works without it through
WASAPI loopback. It is separate from the optional capture-only AudioBridge
Microphone driver; neither is a release-certified VB-CABLE replacement.

## Intended capture quantum: 1.0–2.67 ms

The figures below describe the design's target engine/wakeup intervals, not
verified end-to-end audio latency or a guarantee on physical hardware.

1. **Native WaveRT Notification Support (`IMiniportWaveRTStreamNotification`):**
   - Exposes **"AudioBridge Virtual Speakers"** (`48 kHz` stereo 32-bit IEEE float & 16-bit PCM).
   - `audiobridge-server.exe` opens a silent companion `IAudioClient3::InitializeSharedAudioStream(..., 128, ...)` stream on the endpoint, switching Windows `audiodg.exe` from `480`-frame (`10.0 ms`) ticks down to **`128`-frame (`2.67 ms`)** ticks (or `48`-frame `1.0 ms` in Exclusive mode).
2. **Direct Zero-Copy Kernel Tap (`\\.\AudioBridgeTap`):**
   - Standard WASAPI `AUDCLNT_STREAMFLAGS_LOOPBACK` buffers `480` frames (`10.0 ms`) inside `audiodg.exe` even when the render engine runs at `128` frames.
   - Instead, `audiobridge_vad.sys` copies each freshly rendered `48–128`-frame WaveRT DMA quantum directly into a page-aligned shared-memory ring buffer (`AudioBridgeTapSharedBuffer` in `common/audiobridge_tap.h`) mapped into `audiobridge-server.exe` via `IOCTL_AUDIOBRIDGE_MAP_BUFFER`, and wakes `audiobridge-server.exe` immediately (`< 0.1 ms`) via `KeSetEvent` (`IOCTL_AUDIOBRIDGE_REGISTER_EVENT`).
3. **Automatic Detection & Seamless Fallback:**
   - `AudioCapture::initialize()` automatically checks for `\\.\AudioBridgeTap` when capturing `AudioBridge Virtual Speakers` (or default output). When loaded, it uses the direct `2.67 ms` kernel tap; when not installed yet, it automatically falls back to event-driven WASAPI Loopback.

## Building & Signing on Windows 11

1. Install the matching Windows Driver Kit (`WDK`) for Windows SDK `10.0.26100.0`:
   ```powershell
   winget install Microsoft.WindowsWDK.10.0.26100
   ```
2. Compile `audiobridge_vad.sys`:
   ```powershell
   .\build_driver.ps1 -TestSign
   ```
3. **Driver signing and validation:**
   - Windows enforces kernel-mode driver signing. Use a properly signed package
     for normal installation; follow Microsoft's [driver signing guidance](https://learn.microsoft.com/en-us/windows-hardware/drivers/develop/signing-a-driver-for-public-release).
   - The `-TestSign` option is for controlled driver-development systems, not
     production distribution. Use a dedicated test VM and follow Microsoft's
     supported test-signing procedure rather than changing boot security on an
     everyday PC. The separate installer is `install_driver.ps1`.

No new live speaker-driver validation is reported in the 0.3.2 release. Test
kernel stability, routing, actual capture periods, underruns and latency on
the target system before relying on it. See the [Windows server guide](../README.md).
