# AudioBridge Client (Flutter)

The Flutter client plays PC audio and can return microphone audio or show a
window or display over the same authenticated DTLS session. This guide covers
**0.4.1**, Android build **21**.

For installation and first-time setup, open the [getting-started guide](../GETTING_STARTED.md)
for [Android](../GETTING_STARTED.md#android),
[iPhone/iPad](../GETTING_STARTED.md#iphone-and-ipad),
[macOS](../GETTING_STARTED.md#macos), or [Linux](../GETTING_STARTED.md#linux).
It includes direct downloads, pairing, listening, microphone return and troubleshooting.

| Target | Native audio backend | H.264 decoder | Guide |
| --- | --- | --- | --- |
| Android | Oboe + JNI | MediaCodec | [Install](#android-install-and-use) · [Build](#android-build-requirements) |
| iOS / iPadOS | RemoteIO + AVAudioSession | VideoToolbox | [iOS client](ios/README.md) |
| macOS | CoreAudio DefaultOutput/HALOutput + AudioConverter | VideoToolbox | [macOS client](macos/README.md) |
| Linux | PulseAudio / PipeWire (`pipewire-pulse`) | OpenH264 | [Linux client](linux/README.md) |

The Flutter Windows and web projects are scaffolding only. For sending audio
and video, see the [Windows](../windows/README.md), [Linux](../linux/README.md)
or [macOS](../mac/README.md) server guides.

## Permissions, video and remote control

New pairings start as **Read only**. All clients can listen and adjust their
own volume and mute. Only the longest-connected client can return microphone
audio. When it disconnects, the next oldest client becomes eligible. This
rule applies to both roles.

The server owner can grant **Admin** per device for PC media controls and
video. Admins can also edit **PC settings** on Windows and Linux servers.
The macOS server supports media commands and keeps audio settings read-only.

1. For video, use version 0.4.0 or later on both ends. Enable **Video sharing**
   on the server. On the Admin client, choose **Watch a PC window**, then a
   window or an entire display. Turning sharing off on the server stops video
   and remote input while audio continues.
2. Open **Video options** to save quality and frame rate per server, show
   estimated latency or request **Keep in view** for a window. The 90 and
   120 fps choices depend on the client display. Actual rates also depend on
   capture, encoding, network conditions and decoding.
3. For input, the server owner must also enable **Allow remote control** under
   **Devices** (**Devices & Access** on macOS). This switch defaults to off
   and applies to all Admin viewers. While watching, choose **Use as touchpad**.
   On mobile, slide to move, tap to click and slide two fingers to scroll.
   On desktop, move, click or scroll over the picture.

With remote control enabled, compatible gamepads connected to the client
forward input automatically while watching, even with touchpad mode off.
Windows servers need ViGEmBus and Linux servers need write access to
`/dev/uinput` for virtual controllers. Mac servers support mouse input only.
See [device permissions](../windows/DEVICE_PERMISSIONS.md) and the server
guides above for capture and input requirements.

## Android install and use

Download `AudioBridge-Client-Android.apk` from the
[0.4.1 release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1)
and verify its SHA-256 against `SHA256SUMS.txt`. Use the same signing identity
to upgrade in place and keep pairings and settings. The identical
`AudioBridge-Android.apk` supports pre-0.3.1 updaters. Use **App updates**
on Android for [verified upgrades](../UPDATING.md).

1. Start an AudioBridge server on your LAN. Allow UDP 4011 for discovery and
   UDP 4012 for the session. Grant **Microphone** for mic return, **Nearby
   devices** for Bluetooth routing on Android 12+ and **Notifications** for
   streaming controls on Android 13+.
2. Tap **Scan for Servers**, choose the server and compare the six-digit code shown
   on both devices before approving on the server.
3. Use the app volume slider and mute independently of the phone's system
   media volume. If playback is quiet, check both controls.
4. Check the mic indicator when connecting or reconnecting. The app may
   start or resume capture automatically. Choose Auto, Phone or Bluetooth.
   The foreground service can keep recording when you switch apps or lock
   the screen.

When using a compatible Bluetooth headset, supported double-tap gestures
toggle soft mic mute and provide feedback tones. Soft mute keeps capture
open and sends silence. The in-app mic button unmutes a soft-muted mic
or stops an active, unmuted mic. Reconnecting can reopen a soft-muted mic
with mute cleared. For listening only, leave Android microphone permission
off. Phone mic mode can retain stereo A2DP playback. Bluetooth mic mode
requests a headset communication route and can reduce playback fidelity.
If routing fails, Android may keep another input active. Check the route
before a call. On Android 16+, the app waits longer before restarting
an AirPods call route. See the
[release history](../RELEASE_NOTES.md).

### Back and Stop on Android

On the main screen, pressing or swiping **Back** while connecting, pairing
or connected moves the app to the background and keeps the session alive.
Tap the streaming notification to return to the same screen. During pairing
or when the notification is unavailable, use Recents or the launcher.
To end a stream, tap **Disconnect** in the app or **Stop** in the notification.

Inside the video viewer, **Back** leaves full screen, returns to the window
list, then closes the viewer. Audio stays connected. Switching apps pauses
video and remote input until you return.

## Android build requirements

- Use Flutter 3.41.4 to match Linux and Apple CI. The project declares
  Dart `^3.7.2` and the locked packages require Dart 3.9 or newer.
- Install Git and JDK 17. Use Android SDK Manager to install the SDK,
  Flutter's NDK version and CMake 3.18.1. The Android `minSdk` comes from
  Flutter (API 24 with current tooling). API 27+ is recommended for AAudio.
  Oboe can use OpenSL ES on older devices.
- Android Gradle config builds `armeabi-v7a`, `arm64-v8a` and `x86_64`.

Run these commands from `flutter_app/`. For `flutter run`, select an Android
device or emulator. Quit the debug session before building the release APK.

```bash
flutter doctor -v
flutter pub get
flutter test
flutter run
flutter build apk --release
```

The APK is at `build/app/outputs/flutter-apk/app-release.apk`. Normal Flutter
tooling regenerates production plugin registration. Omit `--no-pub` after
integration test builds. The Gradle release build uses the local debug
signing key. Android accepts an in-place upgrade only if that key matches
the installed APK's signing identity.

## Architecture and dependencies

```text
Dart UI, discovery and persistent server history
  -> native method channel
  -> AB_CONNECT2 pairing + DTLS on UDP 4012
  -> encrypted Opus/PCM -> jitter queue -> native audio output
  <- mono microphone capture -> Opus -> same encrypted session
  -> optional H.264 window/display stream -> native decoder -> Flutter texture
  <- optional mouse and gamepad input while watching
```

Android, iOS and macOS share the C++ engine in [common](../common/).

- `client_connection.cpp` handles pairing, DTLS, the receive loop, controls and mic upload.
- `client_playback.h` and `client_jitter_buffer.h` buffer samples, decode
  Opus/PCM and render audio across callback sizes.
- `client_mic.h` encodes mono microphone audio with Opus.
- Android's `android/app/src/main/cpp/native_audio.cpp` supplies Oboe streams
  and JNI. Apple platforms supply the corresponding CoreAudio engine.
  Linux uses its own native transport/audio integration with the common
  cryptographic protocol.

The Android native build fetches Oboe 1.9.0, Opus 1.5.2 and mbedTLS 3.6.2
automatically. Oboe requests low-latency playback and exclusive sharing where
appropriate. The OS decides the actual mode. Bluetooth communication
uses shared mode. Android applies system volume separately from app gain.

Windows and Linux default to a 10 ms playback buffer. The desktop slider
goes up to 100 ms, and an Admin client can request up to 150 ms in
**PC settings**. The shared engine tracks actual queued sample frames, bounds
backlog, re-primes after underruns and fades toward silence when empty.
Latency figures are estimates.

See [SPEC.md](../SPEC.md) for protocol details and [tests](../tests/README.md)
for native, Flutter and real-device regression commands.
