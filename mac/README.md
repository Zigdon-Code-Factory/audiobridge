# AudioBridge Server for macOS

This is the native C++ **sender/server**, not the
[Flutter macOS client](../flutter_app/macos/README.md). AudioBridge 0.4.1
includes an Apple Silicon build, low-delay Opus audio streaming, hardware
H.264 window/display streaming via ScreenCaptureKit and VideoToolbox, per-device
Admin/Read-only permissions, and optional remote mouse control.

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

To also build and run the unit tests (including the VideoToolbox H.264 encoder
test):

```bash
cmake -S mac -B mac/build -DCMAKE_BUILD_TYPE=Release -DAUDIOBRIDGE_BUILD_TESTS=ON
cmake --build mac/build --parallel
ctest --test-dir mac/build --output-on-failure
```

CMake fetches Opus 1.5.2, mbedTLS 3.6.2 and webview 0.12.0; it links CoreAudio,
AudioToolbox, CoreFoundation, ScreenCaptureKit (weak-linked for macOS 12.3+),
VideoToolbox, CoreMedia, CoreVideo, CoreGraphics, ApplicationServices, AppKit,
and Foundation.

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
- Keep `approved_peers.txt` and `audiobridge_settings.ini` beside the
  executable when replacing the program. `approved_peers.txt` contains private
  pairing credentials; do not distribute it with builds.

## Window Streaming & Remote Control

- **Admin role required**: Newly paired devices start as **Read only**. To
  allow a phone to watch Mac windows/displays or trigger Mac media playback
  (Spotify / Music), change that device's role to **Admin** in the **Devices &
  Access** card of AudioBridge Server.
- **Screen Recording permission (required for Window/Display Streaming)**:
  Requires macOS 12.3 or newer (ScreenCaptureKit + VideoToolbox hardware
  H.264). Grant Screen Recording permission to AudioBridge (or the Terminal app
  launching `audiobridge-server`) in **System Settings > Privacy & Security >
  Screen Recording**, then restart the server if macOS prompts you.
- **Accessibility permission (required for Remote Control & Keep-in-view)**:
  Turn on **Allow remote control** in **Devices & Access** (off by default) to
  let Admin devices move, click, and scroll the mouse inside the watched window
  or display. Grant Accessibility permission in **System Settings > Privacy &
  Security > Accessibility** so macOS allows `CGEvent` mouse injection and
  Accessibility window raising / Keep-in-view positioning.
- **Minimized windows** are not listed. Open them on the Mac to watch them.
- **Game controllers**: macOS does not include a built-in virtual Xbox
  controller driver (creating one requires a signed DriverKit extension). If a
  client connects a game controller while watching a Mac, AudioBridge notifies
  the client while mouse and touchpad input continue to work normally.

## Current limitations

The macOS server is not yet at full Windows/Linux audio feature parity. It
currently sends 10 ms Opus rather than offering selectable Raw PCM / frame
sizes, and remote audio settings editing from a phone returns a clean
unsupported response (while Admin media playback control and window/display
streaming are supported). It also lacks the shared ONNX voice cleanup, native
virtual microphone, and in-app updater. Update manually by replacing the
executable while retaining `approved_peers.txt` and `audiobridge_settings.ini`.

See [the protocol](../SPEC.md) and [release validation](../REVIEW.md).
