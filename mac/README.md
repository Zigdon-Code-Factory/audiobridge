# AudioBridge Server for macOS

This is the native C++ **sender/server**, not the
[Flutter macOS client](../flutter_app/macos/README.md). AudioBridge 0.3.3
includes an Apple Silicon build and fixes the Opus NEON build, CoreAudio
callbacks, capture remainder handling, sample-format conversion and stream
port binding.

For a prebuilt archive installation, audio-device setup and first pairing,
use the [macOS server getting-started guide](../SERVER_GETTING_STARTED.md#macos).

## Install and run

Download `AudioBridge-Server-macOS-arm64.tar.gz` from the
[latest release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest).
Verify the archive against `SHA256SUMS.txt`, extract it to a user-writable
folder, and run `audiobridge-server` from Terminal in the extracted folder.
The current download is not notarized. Follow Apple's normal security prompts;
do not disable system security globally. No root access is required.

## Build from source

Install Xcode or its command-line tools, Git and CMake 3.20+ (for example,
`brew install cmake`). From the repository root:

```bash
cmake -S mac -B mac/build -DCMAKE_BUILD_TYPE=Release
cmake --build mac/build --parallel
./mac/build/audiobridge-server
```

CMake fetches Opus 1.5.2, mbedTLS 3.6.2 and webview 0.12.0; it links the
CoreAudio, AudioToolbox and CoreFoundation frameworks. The published 0.3.2
server is cross-built on hosted macOS for Apple Silicon (arm64); Intel Mac
server builds and physical Apple Silicon audio have not been release-validated.

## Audio routing and pairing

- The server captures the macOS **default input** via AUHAL, converting its
  hardware sample rate/channel format to 48 kHz stereo and accumulating 480
  frames (10 ms) for low-delay Opus encoding. To capture system playback,
  configure a suitable virtual loopback input in macOS Audio MIDI Setup and
  route the desired audio to it before launching the server. This is not the
  Windows WASAPI system-loopback or Linux playback-monitor implementation.
- Allow microphone/input access when macOS requests it. For microphone return,
  the server decodes the first receiver's mono Opus stream and renders it into
  the default output device. A separate virtual audio route is needed to expose
  that audio as a calling-app microphone. Avoid sending it back into capture.
- Allow discovery and stream traffic on the trusted LAN (UDP 4011 and 4012).
  Compare the six-digit code in the server and client before approving. The
  shared encrypted session engine supports up to eight independent receivers.
- Keep `approved_peers.txt` beside the executable when replacing the program.
  It contains private pairing credentials; do not distribute it with builds.

## Current limitations

The macOS server is not at Windows/Linux feature parity. It currently sends
10 ms Opus rather than offering selectable PCM/frame sizes. The jitter control
in the current macOS GUI does not send updated client settings. It does not
publish the permission-aware remote desktop settings, so current clients keep
PC editing and media control disabled even though the server can report media
metadata. It also lacks the shared ONNX cleanup, native virtual microphone and
in-app updater. Update manually by replacing the executable while retaining
the approved-peer file.

See [the protocol](../SPEC.md) and [release validation](../REVIEW.md). The
macOS build passing does not establish real-device audio, virtual-cable,
Bluetooth, sustained LAN performance or microphone routing quality.
