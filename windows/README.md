# AudioBridge Server for Windows

The Windows x64 server captures system audio via WASAPI loopback or a
recording device, sends encrypted PCM/Opus to up to eight independent clients
(Android, iOS, macOS or Linux), and routes an eligible client's microphone
back to Windows. It includes native voice cleanup and local PC microphone
passthrough.

For a first-time installation, pairing, streaming and calling-app setup, use
the [Windows server getting-started guide](../SERVER_GETTING_STARTED.md#windows).

## Install and launch

Download `AudioBridge-Server-Windows-x64.zip` from the
[latest release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest)
(currently 0.3.2). Verify its SHA-256 against `SHA256SUMS.txt`, extract the
whole ZIP to a user-writable folder and run `audiobridge-server.exe`.
Microsoft Edge WebView2 Runtime is required. Keep the updater, runtime DLLs,
`voice-models/` and licenses together. Windows 10/11 x64 is the supported
build target; the archive does not install a microphone/kernel driver.

Windows 0.3.0 or earlier needs a one-time manual upgrade because of the
executable and archive rename. Back up `audiobridge_settings.txt` and
`approved_peers.txt`, close the old app and extract the complete ZIP into the
same directory. Launch the new executable, update shortcuts, and remove the
obsolete `audiobridge.exe` after confirming the upgrade. Normal 0.3.1+ upgrades
use **App updates**. See [UPDATING.md](../UPDATING.md).

## Use the server

1. **Audio I/O:** pick system loopback or a recording source and select the
   desired device. Choose raw PCM (default) or low-delay Opus, a frame size
   of 2.5/5/10/20 ms (default 2.5 ms) and receiver playback buffer (0–100 ms
   on the server slider; protocol range 0–150 ms; default 10 ms). Increase
   jitter buffering if playback is unstable.
2. On the client, scan for the server and compare all six pairing digits
   before approving. Pairings persist on disk. Streaming/controls are always
   encrypted after pairing, not plaintext UDP audio.
3. For calls, choose the microphone destination and enable the eligible
   client's microphone, or select the server's own microphone passthrough.
   Use a working virtual microphone/cable as the input in calling apps.
4. **Audio Processing:** choose a cleanup model and CPU or supported
   DirectML device, configure strength, gate, low cut and makeup gain, and
   compare Original/Processed mic-check recordings. See
   [Voice effects and headset routing](VOICE_EFFECTS.md).
5. **Devices:** manage paired clients. New pairings are Read only; grant
   Admin individually to allow PC settings and media controls. See
   [device permissions](DEVICE_PERMISSIONS.md).

Close the window to stop streaming. Settings and approved peers live beside
the executable. Treat pairing credentials as private; do not include them in
release packages. The app does not change Windows default sound devices.

## Build from source

Requirements: CMake 3.20+, MSVC with C++17 (Visual Studio 2022/Build Tools
recommended), Windows SDK, Git, Python 3 (build-time model preparation only),
and network access to fetch pinned dependencies.

```powershell
# From the repository root
cmake -S windows -B windows/build -G "Visual Studio 17 2022" -A x64
cmake --build windows/build --config Release
.\windows\build\Release\audiobridge-server.exe
```

Or from the x64 Native Tools command prompt with Ninja installed:

```powershell
cmake -S windows -B windows/build-ninja -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build windows/build-ninja
.\windows\build-ninja\audiobridge-server.exe
```

The CMake target is still `audiobridge`, with output name
`audiobridge-server.exe`; `audiobridge_updater` builds the companion
`audiobridge-updater.exe`. CMake downloads Opus 1.5.2, mbedTLS 3.6.2, webview
0.12.0, ONNX Runtime DirectML 1.24.4 and DirectML 1.15.4. For optional driver
builds see the [microphone driver](driver/MICROPHONE.md) and independent
[virtual speaker driver](driver/README.md). The standard app uses WASAPI
without requiring either driver.

## Firewall and troubleshooting

The server listens on UDP **4011** (discovery) and **4012** (stream). Use a
trusted private network; do not expose these ports publicly. If discovery
fails, check that the two devices are on the same reachable network (not an
isolated guest Wi-Fi) and that Windows Firewall permits the server on the
Private profile. Scope inbound rules to the local subnet.

For silent playback check the selected capture route and client/system volume.
For microphone return check ownership, microphone permissions, destination
and the calling application's recording input; noise cleanup is not echo
cancellation. See [SPEC.md](../SPEC.md) for protocol details and
[regression tests](../tests/README.md) for verification.
