# AudioBridge 0.4.1

[Download 0.4.1](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1)
· [Upgrade instructions](UPDATING.md) · [Validation results](https://github.com/Zigdon-Code-Factory/audiobridge/blob/v0.4.1/REVIEW.md)

Update the **Android client** for the Back gesture fix and the **server**
for disconnect diagnostics. You can update them separately. This patch
keeps the 0.4.0 protocol and audio formats, pairings and settings. Android
build 21 retains the application ID and signing identity.

## Fixed in 0.4.1

- **Android Back** now sends the main screen to the background during a
  connection, including while connecting or pairing. This keeps the active
  audio session and Bluetooth route together with the app. Back still closes
  a dialog or steps out of the viewer first.
- **Tapping the streaming notification** brings the running task forward.
  Previously, reopening the app after Back could show the disconnected screen
  while audio was still running. To end a session yourself, use **Disconnect**
  in the app or **Stop** in the notification.
- **Server logs** now identify four causes of a session ending. Look for
  `[NET]` in `audiobridge.log` beside the Windows server executable or in the
  Linux or macOS server's terminal output.

| Message | What it means |
| --- | --- |
| `sent CTRL_DISCONNECT` | The client asked to end the session. This alone cannot identify which action triggered it. |
| `timed out (no packet for 5s)` | The server stopped hearing from the client for more than five seconds. |
| `dropped after 5 DTLS send errors` | The server reached its send failure limit. Video packet send failures do not count toward it. |
| `revoked` | The server ended the session on a revocation request. Check the paired device list to confirm removal was saved. |

The release includes the legacy Android filename `AudioBridge-Android.apk`
for older updaters. iOS still requires a local Xcode build.

## AudioBridge 0.4.0

A major feature release adding low-latency **window and display video streaming**,
a top-level **Video sharing** toggle on the server, and optional **remote mouse
and game controller input** alongside existing encrypted audio streaming.
Android build 20 retains the application ID and existing signing identity.

### New in 0.4.0

- **Window and display video streaming** lets up to two Admin clients watch
  available windows or displays on each server while audio continues over
  the same encrypted DTLS session.
  - **Windows server:** Windows Graphics Capture, D3D11 scaling and Media
    Foundation H.264 encoding.
  - **Linux server:** X11/XComposite/XRandR capture + OpenH264 encoding with EWMH
    **Keep in view** support.
  - **macOS server:** ScreenCaptureKit and VideoToolbox H.264 encoding on
    macOS 12.3 or newer, plus Admin and Read only device permissions.
  - **Clients (Android, iOS, macOS, Linux):** native H.264 decoding, XOR parity
    packet recovery, adaptive bitrate, per-server quality and frame-rate presets
    (30/60 fps and 90/120 fps on compatible displays), **Keep in view**, live
    latency readout, pinch-to-zoom, and quick window switching.
- **Video sharing** defaults to on where supported. Turning it off in the
  main server window stops active video, pauses remote input and blocks
  window listing and capture. The server warns if it cannot save the setting.
- **Remote mouse and game controller input:** gated separately by **Devices →
  Allow remote control** (off by default) and active video sharing.
  - Touchpad/mouse control inside the watched window on mobile and desktop
    clients (Windows SendInput, Linux XTest, macOS CoreGraphics).
  - Virtual Xbox 360 game controller support from USB/Bluetooth gamepads
    connected to Android, iOS, macOS, or Linux clients (Windows ViGEmBus driver,
    Linux `/dev/uinput`).

Upgrade both the server and client to 0.4.0 or later for window video streaming
and remote input. Existing pairings and settings are retained. New pairings
start as **Read only** until granted **Admin** on the server. All standard asset
names and the legacy Android APK alias are retained. iOS remains source-build
only. See [validation history](REVIEW.md).

## AudioBridge 0.3.3

A patch release for Windows/Linux desktop controls and all Flutter clients.
Android build 19 retains the application ID and existing signing identity.

- PC permission snapshots and queued desktop commands now run on the native
  GUI event loop even when the desktop window is minimized and webview timers
  are throttled. The three-second permission expiry and Admin enforcement
  remain unchanged.
- The client distinguishes a stale permission snapshot from an unsupported
  server, avoids presenting stale capture status as current, and clears the
  stale warning when fresh status arrives. Unconfirmed requests remain
  explicitly marked as unconfirmed.
- Verified the fix on a physical Pixel 7 Pro: encrypted streaming, Read only
  and Admin transitions, PC media play/pause, and Antlion PC microphone
  passthrough off/on. Permission status remained fresh after 5 minutes
  31 seconds of a minimized Windows server, and microphone changes were
  confirmed again after the soak.

Upgrade both the server and client for the full fix. Existing pairings and
settings are retained; no protocol or audio format change is required.
All standard asset names and the legacy Android APK alias are retained.
iOS remains source-build only. See [validation history](REVIEW.md).

## AudioBridge 0.3.2

Documentation and packaging patch; the app version is 0.3.2 (Android build
18). No new audio or protocol features. See [client getting started](GETTING_STARTED.md)
and [server getting started](SERVER_GETTING_STARTED.md) for complete platform
setup. Application identifiers, pairings and the Android signing identity
are retained.

The Windows, Android, Linux CPU/CUDA and macOS asset names remain unchanged.
iOS remains source-build only; no device-signed IPA is provided.

### Validation

- Windows: rebuilt server/updater; all 11 native suites and 72 desktop UI
  scenarios passed. The complete ZIP passed the production updater's archive checks.
- Android: release APK version 0.3.2/build 18, 75 Flutter tests and 8 release
  unit tests passed. Its application ID and signing certificate match 0.3.1.
- Linux: all three distro clients, three CPU servers and Ubuntu CUDA server
  built and passed their CI tests, including virtual audio and archive checks.
  The existing Inworld model and license are preserved; NVIDIA hardware
  inference is not certified by a CPU-only runner.
- Apple: macOS arm64 server and universal client (including arm64) built on an
  Intel macOS runner; bundle version and architecture checks and macOS client
  code-signature verification passed. The iOS simulator build also passed.
  Apple packages are not notarized; real-device audio is not certified.
- Includes `AudioBridge-Documentation-v0.3.2.zip` with the complete updated
  guides. Use the [latest stable release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest)
  and its `SHA256SUMS.txt` for downloads.

See [validation history](REVIEW.md) for details and CI evidence.

## AudioBridge 0.3.1

Released December 4, 2026. See the [published release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.3.1)
and [installation guide](README.md). New receivers can follow the
[client getting-started guide](GETTING_STARTED.md) for platform-specific setup.
New senders can follow the [server getting-started guide](SERVER_GETTING_STARTED.md).

## New in 0.3.1

- **iOS Client:** full native iPhone/iPad Flutter client backed by CoreAudio RemoteIO playback and microphone capture, shared C++ DTLS/Opus/PCM engine (`common/client_*`), manual PC-by-IP discovery, and persistent pairing.
- **macOS Client:** full native macOS Flutter client (`AudioBridge Client.app`) wired directly to CoreAudio (`DefaultOutput` playback + `HALOutput` + `AudioConverterRef` microphone capture) with the same encrypted streaming, latency telemetry, and desktop controls experience.
- **macOS Server fixes:** fixed Apple Silicon Opus 1.5.2 NEON builds, CoreAudio callback declarations, and UDP stream port binding in `audiobridge-server`.
- **Standardized Client & Server naming:** standardized app titles, binaries, bundles, and release artifacts across all platforms (`AudioBridge Client` / `audiobridge-client`, `AudioBridge Server` / `audiobridge-server` / `audiobridge-server.exe`) while keeping bundle identifiers (`com.audiobridge.audiobridge`), pairings, and settings unchanged.
- **Shared client engine and lifecycle fixes:** Android, iOS and macOS share the native encrypted connection, sample-counted jitter buffer, PCM/Opus playback and mic encoder. Connection-event generations, JNI callback ownership, CoreAudio hardware-rate conversion and iOS interruption/route recovery were hardened during review.
- **Android build 17** upgrades build 16 using the existing signing identity.

### Upgrading from 0.3.0 or earlier

- **Windows:** upgrading from 0.3.0 or earlier requires a **one-time manual installation** because 0.3.1 renamed the executable and release archive (`audiobridge-server.exe`, `AudioBridge-Server-Windows-x64.zip`). Close AudioBridge, extract the full Windows ZIP over your existing folder to keep settings and pairings, **delete the obsolete `audiobridge.exe`**, launch `audiobridge-server.exe`, and update any desktop/taskbar shortcuts. Future updates from 0.3.1 onward will use in-app **App updates** as usual.
- **Android:** 0.3.0 installs can upgrade directly using **App updates** (this release also publishes a compatibility `AudioBridge-Android.apk` asset alongside `AudioBridge-Client-Android.apk`).
- **Linux server 0.3.0** portable CPU bundles already use `audiobridge-server` and can upgrade to 0.3.1 via **App updates**.

### Downloads and platform support

| Platform | Release asset / installation |
| --- | --- |
| Windows x64 server | `AudioBridge-Server-Windows-x64.zip` |
| Android client | `AudioBridge-Client-Android.apk` (identical compatibility copy: `AudioBridge-Android.apk`) |
| Linux x64 client / CPU server | `audiobridge-client-<distro>-x64.tar.gz` / `audiobridge-server-<distro>-x64.tar.gz`; `arch`, `debian-12`, `ubuntu-24.04` |
| Ubuntu 24.04 CUDA server | `audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz` (manual upgrade) |
| macOS Apple Silicon client | `AudioBridge-Client-macOS-arm64.zip` (extract the app) |
| macOS Apple Silicon server | `AudioBridge-Server-macOS-arm64.tar.gz` (extract and launch from Terminal) |
| iOS/iPadOS client | [Build and sign with Xcode](flutter_app/ios/README.md); no published IPA |

Verify the complete downloads using `SHA256SUMS.txt`. The macOS artifacts
are locally built, non-notarized Apple Silicon downloads. The macOS server
is not yet at Windows/Linux parity (fixed Opus capture, no shared DSP,
permission-aware remote settings or in-app updater). See the
[macOS server](mac/README.md) and [macOS client](flutter_app/macos/README.md) guides.

### Validation

The published release reports an independent review with no P0/P1/P2 findings,
passing Windows client/server tests, Android release compilation and unit tests,
Flutter tests, macOS server/client and iOS simulator builds, and all six Linux
CI jobs. The CUDA package was built and baseline-tested without a usable GPU.
These results are release evidence, not fresh physical-device certification.
Physical iPhone installation/audio, Bluetooth hardware, real Linux GPU
inference, macOS notarization and sustained LAN quality remain unverified.
See [validation history](REVIEW.md).

## AudioBridge 0.3.0

## New in 0.3.0

- **Linux streaming server:** native x64 builds for Ubuntu 24.04, Debian 12
  and Arch Linux, with the current desktop workspace, encrypted eight-device
  streaming, PCM/Opus, low-latency frame settings and per-device permissions.
- **Linux Flutter receiver:** receive PC audio and return microphone audio
  using the existing encrypted protocol, with native PulseAudio/PipeWire audio,
  desktop controls, direct-IP discovery and persistent pairing.
- **Linux call routing:** use AudioBridge's virtual microphone in calling apps,
  or select a physical microphone on the streaming PC. AudioBridge does not
  require a Windows driver on Linux.
- **Shared voice processing:** CPU cleanup models, voice gate, low cut, makeup
  gain, live timing and microphone-check recordings. An optional Ubuntu
  CUDA-runtime build and external AMD-compatible ONNX Runtime builds expose
  provider-specific acceleration when supported.
- The Windows and Android applications retain the existing 0.2.9 functionality.
  Android build 16 upgrades build 15 using the existing signing identity.

### Installation

Extract the complete archive for your distribution. Run
`bundle/audiobridge-server` for the streaming PC or
`bundle/audiobridge-client` for the receiver. Keep the bundled libraries and
models together. Follow the [Linux server guide](linux/README.md) and
[Linux client guide](flutter_app/linux/README.md) for runtime dependencies.
The standard Linux server bundles support verified in-app updates; GPU/custom
server bundles and the Linux receiver are updated manually.

### Validation limits

Ubuntu 24.04, Debian 12 and Arch were tested using Linux userspace toolchains,
synthetic audio, encrypted loopback transport and virtual displays. This is not
certification of physical Bluetooth devices, long-duration Wi-Fi performance
or real-GPU inference. The CUDA runtime was built and tested without an
available GPU. See [Linux parity review](linux/PARITY.md).

## AudioBridge 0.2.9

Open **Audio Processing → Model & rendering device** on Windows to select a cleanup model and see its recommended processor.

## New in 0.2.9

- **FastEnhancer-L OpenAL (Fine-tune)** is the highest-scoring option for speech in the moving-room benchmark. Choose the Ryzen 7 9800X3D CPU. A separate DirectML export supports GPU offload.
- **OpenAL Tiny (Refined)** gained 1.49 dB in speech SI-SDR on 16 held-out rolling-chair scenes over the 0.2.8 preview. Pauses averaged 14.60 dB quieter across 73 scenes with measurable mic noise. The preview scored 0.76 dB higher on a separate 18-clip call check and remains available. Select the integrated Radeon to keep the discrete GPU free, or choose the CPU.
- The rendering-device menu marks the recommended runner for each new model. Existing model and device selections carry over when updating. Android build 15 accompanies the Windows release.

## New in 0.2.8

- **OpenAL Tiny (Preview)** adds a 34,837-parameter model trained on moving room sounds, including recorded chair casters. This release uses the first-pass checkpoint. Choose the integrated Radeon to offload the CPU, the 9800X3D CPU to leave both GPUs free, or a discrete GPU for the lowest measured processing time.
- **Processor guidance** is shown in the model selector and comparison table. FastEnhancer-L v5 works well on the 9800X3D CPU or RX 6900 XT. GarbleRestoreNet v6 was fastest on the RX 6900 XT. The stock CPU models and Inworld's discrete-GPU mode remain available.
- **Admin phones can switch PC microphone passthrough** from PC settings. The phone shows the selected microphone and distinguishes active capture from a disconnected device. Windows remembers the selected microphone while passthrough is off.
- Android build 14 reports when phone capture is waiting for input and preserves mute during route changes. The Windows package includes Tiny in the executable so version 0.2.7 can install it using **App updates**.

## New in 0.2.7

- **FastEnhancer-L v5 (Fine-tune)** is trained for speech in noisy calls. It defaults to CPU and can also run on a selected DirectML GPU. Stock FastEnhancer-L remains available as a separate CPU option.
- **GarbleRestoreNet v6 (Distilled)** is trained with FastEnhancer-L v5 as its teacher. It adds 10 ms of model delay and runs on CPU or DirectML.
- The Windows interface shows the selected processor, its live utilization and the model delay. Android 0.2.7 (build 13) accompanies the Windows release.

## New in 0.2.6

- **Fix AirPods double-tap mute/unmute on Android 16+:** After a Bluetooth headset double-tap ends the self-managed Telecom call, Android 16+ needs extra time to finish SCO teardown before recycling the call. AudioBridge now waits 1800 ms on API 36+ for AirPods and guards recycled callbacks against stale connections so repeated mute and unmute gestures stay on HFP instead of falling back to dropped media keys.
- **Fix stale `MainActivity.onDestroy()` breaking in-app UI sync:** When Android recreates `MainActivity` (for example after an app update or task clear), the older activity's `onDestroy()` could execute after the new activity was already running and clear `MainActivity.methodChannel` (or tear down Bluetooth/Telecom audio state), leaving the Flutter UI out of sync with the actual mute state. Each activity now tracks its own channel and only clears shared state when it is still the active instance.
- Windows and Android both report version 0.2.6. Android build 12 upgrades build 11 without uninstalling or clearing app data. The Windows app has no other changes.

## New in 0.2.5

- **3-Section Accordion Desktop Workspace:** Reorganized the Windows UI into three collapsible studio sections (**01 Audio I/O**, **02 Audio Processing**, **03 Devices**) with live summary headers, segmented hardware LED meters, a bespoke dark-studio mic-check audio player, and clean compact (`640×600`) tabbed adaptation.
- **Four Native 48 kHz Noise-Removal Models (CPU & DirectML GPU):**
  - **DeepFilterNet3** (CPU · 0% GPU, `12.3 MB`, 32 ms delay) — balanced everyday denoiser.
  - **FastEnhancer-L** (CPU · 0% GPU, `4.4 MB`, 17 ms delay) — lowest-latency neural cleanup.
  - **DPDFNet8 HR** (CPU · 0% GPU, `14.2 MB`, 50 ms delay) — strongest CPU suppression (`-92 dB` floor), ideal while gaming.
  - **Inworld Realtime** (Discrete GPU · DirectML FP16, `129.4 MB`, 53 ms delay) — 58.2M-parameter Transformer+Mamba streaming voice isolator with zero-copy GPU state buffers.
- **Rendering Device Selector & Live GPU Overload Detection:** Pick **Auto** or a specific DirectML GPU (`< 4 GB` adapters flagged as `iGPU / slow`). CPU models lock cleanly to `CPU (0% GPU usage)`. If a selected GPU falls behind real time or fails to initialize, AudioBridge surfaces an inline alert and auto-opens **Model & rendering device** for immediate recovery.
- **Live `Mic → DSP` Input Latency Readout:** Reports live end-to-end microphone-to-post-processed latency (`Local mic` or `Phone mic` + model lookahead + DSP wall time) in the top telemetry strip and Audio Processing footer.
- **Zero-Drop Loopback & Render Stability:** Fixed WASAPI loopback early-event wake races on virtual buses (such as Voicemeeter Input) and increased the microphone render queue headroom (`100 ms` cap, `25 ms` prime/catchup target) to eliminate underruns and overflow drops under load.
- Windows and Android both report version 0.2.5. Android build 11 upgrades build 10 without uninstalling or clearing app data.

## New in 0.2.4

- **Fix silent playback after muting/unmuting with Bluetooth mic:** Android's
  `PlaybackActivityMonitor` muted AudioBridge's `USAGE_MEDIA` output stream
  whenever the self-managed Telecom call started or recycled during Bluetooth
  headset mic sessions (such as AirPods double-tap mute/unmute or toggling the
  Bluetooth mic off and back on). AudioBridge now switches Oboe playback to
  `USAGE_VOICE_COMMUNICATION` while Bluetooth SCO is active (and back to
  `USAGE_MEDIA` when stopped), with retry on route transitions and Bluetooth
  route preservation across headset double-tap call recycles.
- Windows and Android both report version 0.2.4. Android build 10 upgrades
  build 9 without uninstalling or clearing app data. The Windows app has no
  other changes.

## New in 0.2.3

- **Background microphone on Android 14+:** `AudioForegroundService` now declares
  and claims the `microphone` foreground service type so Android no longer
  silences the phone or Bluetooth microphone when you switch apps or lock the
  screen.
- **Reliable Bluetooth headset mic startup & recovery:** Android 12+ uses
  `setCommunicationDevice()` without tearing down an active route, waits for
  Bluetooth SCO to settle before starting Oboe capture, retries transient
  `ErrorDisconnected` route changes, and automatically reopens the recording
  stream if a Bluetooth route changes mid-session.
- **Double-tap headset mute/unmute across both modes:**
  - **Bluetooth mic mode:** registers a self-managed Android Telecom
    `ConnectionService` so double-tapping AirPods (HFP `AT+CHUP`) toggles soft
    mute while keeping the mic stream and Bluetooth route open.
  - **Phone mic mode:** double-tapping a Bluetooth headset (AVRCP next-track)
    toggles the same soft mute without leaving stereo A2DP audio.
  - Plays a short falling tone on mute and rising tone on unmute (audible even
    when the phone is on Vibrate/Silent), and preserves mute state when
    switching microphone sources.
- Windows and Android both report version 0.2.3. Android build 9 upgrades build 8
  without uninstalling or clearing app data.

## New in 0.2.2

- **Use a PC microphone** (Audio routing → Microphone → PC): pick a USB or
  headset microphone on the PC. AudioBridge applies Voice cleanup (noise removal,
  voice gate, low cut) and sends it to the same microphone destination the phone
  mic uses, such as CABLE Input. Phone mic audio is ignored while it is active.
- The PC microphone stays selected if it is unplugged. Phone microphone audio is
  used until it reconnects, and AudioBridge resumes it automatically. If Windows
  blocks it (microphone privacy or exclusive use), the reason is shown.
- AudioBridge outputs, the recording side of the selected virtual cable and
  Stereo Mix-style inputs are hidden to prevent feedback loops.
- **Level after cleanup** (0 to +12 dB) restores level lost to noise removal,
  with a peak limiter so boosted speech is not clipped.
- Capture from devices that do not run at 48 kHz now interpolates across packet
  boundaries.
- Windows and Android both report version 0.2.2. Android build 8 upgrades build 7
  without uninstalling or clearing app data. The phone app has no other changes.

## New in 0.2.1

- Android updates use PackageInstaller sessions and request installation without
  another prompt on supported, eligible self-updates. Android can still require
  source permission or its system confirmation; these checks are not bypassed.
- Durable installation status, authenticated session callbacks, explicit
  cancellation, and recovery after activity/process replacement.
- Verified cached downloads can be reused, and an update-complete notification
  can reopen AudioBridge when notifications are permitted.
- Windows and Android both report version 0.2.1. Android build 7 upgrades build 6
  without uninstalling or clearing app data.

## Highlights of the 0.2.0 overhaul (historical)

- Redesigned Windows routing, microphone cleanup and recording workflows, compact
  task tabs, clearer readiness/recovery states and persistent recording controls.
- Per-device **Read only / Admin** access. Only the desktop owner grants Admin;
  authorized phones can change PC audio settings and control PC media.
- Mobile accessibility improvements: labeled/toggled controls, keyboard recovery,
  reduced-motion support, large-text layouts and persistent local feedback.
- Safer asynchronous microphone ownership, timeout, reconnect, playback and
  shutdown handling, with explicit uncertainty instead of unconfirmed success.
- **App updates** on both platforms: verified downloads, retained settings and
  pairings, Windows restart/install and Android's normal system confirmation.

See the [upgrade guide](UPDATING.md) for current installation and compatibility
requirements. The 0.2.x archive and executable names are historical. The
0.3.1 Windows rename requires a manual upgrade. A calling-app microphone
still needs a virtual audio route. The Windows release leaves drivers and
system defaults unchanged.

## General validation limits

Automated coverage includes permissions, transport, audio processing, desktop
browser fixtures, Flutter accessibility/workflows and updater integrity, path
safety, rollback and data preservation. Fixture passes are not accessibility or
audio-quality certification. TalkBack/Switch Access and all OEM installer flows
remain outside the automated coverage.
