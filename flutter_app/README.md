# AudioBridge Client (Flutter)

The shared Flutter receiver plays PC audio and optionally returns a microphone
over authenticated DTLS. Current release: **0.3.3**, Android build **19**.

For installation and first-time setup, start with the
[getting-started guide](../GETTING_STARTED.md): [Android](../GETTING_STARTED.md#android),
[iPhone/iPad](../GETTING_STARTED.md#iphone-and-ipad),
[macOS](../GETTING_STARTED.md#macos), or [Linux](../GETTING_STARTED.md#linux).
It includes direct downloads, pairing, listening, microphone return and troubleshooting.

| Target | Native audio backend | Guide |
| --- | --- | --- |
| Android | Oboe + JNI | Below |
| iOS / iPadOS | RemoteIO + AVAudioSession | [iOS client](ios/README.md) |
| macOS | CoreAudio DefaultOutput/HALOutput + AudioConverter | [macOS client](macos/README.md) |
| Linux | PulseAudio / PipeWire (`pipewire-pulse`) | [Linux client](linux/README.md) |

Windows and web Flutter scaffolding do not supply a native streaming backend.
The Windows application in the repository's top-level `windows/` directory is
the server, not this client.

## Android: install and use

Download `AudioBridge-Client-Android.apk` from the
[latest release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest)
and verify its SHA-256. Install over the previous version with the same signing
identity to retain pairings/settings. The identical `AudioBridge-Android.apk`
is provided for compatibility with pre-0.3.1 updaters. Use **App updates** on
Android for verified future upgrades; see [UPDATING](../UPDATING.md).

1. Start an AudioBridge server on your LAN, with UDP 4011/4012 accessible.
2. Scan for servers, choose the server and compare the six-digit code shown
   on both devices before approving on the server.
3. Use the app volume slider and mute independently of the phone's system
   media volume. If playback is quiet, check both controls.
4. Enable the microphone if wanted, and choose Auto, Phone or Bluetooth.
   Only the first connected receiver has microphone-return eligibility; if it
   disconnects the next oldest becomes eligible. The mobile client may start
   or resume capture on connection, so check its microphone indicator.
5. Allow microphone permissions for return audio, nearby-device/Bluetooth
   permissions for headset routing on supported Android versions, and
   notifications for controls while streaming in the background. Android's
   microphone foreground service supports recording when you switch apps
   or lock the screen during a streaming session.

When using a compatible Bluetooth headset, supported double-tap gestures
toggle soft mic mute and provide feedback tones. Phone mic mode can retain
stereo A2DP playback; Bluetooth mic mode uses a headset communication route
and can reduce playback fidelity. Device/OS support varies. The microphone
button can stop capture entirely. Android 16+ has special handling for
AirPods call-route recycling. See the [release history](../RELEASE_NOTES.md).

Use **PC settings** and media controls only when the server supports them and
has granted your device Admin. Read-only still allows receiving audio and
eligible mic return. See [device permissions](../windows/DEVICE_PERMISSIONS.md).

## Android build requirements

- Flutter 3.29+ (Dart SDK constraint `^3.7.2`); use the current project SDK
  or the Flutter 3.41.4 CI baseline.
- Android SDK, NDK, Java/Gradle and CMake as configured by Flutter/Gradle.
  Run `flutter doctor -v` to check them. The Android `minSdk` is inherited
  from the Flutter SDK (API 24 with current tooling); API 27+ is recommended
  for AAudio. Oboe can use OpenSL ES on older devices.
- Android Gradle config builds `armeabi-v7a`, `arm64-v8a` and `x86_64`.

From `flutter_app/`:

```bash
flutter pub get
flutter run
flutter build apk --release
```

The APK is at `build/app/outputs/flutter-apk/app-release.apk`. Normal Flutter
tooling regenerates production plugin registration; do not use `--no-pub`
after integration test builds. Release signing currently uses the existing
debug signing identity for sideload upgrades, not a Play Store signing key.

## Architecture and dependencies

```text
Dart UI, discovery and persistent server history
  -> native method channel
  -> AB_CONNECT2 pairing + DTLS on UDP 4012
  -> encrypted Opus/PCM -> jitter queue -> native audio output
  <- mono microphone capture -> Opus -> same encrypted session
```

Android, iOS and macOS share the C++ engine in `../common/`:

- `client_connection.cpp`: pairing, DTLS, receive loop, controls and mic upload.
- `client_playback.h` and `client_jitter_buffer.h`: sample-counted jitter
  buffer, Opus/PCM decode and real-time render across callback sizes.
- `client_mic.h`: mono Opus microphone encoding.
- Android's `android/app/src/main/cpp/native_audio.cpp` supplies Oboe streams
  and JNI; Apple platforms supply the corresponding CoreAudio engine.
  Linux uses its own native transport/audio integration with the common
  cryptographic protocol.

The Android native build fetches Oboe 1.9.0, Opus 1.5.2 and mbedTLS 3.6.2
automatically. Oboe requests low-latency playback and exclusive sharing where
appropriate, but the OS decides the actual mode; Bluetooth communication
uses shared mode. Android applies system volume separately from app gain.

Windows/Linux servers control the jitter target (0–150 ms, default 10 ms)
and frame size. The shared engine tracks actual queued sample frames, bounds
backlog, re-primes after underruns and fades toward silence when empty.
Latency figures are estimates, not guaranteed end-to-end measurements.

See [SPEC.md](../SPEC.md) for protocol details and [tests](../tests/README.md)
for native, Flutter and real-device regression commands.
