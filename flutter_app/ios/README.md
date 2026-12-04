# AudioBridge for iPhone (test build)

The iOS app uses the same Flutter UI as Android. The native layer is:

- `Runner/AudioBridgePlugin.swift`: the `com.audiobridge/audio` method channel and
  AVAudioSession (Android equivalent: `MainActivity.kt`).
- `native/audiobridge_ios.cpp`: the RemoteIO audio unit (playback and microphone) and the C
  API that Swift calls. The connection, jitter buffer, decoding and microphone encoding are
  shared with Android in `common/client_*.h` and `common/client_connection.cpp`.
- `native/build_native.sh`: builds the engine, Opus and mbedTLS into
  `../build/ios-native/<platform>/libaudiobridge_ios.a`. Xcode runs it before every build.

## Build and install (Mac)

1. Install Xcode, Flutter and CMake (`brew install cmake`).
2. In `flutter_app/`, run `flutter pub get`, then `open ios/Runner.xcworkspace`.
3. In Xcode, select the Runner target, then Signing & Capabilities, and pick your Apple ID's
   Personal Team. If Xcode says the bundle identifier is unavailable, change it to something
   unique, such as `com.<yourname>.audiobridge`.
4. Connect the iPhone and turn on Developer Mode (Settings > Privacy & Security).
5. In `flutter_app/`, run `flutter run --release`. A release build keeps working after you
   unplug the phone; Flutter debug builds only start from Xcode or `flutter run`.
6. On the first install, trust the developer certificate on the phone:
   Settings > General > VPN & Device Management.

The first build downloads Opus and mbedTLS and takes a few minutes. With a free Apple ID the
install expires after 7 days; build again to renew it.

## Using it

- Allow the Microphone and Local Network prompts.
- iPhone apps can't broadcast on the network without an entitlement Apple grants to paid
  developer accounts, so the first time, tap **Add PC by IP address** and enter the PC's IPv4
  address (`ipconfig` on the PC). After the first connection, the PC is listed under Recent
  and Scan finds it at that address.
- Native logs appear in Xcode's console and in Console.app; filter on `AudioBridge`.

## Not on iOS yet

- In-app updates (the Android updater installs APKs).
- Lock-screen and notification controls (Android's foreground-service notification).
