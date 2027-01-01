# AudioBridge Client for iPhone and iPad

The iOS client is included in 0.4.0 (iOS/iPadOS deployment target 13.0). The
release passed a simulator build, but no device-signed IPA or App Store/TestFlight
release is published. Build and sign it on a Mac to install it on your device.
For a first installation and connection, see the
[iPhone/iPad getting-started guide](../../GETTING_STARTED.md#iphone-and-ipad).
The iOS app uses the same Flutter UI as Android. The native layer is:

- `Runner/AudioBridgePlugin.swift`: the `com.audiobridge/audio` method channel and
  AVAudioSession (Android equivalent: `MainActivity.kt`).
- `native/audiobridge_ios.cpp`: the RemoteIO audio unit (playback and microphone) and the C
  API that Swift calls. The connection, jitter buffer, decoding and microphone encoding are
  shared with Android and macOS in `common/client_*.h` and `common/client_connection.cpp`.
- `native/build_native.sh`: builds the engine, Opus and mbedTLS into
  `../build/ios-native/<platform>/libaudiobridge_ios.a`. Xcode runs it before every build.

## Build and install (Mac)

1. Install Xcode, Flutter, Git and CMake 3.21+ (`brew install cmake`). Run
   `flutter doctor -v` and ensure the iOS toolchain is ready.
2. In `flutter_app/`, run `flutter pub get`, then `open ios/Runner.xcworkspace`.
3. In Xcode, select the Runner target, then Signing & Capabilities, and pick your Apple ID's
   Personal Team. The default bundle ID is `com.audiobridge.audiobridge`.
   If it is unavailable, choose a unique ID, such as `com.<yourname>.audiobridge`.
   Keep the same ID/team on future builds to preserve the app container and pairings.
4. Connect the iPhone and turn on Developer Mode (Settings > Privacy & Security).
5. In `flutter_app/`, run `flutter run --release`. A release build keeps working after you
   unplug the phone; Flutter debug builds only start from Xcode or `flutter run`.
6. On the first install, trust the developer certificate on the phone:
   Settings > General > VPN & Device Management.

The first build downloads Opus 1.5.2 and mbedTLS 3.6.2 and takes a few minutes.
Personal Team provisioning normally expires after 7 days; build/sign again
to renew it. To check compilation without a device, run
`flutter build ios --simulator` from `flutter_app/`.

## Using it

- Allow the Microphone and Local Network prompts.
- This app does not request Apple's restricted multicast networking entitlement,
  so it uses unicast discovery instead of broadcast. Tap **Add PC by IP address**
  and enter the server's IPv4 address. After the first connection, the PC is
  listed under Recent and Scan probes its saved address; update it if the PC's IP changes.
- Compare all six pairing digits on both devices before approving the connection.
  Playback and microphone traffic use the encrypted DTLS session.
- Select Auto, Phone (built-in mic), or Bluetooth for microphone return. A
  headset microphone requires a suitable HFP route, which may reduce playback
  fidelity relative to A2DP. iOS manages routes through AVAudioSession. The
  client handles audio interruptions, route changes and media-services resets;
  verify actual recovery on your device. Check the mic indicator on connect or
  reconnect, since the shared mobile UI may start/resume microphone return.
- The app declares background audio support, but physical lock-screen,
  interruption, Bluetooth and microphone behavior has not been release-tested.
- Pairings and persistent identity live under app-private Application Support
  `AudioBridge` (excluded from backup on a best-effort basis).
- PC settings require a capable Windows/Linux server and a current Admin grant,
  media controls any server with one. Read-only audio/mic return remains available.
- **Watch a PC window** also needs Admin. With **Allow remote control** on at the
  server, the screen works as a touchpad and a connected game controller is passed
  on. Controllers and real devices have not been release-tested; the simulator has.
- Native logs appear in Xcode's console and in Console.app; filter on `AudioBridge`.

## Not on iOS yet

- In-app updates (the Android updater installs APKs).
- Lock-screen and notification controls (Android's foreground-service notification).
- Android Telecom/AVRCP headset double-tap mute integration.

Update by building and reinstalling with the same signing identity. See
[release validation](../../REVIEW.md) and [the client overview](../README.md).
