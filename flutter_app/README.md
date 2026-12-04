# AudioBridge Client (Flutter)

The same Flutter client supports **Android**, **iOS**, **macOS**, and **Linux** desktop.
- For Arch, Debian, and Ubuntu build instructions, audio routing, and tests, see [Linux client](linux/README.md).
- For iPhone/iPad build instructions, see [iOS client](ios/README.md).

## Android Client

Discovers and connects to an AudioBridge Server on the local network, receiving Opus-encoded or PCM audio over UDP and playing it back with ultra-low latency via Oboe (Android), CoreAudio RemoteIO (iOS), CoreAudio DefaultOutput/HALOutput (macOS), or PipeWire/PulseAudio (Linux).

## Requirements

- Flutter 3.29+ (Dart SDK `^3.7.2`) with Android SDK / Xcode (for iOS/macOS)
- Android NDK (installed via Flutter — `flutter doctor` will verify)
- Android device or emulator running API 27+ (recommended for low-latency AAudio)
  - API 21+ is supported but falls back to OpenSL ES with higher latency

## Architecture

```
UDP Discovery (4011) → AB_CONNECT2 pairing + DTLS (4012) → encrypted Opus/PCM packets
  common/client_connection.cpp   pairing, DTLS, receive loop, control and mic upload
  common/client_playback.h       Opus/PCM decode, jitter buffer, real-time render
  common/client_mic.h            microphone Opus encoding
  android/app/src/main/cpp/native_audio.cpp   Oboe streams + JNI
```

The `common/client_*` code is shared with the iOS app (`ios/native/audiobridge_ios.cpp`
supplies RemoteIO instead of Oboe), so protocol and jitter-buffer changes apply to both.
Its host tests are `tests/client_audio_test.cpp` and `tests/client_connection_test.cpp`.

## Build & Run

```bash
# From the flutter_app/ directory:
flutter pub get
flutter run          # debug on connected device
flutter build apk    # release APK
```

The native C++ code (Opus decoder + Oboe player) is built automatically by the NDK via CMake — no manual steps needed. Oboe and Opus are fetched via CMake FetchContent.

## Native Dependencies

Built automatically from source via `android/app/src/main/cpp/CMakeLists.txt`:

- **Oboe 1.9.0** — low-latency audio output (AAudio on API 27+, OpenSL ES fallback)
- **Opus 1.5.2** — audio codec (decode + packet loss concealment)

## Protocol

See `../SPEC.md` for the full AudioBridge protocol specification.

## Notes

- Playback volume is controlled via Android system volume
- The app uses Oboe's exclusive mode for lowest possible latency
- Jitter buffer adapts between 1-3 frames (10-30ms) based on network conditions
- Opus PLC (packet loss concealment) fills gaps on packet loss
