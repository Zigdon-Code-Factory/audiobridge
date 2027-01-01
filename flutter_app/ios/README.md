# AudioBridge Client for iPhone and iPad

AudioBridge Client 0.4.1 targets iOS and iPadOS 13.0 or later. Build and
sign it on a Mac to install it on your device. The release provides source
only, with no signed IPA, App Store or TestFlight distribution.
For a first installation and connection, see the
[iPhone/iPad getting-started guide](../../GETTING_STARTED.md#iphone-and-ipad).
The iOS app uses the shared Flutter UI and the following native components.

- `Runner/AudioBridgePlugin.swift` handles the `com.audiobridge/audio` method channel,
  AVAudioSession, VideoToolbox H.264 decoding and GameController input.
- `native/audiobridge_ios.cpp` provides the RemoteIO audio unit (playback and microphone)
  and the C API that Swift calls. iOS, Android and macOS share connection,
  jitter buffer, audio decoding and microphone encoding code in
  `common/client_*.h` and `common/client_connection.cpp`.
- `native/build_native.sh` builds the engine, Opus and mbedTLS into
  `../build/ios-native/<platform>/libaudiobridge_ios.a`. Xcode runs it before every build.

## Build and install (Mac)

1. Install Xcode, Flutter 3.41.4, Git and CMake 3.21+ (`brew install cmake`). Run
   `flutter doctor -v` and ensure the iOS toolchain is ready.
2. In `flutter_app/`, run `flutter pub get`, then `open ios/Runner.xcworkspace`.
3. In Xcode, select the Runner target, then Signing & Capabilities, and pick your Apple ID's
   Personal Team. The default bundle ID is `com.audiobridge.audiobridge`.
   If it is unavailable, choose a unique ID, such as `com.<yourname>.audiobridge`.
   Keep the same ID/team on future builds to preserve the app container and pairings.
4. Connect the iPhone or iPad and trust the Mac. On iOS or iPadOS 16 or
   newer, enable Developer Mode under Settings > Privacy & Security.
5. In `flutter_app/`, run `flutter devices`, then `flutter run --release -d <device-id>`
   with your device's ID. A release build can launch after you unplug the device.
6. If prompted, trust the developer certificate under Settings > General >
   VPN & Device Management on the device.

The first build downloads Opus 1.5.2 and mbedTLS 3.6.2 and takes a few minutes.
Personal Team provisioning normally expires after 7 days. Rebuild and sign
again to renew it. For the [Apple CI](../../.github/workflows/apple-release.yml)
simulator check, run `flutter pub get` and `flutter build ios --simulator --debug`
from `flutter_app/`. CI checks the version and build number in
`build/ios/iphonesimulator/Runner.app`.

For branding changes, see the [launch image guide](Runner/Assets.xcassets/LaunchImage.imageset/README.md).

## Using it

- Allow **Local Network** access when prompted. Grant **Microphone** access
  for mic return. Check the mic indicator after connecting or reconnecting
  because capture may start or resume automatically.
- Tap **Add PC by IP address** and enter the server's IPv4 address. The app
  uses unicast discovery because it lacks Apple's multicast entitlement.
  **Scan for Servers** probes saved and manually added addresses. Add the
  new address if the server's IP changes.
- Compare all six pairing digits on both devices before approving the connection.
  Playback and microphone traffic use the encrypted DTLS session.
- Select Auto, Phone (built-in mic), or Bluetooth for microphone return. A
  headset microphone requires a suitable HFP route, which may reduce playback
  fidelity relative to A2DP. iOS manages routes through AVAudioSession. The
  client handles audio interruptions, route changes and media-services resets.
- The app declares background audio support. Video and remote input pause
  when the app goes into the background.
- Pairings and persistent identity live under app-private Application Support
  `AudioBridge` (excluded from backup on a best-effort basis).
- With **Admin** and server **Video sharing** enabled, tap **Watch a PC window**
  and select a window or display. For touch input, enable **Allow remote
  control** on the server and tap **Use as touchpad** in the viewer. Gamepad
  forwarding requires a compatible Windows or Linux server. See
  [permissions, video and remote control](../README.md#permissions-video-and-remote-control)
  for gestures, controller requirements and PC media and settings access.
- Filter Xcode's console or Console.app on `AudioBridge` for native logs.

## Not on iOS yet

- In-app updates (the Android updater installs APKs).
- Lock-screen and notification controls (Android's foreground-service notification).
- Android Telecom/AVRCP headset double-tap mute integration.

Update by building and reinstalling with the same signing identity.
The [0.4.1 release checks](../../REVIEW.md) covered simulator compilation and
version metadata. Physical audio and video, lock-screen playback, interruption
recovery, Bluetooth and controllers still need device tests.
