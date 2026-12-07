# AudioBridge Linux client

AudioBridge 0.3.2 includes the native Linux receiver introduced in 0.3.0. **This is the
client/receiver**, not the separate PC streaming server in the repository's
top-level `linux/` directory. You can run the receiver on a Linux laptop or
desktop and receive audio from an AudioBridge PC without an Android device.

For the current x64 release, download the matching archive from the
[latest release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest):
`audiobridge-client-arch-x64.tar.gz`, `audiobridge-client-debian-12-x64.tar.gz`
or `audiobridge-client-ubuntu-24.04-x64.tar.gz`. Confirm its SHA-256 using
`SHA256SUMS.txt`, extract the entire bundle and run `bundle/audiobridge-client`.
See the runtime requirements below. ARM64 is a source-build target, not a
release-validated architecture.

For release bundle installation without a development toolchain, first
pairing and sound setup, see the [Linux client getting-started guide](../../GETTING_STARTED.md#linux).

## Requirements

- Native Linux x86-64 or ARM64 desktop, GTK 3, and a running PulseAudio server
  or PipeWire with its PulseAudio compatibility service (`pipewire-pulse`).
- Flutter SDK with Linux desktop support. Flutter **3.41.4** is the version
  used for the initial Linux build and tests.
- CMake 3.20+, Clang, Ninja, C/C++ build tools, Git, Python 3, GTK 3 and
  PulseAudio development headers. The build downloads the same pinned
  Opus 1.5.2 and mbedTLS 3.6.2 versions as the Android app.
- An AudioBridge server on your network using the v2 encrypted pairing
  protocol (UDP 4011 for discovery, UDP 4012 for the normal stream).

### Debian and Ubuntu

```bash
sudo apt update
sudo apt install clang cmake ninja-build pkg-config build-essential \
  libgtk-3-dev libpulse-dev liblzma-dev libglu1-mesa \
  git curl unzip zip xz-utils python3
```

On a desktop with no PulseAudio-compatible service, install/configure
`pipewire-pulse` **or** PulseAudio using your distro's audio setup instructions.
Do not install competing sound servers just for AudioBridge. Run `pactl info`
to verify that the existing service is accessible (install `pulseaudio-utils`
for `pactl` if needed). The GCC development packages installed by `build-essential` supply libstdc++;
CMake 3.20 or newer is required.

### Arch Linux

```bash
sudo pacman -Syu --needed base-devel clang cmake ninja pkgconf gtk3 libpulse \
  glu git curl unzip zip xz python
```

Use either the existing PipeWire setup (`pipewire-pulse` and a session
manager such as WirePlumber) or PulseAudio. Confirm `pactl info` works.

## Build and run

Install the [Flutter SDK for Linux](https://docs.flutter.dev/get-started/install/linux/desktop)
and add its `bin` directory to PATH. From the repository root:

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

On ARM64 the bundle path uses `arm64` instead of `x64`. Keep the executable,
`lib/`, `data/` and `licenses/` directories together. You can relocate the
entire bundle, or archive it for another computer with a compatible distro:

```bash
tar -C build/linux/x64/release -czf audiobridge-client-linux-x64.tar.gz bundle
```

Build on the oldest target distro you intend to support or build on each
target distro; a binary produced on a newer distro may require a newer
glibc/GTK than an older distro provides. A single Ubuntu-built binary is not
guaranteed to run on all Debian/Arch installations. For prebuilt bundles,
install the runtime libraries if they are missing: `libgtk-3-0` (Debian
12; `libgtk-3-0t64` on Ubuntu 24.04) and `libpulse0` on Debian/Ubuntu,
or `gtk3 libpulse` on Arch.

## Using the receiver

1. Open the client and choose **Scan for Servers**. Choose **Find server by IP
   address** if broadcast discovery is blocked by your network/VPN. This sends
   a unicast discovery request to the specified PC, not a network-wide scan.
2. Select your PC. Compare the six-digit pairing code on both devices before
   approving on the PC. AudioBridge requires authenticated DTLS; it does not
   fall back to plaintext audio.
3. The receiver plays PCM or Opus stereo audio through the system default
   output. Use the app's independent volume and mute controls.
4. Microphone return is **off on Linux until you explicitly enable it** on each
   connection. Choose the system default microphone, a local non-Bluetooth
   microphone, or an available Bluetooth microphone. AudioBridge excludes
   monitor sources (system-audio loopback) as capture devices. The selected
   microphone is opened explicitly; stop and restart capture after changing
   the default input in system settings. A Bluetooth
   headset must already have a microphone-capable profile enabled in system
   sound settings. Soft mute keeps the capture stream open but sends silence;
   clicking the main microphone button stops capture completely.
5. PC media and settings controls use the same permission-aware protocol as
   Android and Apple clients. The PC server must advertise these controls and grant the client
   the appropriate permission. Disconnecting or closing the window stops
   playback, capture, and the network session.

Pairings, device ID and history are stored in
`${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-client` with a private
directory and private newly created files. The Android APK updater and
foreground-service/headset gesture integrations are not applicable on Linux;
update by replacing the client bundle with a newer compatible build. Use your
desktop's sound settings for hardware routing and Bluetooth profiles. If the
audio device or service is lost, the client shuts down the connection and can
be reconnected after the device/service is restored.

## Architecture

```text
Dart (shared UI, UDP discovery, history)
   | com.audiobridge/audio (Flutter method channel)
GTK runner / native worker
   |                |
PulseAudio API      DTLS + X25519 pairing (common/)
(PipeWire works)    encrypted LAN audio, mic, control
   |
Opus/PCM jitter queue and playback
Mono Opus microphone return
```

The engine uses bounded, sample-counted reorder buffers, decodes Opus in
playback order, and handles PulseAudio requests without blocking GTK. Network
handshakes, device opens, and shutdown are performed on background workers.

## Verification

```bash
cd flutter_app
flutter test

# Native transport regression test (no Flutter, display or sound daemon needed)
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

The native test peers only with an ephemeral loopback SecureServer fixture. It
checks matching pairing codes, rejection, reconnect, desktop control, metadata,
settings, RTT, queue bounds and cancellation. The optional audio test opens a
private PulseAudio instance with synthetic sources, not your physical mic or
desktop mixer. There is also a GitHub Actions build/test matrix for Ubuntu,
Debian and Arch, plus a Debian PipeWire compatibility check.

### Initial port validation (2026-12-01, x86-64)

| Environment | Release build | Flutter tests | Native DTLS + virtual audio |
| --- | --- | --- | --- |
| Ubuntu 24.04 (WSL) | Pass | 75/75 | Pass (PulseAudio) |
| Debian 12 (clean isolated rootfs) | Pass | 75/75 | Pass (PulseAudio and PipeWire) |
| Arch rolling (clean isolated rootfs) | Pass | 75/75 | Pass (PulseAudio) |

The real GTK discovery, storage and native method-channel smoke test also
passed on Ubuntu/WSLg. The release bundles were checked for missing dynamic
libraries. Actual Bluetooth hardware, physical audio latency, ARM64, and
long-duration LAN playback still need target-device testing.

The 0.3.1 published release reports passing all six Linux client/server CI
jobs; the table above retains the original 0.3.0 port's recorded test counts,
not fresh execution evidence. The [0.3.2 client CI](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47854322087)
again passed all three Linux client jobs, including Debian PipeWire checks.
See [REVIEW.md](../../REVIEW.md).
