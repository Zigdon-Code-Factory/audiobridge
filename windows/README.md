# AudioBridge Server for Windows

The Windows x64 server captures system audio via WASAPI loopback or a
recording device, sends encrypted PCM/Opus to up to eight independent clients
(Android, iOS, macOS or Linux), and routes an eligible client's microphone
back to Windows. It includes voice cleanup, local PC microphone passthrough,
window and display sharing, and optional mouse and controller input.

For a first-time installation, pairing, streaming and calling-app setup, use
the [Windows server getting-started guide](../SERVER_GETTING_STARTED.md#windows).

## Install and launch

Download `AudioBridge-Server-Windows-x64.zip` from the
[latest release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest)
(currently 0.4.1). Verify its SHA-256 against `SHA256SUMS.txt`, extract the
whole ZIP to a user-writable folder and run `audiobridge-server.exe`.
Use Windows 10/11 x64 with Microsoft Edge WebView2 Runtime. Keep the updater,
runtime DLLs, `voice-models/` and licenses beside the server. The ZIP omits
the experimental drivers, microphone service and ViGEmBus.

Windows 0.3.0 or earlier needs a one-time manual upgrade because of the
executable and archive rename. Back up `audiobridge_settings.txt` and
`approved_peers.txt`, close the old app and extract the complete ZIP into the
same directory. Launch the new executable, update shortcuts, and remove the
obsolete `audiobridge.exe` after confirming the upgrade. Normal 0.3.1+ upgrades
use **App updates**. See [UPDATING.md](../UPDATING.md).

## Use the server

1. Open **Audio I/O**. Set **Capture** to **System audio** or **Recording
   device** and choose the source under **Send PC audio**. In **Stream tuning**,
   choose raw PCM (default) or low-delay Opus and a packet duration of 2.5
   (default), 5, 10 or 20 ms. Increase **Playback buffer** if audio breaks up.
   The default is 10 ms. The desktop slider covers 0–100 ms and the protocol
   supports up to 150 ms.
2. For listening only, leave client microphone permission off. Android, iOS
   and macOS can start capture on connection. The default Windows playback
   device can play the returned mic into the same audio you're streaming.
   For calls with VB-CABLE, set **Microphone destination** to **CABLE Input**
   and choose **CABLE Output** in the calling app before pairing.
3. Find the server on the client. On iOS, add the PC's local IPv4 address.
   Compare all six pairing digits before approving. Check the first connected
   client's mic status, or use **Use a PC microphone** to replace it locally.
4. In **Audio Processing**, choose a cleanup model and CPU or supported
   DirectML device. Adjust strength, gate, low cut and gain, then compare
   **Original** and **Processed** mic-check recordings. See
   [Voice effects and headset routing](VOICE_EFFECTS.md).
5. Open **Devices & access** to manage paired clients in **Devices**. New
   pairings start **Read only**. **Admin** allows changes to shared audio
   settings, microphone routing and media playback, and permits viewing when
   video sharing is on. Review [device permissions](DEVICE_PERMISSIONS.md)
   before granting access.

Close the window to stop streaming. Settings and approved peers live beside
the executable. Keep pairing credentials private. The app leaves Windows
default sound devices unchanged.

## Video sharing and remote input

**Video sharing** at the top of the server window defaults to **on** when
Windows Graphics Capture is supported. Up to two Admin clients can select
**Watch a PC window** and choose a listed window or display. They can see
window titles and restore or raise windows. The PC audio source stays the
same when the video source changes. Windows uses D3D11 and Media Foundation
H.264 encoding. Check **Connection diagnostics** for the selected encoder
and **Video options** on the client to lower quality or frame rate if needed.

**Devices → Allow remote control** defaults to **off**. Enabling it lets
every Admin viewer control the real PC pointer with **Use as touchpad**.
A viewer can operate the server's own permission controls when visible.
A gamepad connected to the client can also send input while the viewer is
active, even with touchpad mode off. Virtual Xbox 360 controllers require
ViGEmBus on the PC. Mouse control and viewing work without that driver.
Turn off **Video sharing** to stop viewing and input together. Both switches
are saved separately, so check **Allow remote control** before sharing again.

## Build from source

For the build below, use CMake 3.24 or newer, Visual Studio 2022 or Build
Tools with C++17, and Windows SDK 10.0.26100.0 or newer with C++/WinRT for
the capture APIs. Install Git and Python 3 for dependency and model setup.
The first build needs network access.

```powershell
# From the repository root
cmake -S windows -B windows/build -G "Visual Studio 17 2022" -A x64
cmake --build windows/build --config Release
.\windows\build\Release\audiobridge-server.exe
```

For Ninja, use the x64 Native Tools command prompt with Ninja installed.

```powershell
cmake -S windows -B windows/build-ninja -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build windows/build-ninja
.\windows\build-ninja\audiobridge-server.exe
```

The `audiobridge` target produces `audiobridge-server.exe` and depends on
`audiobridge_updater`, which produces `audiobridge-updater.exe`. CMake fetches
Opus 1.5.2, mbedTLS 3.6.2, webview 0.12.0, ViGEmClient 1.21.222.0,
ONNX Runtime DirectML 1.24.4 and DirectML 1.15.4. For optional driver
builds see the [microphone driver](driver/MICROPHONE.md) and independent
[virtual speaker driver](driver/README.md). The standard app uses WASAPI
without requiring either driver.

## Firewall and troubleshooting

The server listens on UDP **4011** (discovery) and **4012** (stream). Use a
trusted private network and keep both ports off the public internet. If discovery
fails, check for guest Wi-Fi isolation or a VPN blocking local traffic and
confirm that Windows Firewall permits the server on the Private profile.
Scope inbound rules to the local subnet.

Open **Connection diagnostics** for recent activity and transport statistics.
For silent playback, check the capture route and client/system volume. For
microphone return, check ownership, microphone permissions, the destination
and the calling application's recording input.

For unexpected disconnects, check `audiobridge.log` beside the executable.
Look after the latest startup marker for `[NET] Peer` lines. A client that
sent `CTRL_DISCONNECT` requested a clean disconnect. A timeout means five
seconds passed without a packet. Other messages identify revocation or five
DTLS send errors. Check `[DTLS]` entries for handshake errors. On Android
0.4.1, Back backgrounds the client. Use **Disconnect** or the notification's
**Stop** action to end the session.

After a crash, check for `audiobridge_crash.log` in the same folder. Redact
device names, IDs and network addresses before sharing excerpts. Never
share `approved_peers.txt`. See [SPEC.md](../SPEC.md) for protocol details and
[regression tests](../tests/README.md) for verification.
