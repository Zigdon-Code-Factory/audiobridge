# AudioBridge Client for macOS

AudioBridge 0.4.1 includes a native macOS receiver. It plays encrypted Opus or PCM
from an AudioBridge server, returns mono microphone audio and displays shared
windows and screens. It uses the shared Flutter UI with a native CoreAudio backend.
For sending audio from a Mac, see the separate [macOS server](../../mac/README.md).

For a prebuilt-app installation, first pairing and audio setup, see the
[macOS client getting-started guide](../../GETTING_STARTED.md#macos).

## Requirements and installation

- macOS 12.0 or newer (the Xcode deployment target).
- Apple Silicon for the published `AudioBridge-Client-macOS-arm64.zip`.
  Download from the [0.4.1 release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1),
  verify against `SHA256SUMS.txt`, and extract `AudioBridge Client.app`.
- The download is not notarized. Follow macOS's normal approval
  prompts for opening it. No DMG or notarized installer is supplied.

## Build and run

Install Xcode, Flutter 3.41.4, Git and CMake 3.21+ (`brew install cmake`).
Run these commands from `flutter_app/` to use the same SDK and release
build command as [Apple CI](../../.github/workflows/apple-release.yml).

```bash
flutter config --enable-macos-desktop
flutter doctor -v
flutter pub get
flutter test --no-pub
flutter run -d macos
flutter build macos --release
open "build/macos/Build/Products/Release/AudioBridge Client.app"
```

Xcode runs `macos/native/build_native.sh` to build the C++ library and pinned
Opus 1.5.2/mbedTLS 3.6.2 dependencies into `build/macos-native/`. The
0.4.1 hosted build produced a universal app. Apple Silicon remains the
supported download target.

## Use the client

1. Allow **Local Network** access if prompted. Choose **Scan for Servers** or
   **Add PC by IP address**. Compare all six pairing digits on both devices
   before approving on the server.
2. Playback uses the default output. You can adjust volume, mute playback
   and view latency. Grant **Microphone** access for mic return and check the indicator
   after pairing or reconnecting. Capture can start or resume automatically.
   **Auto** follows the Mac's default input, **Phone** selects its built-in
   mic and **Bluetooth** requires a headset profile with a microphone.
3. With **Admin** and server **Video sharing** enabled, select **Watch a PC
   window**. With **Allow remote control** enabled on the server, choose
   **Use as touchpad** to control the PC with your mouse over the picture.
   Input pauses when the viewer loses focus. The Mac client can forward a
   gamepad to Windows and Linux servers. See
   [permissions, video and remote control](../README.md#permissions-video-and-remote-control)
   for media controls, PC settings and server requirements.

Pairing history and the persistent client identity are kept in
the sandboxed user's Application Support `AudioBridge` directory. Retain that
data and bundle identifier (`com.audiobridge.audiobridge`) when upgrading.

## Native implementation and validation

- `Runner/AudioBridgePlugin.swift` handles the Flutter method channel,
  permissions, default-device changes, microphone lifecycle, VideoToolbox
  H.264 decoding and GameController input.
- `native/audiobridge_macos.cpp` uses CoreAudio DefaultOutput for playback,
  HALOutput for capture, and AudioConverter for hardware-rate conversion.
- `common/client_*` (at repository root) supplies the shared encrypted
  connection, playback jitter buffer, decoder and mic encoder used by Android
  and iOS too.

The [0.4.1 release checks](../../REVIEW.md) verified the build, arm64 slice,
bundle version and code signature. Physical audio, video, Bluetooth and
controller behavior still need device tests. The foreground notification,
headset double-tap mute and APK updater are Android features. Update the client
manually by replacing the app bundle or rebuilding from newer source.
