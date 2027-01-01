# Regression tests

Current release baseline: **0.4.1** (Android build 21). Tests separate shared
native logic, platform integration, UI fixtures and physical-device checks.
See [REVIEW.md](../REVIEW.md) for recorded results and limitations. Run commands
from the repository root unless a section specifies another directory.

## Test suites at a glance

| Component | Test entry point |
| --- | --- |
| Shared playback, video, input, pairing/transport, Windows server and mic IPC | `tests/CMakeLists.txt` (dependency checkouts required for some suites) |
| Windows server DSP, UI bridge and updater | `windows/CMakeLists.txt` |
| Shared Flutter UI / client workflows | `flutter test` in `flutter_app/` |
| Android native installer policy | `:app:testReleaseUnitTest` Gradle task |
| Linux server | [Linux server verification](../linux/README.md#verification) |
| Linux receiver | [Linux client verification](../flutter_app/linux/README.md#verification) |
| macOS server | Native protocol and VideoToolbox tests in `mac/CMakeLists.txt` |
| iOS and macOS clients | Flutter tests, Apple platform builds and device checks below |

## Window video

The shared `video_protocol` test covers request validation, fragmentation, XOR
repair, reordering, wraparound and recovery at a keyframe. `input_protocol`
covers mouse and controller state, repeats, packet loss, late joins and stream
changes. The Windows and Linux `peer_control` tests check Admin access.
Windows also checks video and mouse requests from both roles and verifies
that a downgrade blocks the next video fragment.

From `flutter_app/`, run `flutter pub get` and
`flutter test --no-pub test/window_view_test.dart`. The viewer fixtures cover
source selection, retries, background stop and resume, permission changes,
frame rate and placement, touchpad gestures, mouse input, when controller
forwarding starts and stops, and Back navigation through full screen, the
picture and the source list. The [Linux native video test](../flutter_app/linux/native/tests/video_client_test.cpp)
checks actual mouse and gamepad packet delivery over DTLS.

The following Windows programs require an interactive desktop and run manually.
With the Visual Studio build below, the first two executables are in
`windows/build/security-tests-vs/Release/`. The host requires mbedTLS and
builds in `windows/build/security-tests-vs/stream-host/Release/`.

- `window_stream_test` opens its own windows and checks capture, encoding,
  switching, resizing, minimizing, covering and closing. Run it on an idle PC.
  It requires more than 40 fps for the moving window and checks the frame
  limiter, placement restoration and disabling video sharing during playback.
- `remote_input_test` moves the real mouse pointer inside its own window and plugs in a
  virtual controller if the ViGEmBus driver is installed. It checks for 30 seconds of inactivity at startup.
  Schedule a delay before launching it and keep hands off during the test.
- `window_stream_host <port> <device name> [seconds] [drawn fps] [1 = allow control]`
  runs a separate video server. Use an isolated test network and a dedicated
  directory. The host automatically approves the first new pairing with
  the specified device name and grants Admin to **every** matching saved
  peer. Pairings persist in `approved_peers.txt` beside the test executable.
  The port argument sets the stream port. Discovery binds an ephemeral port,
  so a normal scan on UDP 4011 cannot find the host. Use a test client that
  can connect directly to its IP and stream port or a matching saved endpoint.
  The host plays a quiet tone to show whether video disturbs audio.
  Repeat measurements with its windows minimized while streaming another window
  to check for changes in timer resolution on Windows 11.
  It prints the mouse input its windows receive. `adb shell hid <file>` can simulate a
  controller on the phone. Its Guide button can open Game Bar on the PC and
  divert controller input from other programs.

## In-app updates and releases

After Flutter has generated the Android Gradle wrapper, run
`.\gradlew.bat :app:testReleaseUnitTest` from `flutter_app/android` in PowerShell.
The native Android session policy tests cover callback identity, stale sessions,
confirmation fallback, cancellation, and installed-version reconciliation.
The Flutter update tests also cover automatic/explicit approval handoff, active
session cancellation, stale-error reconciliation and large-text session controls.

Build `audiobridge` and `updater_test` in the Windows server build, then run
`ctest --test-dir windows/build -C Release -R updater --output-on-failure`.
The updater regression covers version comparison, fixed repository/HTTPS policy,
asset SHA-256 metadata, hashing, ZIP traversal/duplicate rejection, required files,
copy-failure rollback and pairing/preferences preservation. Run
`updater_test.exe <release-zip>` to validate the actual packaged runtime, and
`updater_test.exe --online` for an explicit live GitHub check without installation.

In `flutter_app/`, `flutter test --no-pub test/app_updates_test.dart` covers explicit checks, consent,
verified-download/installer ordering, blocked shutdown, persistent bridge failures,
keyboard focus and 320-pixel/200%-text dialog reflow. The desktop fixture harness
includes consent, progress, verification failure and bridge failure update states.
These are not full native installer or hardware audio certification.

The native GUI timer regression (`gui_tick_timer` in both Windows and Linux
server CTest suites) runs the platform event loop without webview polling for
longer than the client's three-second permission expiry. It checks that
periodic maintenance runs on the owning thread, synchronous refresh still
works, nested callbacks cannot reenter maintenance, and shutdown stops the
timer. This complements the physical Pixel minimized-window soak.

See [the update guide](../UPDATING.md#publishing) for packaging and signing.

Windows phone microphone effects have a real-model test in the server build:
`cmake --build windows/build --config Release --target voice_effects_test`, then
`ctest --test-dir windows/build -C Release -R voice_ --output-on-failure`.
With Node.js available, this includes the embedded UI's bridge and control-isolation test.
See [voice effects](../windows/VOICE_EFFECTS.md) for routing and runtime dependencies.

### Desktop layout and interaction checks

The optional Edge/Playwright harness renders the production embedded HTML with
fixture native-bridge responses. It does not connect phones, record real audio,
or modify pairings. Install its development-only dependencies in the build directory.

```powershell
npm install --prefix windows/build/ui-review --no-audit --no-fund playwright @axe-core/playwright
$env:PLAYWRIGHT_MODULE = "$PWD/windows/build/ui-review/node_modules/playwright"
$env:AXE_MODULE = "$PWD/windows/build/ui-review/node_modules/@axe-core/playwright"
node tests/ui_layout_test.cjs
```

It checks compact keyboard tabs, initial-viewport access to routing and recording,
rejected-control rollback, local operation feedback, microphone prerequisites,
persistent recording access, unchanged pairing announcements, removal focus,
native capture confirmation, sample availability/reload, visible pairing alerts,
setup recovery, delayed keyboard focus, per-device permission selection/pending/failure
rollback and focus retention, authoritative permission changes and late-save outcomes,
confirmed voice/recording actions, pairing completion focus and outage disablement,
recording completion focus, verified pairing removal, startup-model explanations,
compact endpoint guidance, device-management access, grouped recovery links,
PC microphone passthrough, remote control, video sharing and update dialogs.
The harness checks horizontal overflow and runs axe with the `wcag2a`,
`wcag2aa` and `wcag21aa` tags. Full-page and viewport screenshots plus
`report.json` go to `windows/build/ui-review/screenshots/`. Set
`UI_REVIEW_OUTPUT` to change the folder. Native WebView, screen-reader,
Windows scaling and hardware audio checks remain separate.

## Standalone native tests

Run the three portable tests with CMake 3.20 or newer and a C++17 compiler.
Windows configuration also fetches ViGEmClient for the manual input tools.

```sh
cmake -S tests -B windows/build/playback-tests
cmake --build windows/build/playback-tests --config Release --target playback_frame_test video_protocol_test input_protocol_test
ctest --test-dir windows/build/playback-tests -C Release -R "^(playback_frame|video_protocol|input_protocol)$" --output-on-failure
```

Assertions remain enabled in Release. `playback_frame` checks exact samples,
output bounds and muted draining with different callback sizes and mixed
120/128/240/480/960-frame packets. On Windows it also simulates kernel tap
ring wraparound, overrun and restart. These tests need no Android SDK or audio device.

When the apps' mbedTLS checkout exists at `windows/build/_deps/mbedtls-src`, the same CMake project also builds `secure_transport_test` and, on Windows, `server_security_test`. Use `-DMBEDTLS_SOURCE_DIR=/path/to/mbedtls` for another checkout. Local UDP loopback access is required.

The security tests exercise X25519/HKDF agreement, the comparison code and identity commitment, invalid keys, legacy key rejection, DTLS cookies and retransmission, authenticated test records with type bytes 0x01–0x09, tampering, duplicate/reordered records, previous-session replay, wrong PSKs/identities, and plaintext rejection. The Windows integration test runs the production server on temporary ports and verifies approval/denial, the encrypted READY barrier, mic and metadata delivery, authenticated reconnect, and resistance to plaintext disconnect/control injection. It stores test peer records beside the test executable and revokes its generated peer when finished.

`peer_control_test` runs the production DTLS server on ephemeral loopback ports,
without opening audio devices. The Visual Studio build isolates its temporary
pairing store in `peer-control/Release/`. Linux uses a temporary XDG data
directory. The test covers safe four-field peer
migration, invalid-role fallback, per-key role persistence and restore, independent
connected identities with the same advertised name, reader denial (including old
media commands), admin success, live downgrade and downgrade/regrant queue
invalidation, self-escalation/unknown-command rejection, payload/value validation,
per-session rate limiting, negative application acknowledgements, and continued
reader pause/resume/audio delivery. Build it with the security tests and run
`ctest --test-dir windows/build/security-tests-vs -C Release -R peer_control --output-on-failure`.
See [device permissions](../windows/DEVICE_PERMISSIONS.md) for migration and wire semantics.

On Windows and Linux, `multistream_test` runs eight independent DTLS clients against the
production server. It verifies exact PCM samples at all four frame sizes, fan-out of test
Opus payloads and metadata, per-client sequence numbers, pause isolation, pending
pairing while audio continues, slot limits, wrong-key isolation, microphone
ownership/handoff, individual disconnect/revocation and timeout isolation.

`client_audio_test` and, on Windows, `client_connection_test` cover the native
apps' shared client code (`common/client_*.h` and `common/client_connection.cpp`),
which the Android, iOS and macOS apps compile. The audio test is built when the Opus
checkout at `windows/build/_deps/opus-src` exists (or `-DOPUS_SOURCE_DIR=...`). It
checks settings parsing, sample-exact PCM playback across differently sized device
callbacks, reordering and duplicates, mute and volume, the underrun fade,
malformed-packet rejection, real Opus decoding and microphone packetization. The
connection test pairs the shared client with the production server on ephemeral
ports and verifies the comparison code, settings, audio, metadata and
desktop-control delivery, ping, microphone upload, disconnect, wrong-key rejection,
saved-key reconnect, revocation, server shutdown, and the 5-second timeout when a
PC stops answering. It also checks cancellation and connection-generation isolation.
Neither test opens an audio device. Oboe, RemoteIO and CoreAudio still need
platform-specific validation.

Configure the Windows server first to populate its pinned dependency checkouts.
With both Opus and mbedTLS, the standalone Windows project registers ten
CTest tests. Use the following commands for Visual Studio 2022 x64.

```powershell
cmake -S tests -B windows/build/security-tests-vs -G "Visual Studio 17 2022" -A x64
cmake --build windows/build/security-tests-vs --config Release
ctest --test-dir windows/build/security-tests-vs -C Release -N
ctest --test-dir windows/build/security-tests-vs -C Release --output-on-failure
```

If using another dependency directory, pass `-DOPUS_SOURCE_DIR=...` and
`-DMBEDTLS_SOURCE_DIR=...` at configure time. Without them, dependency-based
tests are skipped. Check the list from `ctest -N` before interpreting results.

## Linux and Apple platform verification

Use the full build and virtual-audio instructions in the [Linux server guide](../linux/README.md#verification)
and [Linux client guide](../flutter_app/linux/README.md#verification). Both workflows
target Ubuntu 24.04, Debian 12 and Arch with isolated PulseAudio tests. Both
add PipeWire checks on Debian 12. Release branches also build the Ubuntu CUDA
server. These fixtures use synthetic audio and leave GPU performance and physical
devices for separate checks.

- The [server workflow](../.github/workflows/linux-server.yml) runs CTest,
  including window capture and remote input under Xvfb, plus GTK smoke,
  server-to-receiver and packaged-launch checks.
- The [client workflow](../.github/workflows/flutter-linux-client.yml) runs
  Flutter tests, a release build and native CTest with `-DAB_LINUX_TESTS=ON`.
  `linux_client_transport` covers the connection. `linux_client_video_input`
  covers OpenH264 decode, parity repair, resizing, keyframe recovery, mouse
  and gamepad packets and evdev mapping.

The [Apple workflow](../.github/workflows/apple-release.yml) cross-compiles the
arm64 server on Intel and runs server tests in a separate native build. The
native suites cover the video and input protocols and VideoToolbox encoding
of synthetic frames. With Xcode, Flutter and CMake on macOS, run these local
checks from the repository root.

```bash
cmake -S mac -B mac/build -DCMAKE_BUILD_TYPE=Release
cmake --build mac/build --parallel
cmake -S mac -B mac/build-tests -DCMAKE_BUILD_TYPE=Release -DAUDIOBRIDGE_BUILD_TESTS=ON
cmake --build mac/build-tests --parallel 3 --target video_protocol_test input_protocol_test h264_encoder_test
ctest --test-dir mac/build-tests --output-on-failure
cd flutter_app
flutter pub get
flutter test --no-pub
flutter build macos --release
flutter build ios --simulator --debug
```

For a real-device Apple check, use the [iOS](../flutter_app/ios/README.md)
or [macOS client](../flutter_app/macos/README.md) guide. Exercise first-pair
code comparison, saved-key reconnect, both PC codecs and all Windows/Linux
frame settings, independent volume/mute, mic source changes, device-route
changes, permission transitions, interruptions and disconnect cleanup.
On iOS test manual IPv4 discovery and local-network denial/recovery plus
background/foreground transitions. On macOS check default output and mic
changes, non-48-kHz hardware, Bluetooth and the virtual-loopback server route.
Check Admin audio settings on Windows and Linux. On a macOS server, test
Admin media actions with Music or Spotify and verify audio settings stay
read-only. Exercise window sharing with Screen Recording permission, mouse
input with Accessibility permission, and a live downgrade to Read only.
Check real-device audio, signing and notarization separately.

## Windows and Android hardware checks

For a manual soak alongside a physical phone, build `lan_stream_probe` and
replace `SERVER_IP` with the server's IPv4 address in this command.

```powershell
./windows/build/security-tests-vs/Release/lan_stream_probe.exe SERVER_IP 4012 180
```

Compare its printed six-digit code with the desktop approval prompt. Each run
uses a fresh temporary identity. The probe counts received audio packets,
payloads containing nonzero bytes and sequence gaps without saving audio.
Encoded Opus silence can contain nonzero bytes. Verify audible output separately.
Revoke its `LAN test receiver` pairing in the desktop UI after testing. Multiple
probe processes exercise concurrent receivers. Physical phones are still needed
to evaluate their playback and Wi-Fi behavior.

For hardware validation, update both apps, compare the six-digit codes, and approve only a match. Exercise PC audio, phone mic, metadata and media controls for at least three minutes with DTLS shown on both devices. Check native logs for disconnects, authentication errors, packet loss, decode errors and underruns. Test a reconnect without another pairing prompt. Do not infer end-to-end latency or audible quality solely from successful packet tests.

On Windows, `microphone_test` exercises the bounded microphone FIFO, prefill and
stale-tail expiry, real named-pipe audio transfer, malformed messages, driver
failure, cancellation, and abrupt client-process termination. It uses the
production service session handler with a fake driver backend. Run
`microphone_test.exe --soak 180` for a three-minute, 9,000-packet IPC soak.
See [Microphone driver](../windows/driver/MICROPHONE.md) for separate driver
signing and hardware endpoint checks.

### Flutter widget tests and Android Back

Run the widget suite from the repository root. The final command selects the
Android Back regression alone.

```sh
cd flutter_app
flutter pub get
flutter test --no-pub
flutter test --no-pub test/mobile_workflow_accessibility_test.dart --plain-name "Android Back"
```

The widget test simulates Back on the connected main screen. It checks that
Flutter calls `moveToBackground`, skips `disconnect` and keeps Streaming visible.
After tapping **Disconnect**, it checks that normal Back navigation is enabled.

On a physical Android phone, check the system Back button and gesture on the
main screen during connection, pairing and playback. Verify the task moves
to the background. During playback, wait longer than five seconds and check
that audio and the server session continue. Tap the foreground notification
and verify the same connected screen returns. Then test **Disconnect** and
notification **Stop** in separate sessions. Check the server's
[disconnect log](../SPEC.md#disconnect-diagnostics) for each session.
A clean client shutdown should log `sent CTRL_DISCONNECT` when the packet
arrives. Back alone should leave the session active.

The mobile accessibility suite checks labeled native buttons, semantic roles and
states, volume units and increase/decrease actions, 48dp Android touch targets,
text contrast, keyboard activation, reduced-motion discovery/pairing and 200%
text reflow at a 320px viewport. Pairing codes are announced digit by digit and
connection/permission outcomes use stable live regions. The PC settings tests
cover delayed success, rejection and timeout focus recovery, deliberate focus
changes, meaningful current endpoint names and noise-strength dB units. Connected
workflow regressions also exercise reduced-motion expansion, microphone stop
failure/unknown-state recovery, retained keyboard position, non-live spoken media
progress, long-duration timestamp reflow and unmuting from zero volume. They
also cover source-selection rollback, manual/native disconnect during pending
microphone work, ownership revocation during startup (including stop failures),
and device-name editing with 200% text and a constrained keyboard viewport.
Failure-boundary tests cover late microphone starts, initial ownership cleanup,
persistent startup failures, bounded disconnect with verified shutdown/recovery,
confirmed local mute/volume state, inline media errors, blank-name validation,
and rejection of older permission snapshots within a connection.

Run targeted static analysis from `flutter_app/`.

```sh
flutter analyze --no-pub lib/main.dart lib/phone_controls.dart lib/desktop_controls.dart lib/window_view.dart lib/touchpad.dart test
```

These fixture checks are not a screen-reader certification. Verify TalkBack
reading/focus order, spoken feedback, Android display/font scaling, Bluetooth
routes and background notifications on a physical phone before release.

The desktop-control widget/controller suite also checks old-server/read-only
disablement, admin controls, application acknowledgement plus snapshot confirmation
(transport send completion is insufficient), failure rollback, pending-write
exclusion, connected downgrade, stale permission expiry and reconnect reset.

For hardware validation, exercise all four frame sizes (2.5/5/10/20 ms) with PCM
and Opus during playback, then test reconnect, mute/unmute, jitter settings, and
device changes. See REVIEW.md for remaining issues and build limitations.

### Android foreground integration test

Use a physical phone and a paired LAN server. Substitute the device serial
and exact server name. Grant the phone Admin on the desktop for the media
actions. Run from the repository root.

```sh
cd flutter_app
flutter test integration_test/phone_controls_test.dart -d DEVICE_SERIAL --dart-define="TEST_SERVER=SERVER_NAME" --dart-define=SOAK_SECONDS=180 --reporter expanded
```

Allow AudioBridge's microphone/notification/Bluetooth permissions. The Flutter
control test expects the phone to be the first/only receiver so it owns mic
return. Test a secondary phone's disabled mic state and ownership handoff
separately. The Flutter test installer can remove existing app data. If prompted,
compare the six digits and approve only a match. Restore Admin on the desktop
after a fresh pairing. The test never auto-approves a code. It exercises
device-name cancel/blank/save/restore, scan start/stop, discovery, latency details,
ten mic toggles, an injected mic-start failure plus real retry, mute/unmute,
volume endpoints/intermediate values, all mic-source selections, media controls,
metadata refresh when available, disconnect, three saved-key reconnects, and a
three-minute encrypted connection soak with the command above. The test checks
native state for mic, mute, volume and shutdown. Verify media action receipt
on the desktop and physical Bluetooth routing with a connected headset.

Test notification Mic On/Off, Play/Pause, background recording and hardware
volume keys separately on the release APK. After an integration
build, use `flutter build apk --release` **without `--no-pub`** so Flutter
regenerates plugin registration without the debug-only integration-test plugin.
From `flutter_app/`, run `adb install -r build/app/outputs/flutter-apk/app-release.apk`
to preserve data when the signatures match.

### Windows recording endpoint

`audio_endpoint_probe` measures levels without saving audio. Run the first
command with the phone mic enabled and the second with it disabled.

```powershell
./windows/build/security-tests-vs/Release/audio_endpoint_probe.exe "CABLE Output" 5
./windows/build/security-tests-vs/Release/audio_endpoint_probe.exe "CABLE Output" 5 --silence
```

Use `"AudioBridge Microphone"` instead after the native driver is signed and
installed. A passing signal test establishes nonzero PCM delivery. Verify audible
quality and Bluetooth routing separately. The capture probe may report a startup
discontinuity on opening a WASAPI stream. Assess subsequent capture separately.
