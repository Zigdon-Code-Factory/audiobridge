# AudioBridge Linux client

AudioBridge Client 0.4.1 for Linux plays PC audio, returns microphone audio
and displays shared windows and screens. To stream from a Linux PC, see
the [Linux server guide](../../linux/README.md).

## Install a release bundle

Download the x64 archive for your distribution from the
[0.4.1 release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1).
Confirm its SHA-256 using `SHA256SUMS.txt`, extract the entire bundle and
run `bundle/audiobridge-client`.
ARM64 requires a source build and has no release validation.

See the [Linux client getting-started guide](../../GETTING_STARTED.md#linux)
for installation, first pairing and sound setup.

You need GTK 3 and a running PulseAudio server or PipeWire with
`pipewire-pulse`. Check the audio service with `pactl info` (provided by
`pulseaudio-utils` on Debian and Ubuntu). Keep your existing audio service
if it works. Install missing runtime libraries for your distribution.

| Distribution | Archive | Runtime libraries |
| --- | --- | --- |
| Ubuntu 24.04 | `audiobridge-client-ubuntu-24.04-x64.tar.gz` | `libgtk-3-0t64 libpulse0` |
| Debian 12 | `audiobridge-client-debian-12-x64.tar.gz` | `libgtk-3-0 libpulse0` |
| Arch | `audiobridge-client-arch-x64.tar.gz` | `gtk3 libpulse` |

## Build requirements

- Linux x86-64 or ARM64 desktop and a Flutter SDK with Linux desktop
  support. [Linux CI](../../.github/workflows/flutter-linux-client.yml)
  uses Flutter **3.41.4**.
- CMake 3.20+, Clang, Ninja, C/C++ build tools, Git, Python 3, GTK 3 and
  PulseAudio development headers. The build downloads Opus 1.5.2, mbedTLS
  3.6.2 and OpenH264 2.7.0. NASM enables optimized x86-64 video decoding.

### Debian and Ubuntu

```bash
sudo apt update
sudo apt install clang cmake nasm ninja-build pkg-config build-essential \
  libgtk-3-dev libpulse-dev liblzma-dev libglu1-mesa \
  git curl unzip zip xz-utils python3
```

### Arch Linux

```bash
sudo pacman -Syu --needed base-devel clang cmake nasm ninja pkgconf gtk3 libpulse \
  glu git curl unzip zip xz python
```

## Build and run

Install the [Flutter SDK for Linux](https://docs.flutter.dev/install/manual)
and add its `bin` directory to PATH. Run these commands from the repository root.

```bash
cd flutter_app
flutter config --enable-linux-desktop
flutter doctor -v
flutter pub get
flutter run -d linux

# Optimized standalone release bundle
flutter build linux --release
./build/linux/x64/release/bundle/audiobridge-client
```

On ARM64 use `build/linux/arm64/release/bundle/`. Keep the executable,
`lib/`, `data/` and `licenses/` directories together. You can relocate the
entire bundle or archive it for another computer with a compatible distro.

```bash
tar -C build/linux/x64/release -czf audiobridge-client-linux-x64.tar.gz bundle
```

Build on each target distribution or on the oldest one you support. Newer
build hosts may link against a version of glibc or GTK missing on older systems.

## Using the receiver

1. Start the server on your LAN. Allow UDP 4011 for discovery and UDP 4012
   for streaming. Choose **Scan for Servers**. If broadcasts are blocked,
   use **Find server by IP address** to probe one PC directly.
2. Select your PC. Compare the six-digit pairing code on both devices before
   approving on the PC. AudioBridge requires authenticated DTLS.
3. The receiver plays PCM or Opus stereo audio through the system default
   output. Use the app's independent volume and mute controls.
4. Microphone return is **off on Linux until you explicitly enable it** on each
   connection. Choose the system default microphone, a local non-Bluetooth
   microphone, or an available Bluetooth microphone. AudioBridge excludes
   monitor sources (system-audio loopback) as capture devices. Stop and
   restart capture after changing the default input in system settings.
   A Bluetooth headset needs a microphone-capable profile enabled in system
   sound settings. Soft mute keeps the capture stream open and sends silence.
   Clicking the main microphone button stops capture completely.
5. With **Admin** and server **Video sharing** enabled, choose **Watch a PC
   window**. For mouse control, enable **Allow remote control** on the server
   and select **Use as touchpad** in the viewer. Linux reads gamepads through
   evdev and needs read access to the controller's `/dev/input/event*` device.
   Input forwarding pauses when the viewer loses focus. See
   [permissions, video and remote control](../README.md#permissions-video-and-remote-control)
   for PC media, settings and controller support by server.
6. Disconnect or close the app window to stop playback, capture and the
   network session.

Pairings, device ID and history are stored in
`${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-client` with a private
directory and private newly created files. Update by replacing the client
bundle with a newer compatible build. Use your desktop's sound settings
for hardware routing and Bluetooth profiles. If the
audio device or service is lost, the client shuts down the connection and can
be reconnected after the device/service is restored.

## Architecture

```text
Dart (shared UI, UDP discovery, history)
   | com.audiobridge/audio (Flutter method channel)
GTK runner / native worker
   |                |
PulseAudio API      DTLS + X25519 pairing (common/)
(PipeWire works)    encrypted audio, mic, video and input
   |
Opus/PCM jitter queue and playback
Mono Opus microphone return
```

The engine uses bounded, sample-counted reorder buffers, decodes Opus in
playback order, and handles PulseAudio requests without blocking GTK. Network
handshakes, device opens, and shutdown are performed on background workers.
OpenH264 decodes the video stream for the GTK runner's Flutter texture.

## Verification

```bash
cd flutter_app
flutter test

# Native transport and video/input tests (no Flutter, display or sound daemon needed)
cmake -S linux/native -B build/linux-native -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DAB_LINUX_TESTS=ON
cmake --build build/linux-native
ctest --test-dir build/linux-native --output-on-failure

# Optional real PulseAudio playback/microphone test using an isolated virtual
# sink and synthetic microphone. Requires pulseaudio and pactl on PATH.
bash linux/native/tests/run_virtual_audio_test.sh \
  build/linux-native/linux_client_test

# PipeWire compatibility test, container-only (no /dev/snd).
# Requires pipewire, pipewire-pulse, wireplumber, dbus-run-session and pactl.
bash linux/native/tests/run_pipewire_audio_test.sh \
  build/linux-native/linux_client_test

# Real Flutter GTK discovery/method-channel/storage smoke test, requires a
# display and loopback UDP 4011 free for the test discovery fixture.
# xvfb-run may be used on a headless test host.
bash linux/native/tests/run_virtual_audio_test.sh -- \
  flutter test integration_test/linux_smoke_test.dart -d linux
```

The native tests use loopback servers. `linux_client_transport` checks pairing,
reconnect, controls, metadata, settings, RTT, queue bounds and cancellation.
`linux_client_video_input` checks H.264 decoding, resolution changes, keyframe
requests, remote input and gamepad mapping. The optional audio test uses a
private PulseAudio instance with synthetic sources.

The [0.4.1 release checks](../../REVIEW.md) passed on Ubuntu 24.04, Debian 12
and Arch x64, including Flutter tests, both native suites and virtual audio.
Debian also passed the PipeWire fixture. Physical Bluetooth, controllers,
latency and long LAN sessions still need target-device checks.

### Initial port validation (2026-12-01, x86-64)

These results cover the original 0.3.0 port.

| Environment | Release build | Flutter tests | Native DTLS + virtual audio |
| --- | --- | --- | --- |
| Ubuntu 24.04 (WSL) | Pass | 75/75 | Pass (PulseAudio) |
| Debian 12 (clean isolated rootfs) | Pass | 75/75 | Pass (PulseAudio and PipeWire) |
| Arch rolling (clean isolated rootfs) | Pass | 75/75 | Pass (PulseAudio) |

The GTK discovery, storage and native method-channel smoke test passed on
Ubuntu/WSLg. The release bundles were checked for missing dynamic libraries.
The [0.3.2 client CI](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47854322087)
again passed all three Linux client jobs, including Debian PipeWire checks.
