# AudioBridge Client for macOS

AudioBridge 0.3.3 includes a native macOS receiver. It plays encrypted Opus or PCM
from an AudioBridge server and returns mono microphone audio. It uses the same
Flutter client UI as Android, iOS and Linux, with a native CoreAudio backend.
For sending audio from a Mac, see the separate [macOS server](../../mac/README.md).

For a prebuilt-app installation, first pairing and audio setup, see the
[macOS client getting-started guide](../../GETTING_STARTED.md#macos).

## Requirements and installation

- macOS 12.0 or newer (the Xcode deployment target).
- Apple Silicon for the published `AudioBridge-Client-macOS-arm64.zip`.
  Download from the [latest release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest),
  verify against `SHA256SUMS.txt`, and extract `AudioBridge Client.app`.
- The download is not notarized. Follow macOS's normal approval
  prompts for opening it. No DMG or notarized installer is supplied.

## Build and run

Install Xcode, Flutter (3.41.4 is the Linux CI baseline; the project's Dart
constraint is `^3.7.2`), Git and CMake 3.21+ (`brew install cmake`). From
`flutter_app/`:

```bash
flutter config --enable-macos-desktop
flutter doctor -v
flutter pub get
flutter run -d macos
flutter build macos --release
open "build/macos/Build/Products/Release/AudioBridge Client.app"
```

Xcode runs `macos/native/build_native.sh` to build the C++ library and pinned
Opus 1.5.2/mbedTLS 3.6.2 dependencies into `build/macos-native/`. The native
configuration supports architecture lists. The 0.3.2 hosted build includes
arm64 and x86_64 slices, but only Apple Silicon is the supported download
target; physical Intel/Apple Silicon runtime audio is not verified.

## Use the client

Scan for servers or choose **Add PC by IP address**, then approve the matching
pairing code on the server. Grant microphone access in System Settings >
Privacy & Security if using mic return. Playback uses the system default output;
the shared microphone source selector supports automatic/default, built-in
and Bluetooth inputs when available. AudioBridge reports microphone start
failures rather than treating them as success. Bluetooth routing depends on
the device's macOS audio profile. Check the microphone indicator after pairing
or reconnecting: unlike Linux, this client uses the shared mobile-style mic
startup/resume preference.

Independent volume, mute, latency details and saved pairings are available.
PC media/settings are enabled only if the server supports them and the owner
grants Admin. Pairing history and the persistent client identity are kept in
the sandboxed user's Application Support `AudioBridge` directory; retain that
data and bundle identifier (`com.audiobridge.audiobridge`) when upgrading.

## Native implementation and validation

- `Runner/AudioBridgePlugin.swift` handles the Flutter method channel,
  permissions, default-device changes and microphone lifecycle.
- `native/audiobridge_macos.cpp` uses CoreAudio DefaultOutput for playback,
  HALOutput for capture, and AudioConverter for hardware-rate conversion.
- `common/client_*` (at repository root) supplies the shared encrypted
  connection, playback jitter buffer, decoder and mic encoder used by Android
  and iOS too.

The macOS release build passed; physical input/output, Bluetooth and long LAN
soaks still require testing. Android-specific notification, Telecom headset
gesture and APK-update behavior is not implemented on macOS. Install future
updates manually by replacing the app bundle, or rebuild from newer source.
