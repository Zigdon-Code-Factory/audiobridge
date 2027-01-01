# AudioBridge Server for macOS

AudioBridge Server 0.4.1 sends the Mac's default audio input to up to
eight clients over encrypted LAN sessions. Admin clients can also watch
windows and displays. For listening on a Mac, see the
[macOS client](../flutter_app/macos/README.md). The
[online server guide](https://github.com/Zigdon-Code-Factory/audiobridge/blob/master/SERVER_GETTING_STARTED.md#macos)
covers first-time setup.

## Install on Apple Silicon

The arm64 download targets macOS 12.0 or newer. Video requires macOS 12.3
or newer. The release has no Intel server archive. The executable is
unnotarized. Follow Apple's security prompts and keep system security enabled.

Download `AudioBridge-Server-macOS-arm64.tar.gz` and `SHA256SUMS.txt` from the
[0.4.1 release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1).
In Terminal, open the download directory and verify the archive.

```bash
shasum -a 256 AudioBridge-Server-macOS-arm64.tar.gz
```

Compare the complete hash with the matching filename in `SHA256SUMS.txt`.
If it matches, extract into a new folder you own. The archive contains the
executable, README and licenses at the top level.

```bash
mkdir -m 700 AudioBridge-Server
tar -xzf AudioBridge-Server-macOS-arm64.tar.gz -C AudioBridge-Server
cd AudioBridge-Server
```

## Audio routing and pairing

### Choose audio routes before launch

1. In **System Settings > Sound > Input**, choose what the client should
   hear. A built-in mic sends room sound. To share playback, install a
   virtual loopback device, route the desired app's output into it and
   select it as the Mac's default input. Use **Audio MIDI Setup** to
   inspect the device. Screen sharing leaves this audio route unchanged.
2. Choose the Mac's default **Output** for client microphone return. The
   server plays the first connected client's mono Opus mic audio there.
   For a call, use a separate virtual route from this output to the calling
   app's microphone input. Keep it separate from the loopback feeding the
   server to prevent feedback. Android, iOS and macOS clients can start
   sending microphone audio on connection. For listening only, leave
   microphone permission off on the client.
3. Run `./audiobridge-server` from the extracted directory as your regular
   user. Grant **Microphone** and **Local Network** access when prompted.
   The server opens the system defaults at launch. Restart it after changing
   devices or permissions.

The server converts input to 48 kHz stereo and sends low-delay Opus at
128 kbps in 10 ms frames. Use **Jitter buffer** on the Mac to adjust the
playback target from 0 to 50 ms. Start at 10 ms and raise it for choppy audio.
This version has no PCM or frame duration selector, remote audio settings
editing, ONNX voice cleanup or built-in virtual microphone.

### Pair and manage clients

Allow inbound UDP **4011** for discovery and **4012** for the encrypted
session on your trusted LAN. [Scan from the client](../GETTING_STARTED.md#connect-for-the-first-time),
select the Mac and approve only if all six digits match. Check the client's
mic indicator after connecting or reconnecting. Each client has
independent playback timing. When the first client disconnects, the
longest-connected remaining client takes over microphone return.

New clients start as **Read only** and can listen and use their own mic.
Under **Devices & Access**, grant **Admin** only to trusted clients.
Admins can watch shared video and control playback in a running Spotify
or Music app. The server checks Spotify first. Allow **Automation** access
for the player if macOS asks.

## Video sharing and remote input

- **Video sharing** starts on. Up to two Admin clients can
  [watch a window or display](../GETTING_STARTED.md#watch-a-window-or-display)
  over the existing session. Switching it off stops video, blocks source
  listing and disables remote input while audio continues. The server saves
  this setting across restarts.
- **Screen Recording** permission is required for capture. In **Privacy &
  Security**, look for **Screen Recording** or **Screen & System Audio
  Recording**. Grant access to the app macOS identifies, which may be
  Terminal, and relaunch if prompted. Restore minimized windows to list them.
  ScreenCaptureKit supplies video and VideoToolbox encodes H.264 with
  hardware acceleration when available or a software encoder.
- **Accessibility** permission allows the server to raise and position
  windows for **Keep in view**. Mouse input also requires this permission.
  **Allow remote control** under **Devices & Access** starts off. Enabling
  it lets every Admin viewer move, click and scroll with the Mac's pointer
  inside the watched window or display. Check this switch before turning
  video sharing back on. The server remembers both settings separately.
- The macOS server has no virtual Xbox controller support. Connecting a
  gamepad displays a notice on the client. Mouse and touchpad control
  remain available.

## Troubleshooting

- **Mac missing from the scan.** Check both UDP ports, Local Network
  permission, VPN routes and guest Wi-Fi isolation. On iOS, macOS or Linux,
  enter the Mac's [LAN IPv4 address](../GETTING_STARTED.md#find-the-server-ip-address)
  in the client. Direct discovery still needs UDP 4011.
- **Disconnected.** Check Terminal for `[NET]` messages. `CTRL_DISCONNECT`
  means the client ended the session. A five-second timeout means packets
  stopped arriving. For timeouts or `dropped after 5 DTLS send errors`, check
  client sleep, connectivity and the firewall.
- **Cannot reconnect.** Check `[DTLS]` handshake messages and **Devices &
  Access**. A revoked pairing or one unused for over 30 days requires a new
  code comparison. See [client troubleshooting](../GETTING_STARTED.md#troubleshooting).
- **No audio.** Check the input level in Sound settings while the source is
  playing. The server needs a working input to start. If only mic return
  fails, check the first client's mic permission and the Mac's default
  output, then restart the server.

## Update manually

Quit the server, back up `approved_peers.txt` and `audiobridge_settings.ini`,
and extract the verified new archive into the server folder. Keep both files
beside `audiobridge-server`. The peers file contains private credentials.
Exclude it from shared builds and troubleshooting reports. macOS has no
in-app updater. See [update and recovery guidance](../UPDATING.md).

## Build from source

Use a recent Xcode or Command Line Tools with the macOS 14 SDK or newer,
Git, CMake 3.20+ and internet access. From the repository root, build for
the host architecture.

```bash
cmake -S mac -B mac/build -DCMAKE_BUILD_TYPE=Release
cmake --build mac/build --parallel
./mac/build/audiobridge-server
```

CMake fetches Opus 1.5.2, mbedTLS 3.6.2 and webview 0.12.0. The
[build definition](CMakeLists.txt) links Apple's audio, video and desktop
frameworks and weak-links ScreenCaptureKit. To run the video protocol,
input protocol and VideoToolbox encoder tests on the build host, use a
separate native build directory.

```bash
cmake -S mac -B mac/build-tests -DCMAKE_BUILD_TYPE=Release -DAUDIOBRIDGE_BUILD_TESTS=ON
cmake --build mac/build-tests --parallel 3 \
  --target video_protocol_test input_protocol_test h264_encoder_test
ctest --test-dir mac/build-tests --output-on-failure
```

The [Apple workflow](../.github/workflows/apple-release.yml) cross-builds the
arm64 server on an Intel runner and runs these three tests natively on
Intel. Physical Apple Silicon audio, screen capture and remote input still
need device testing. See the [release validation record](../REVIEW.md)
and [protocol](../SPEC.md).
