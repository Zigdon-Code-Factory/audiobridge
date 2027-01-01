# Release validation — 0.4.1 (2027-01-01)

The [0.4.1 release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1)
keeps Android audio connected on Back, reuses the running task on a
notification tap and adds [four server disconnect messages](RELEASE_NOTES.md#fixed-in-041).
This page records checks performed for each release. For instructions to
repeat them, see the [regression test guide](tests/README.md).

- **Device check.** The Android fix (`9a606b9`) was installed on a Pixel 11
  Pro XL before the version bump. The user confirmed that swiping Back kept
  the session connected. The Flutter regression test also checks that
  **Disconnect** restores normal Back navigation.
- **Build and tag.** The release binaries, including Android build 21, came
  from `dce7ce38d09c49761743077ec89c7158985572be`. The tagged commit
  `5cde24e` added validation records to the README and this file only.
- **Published files.** All 14 GitHub asset digests matched the local files.
  [SHA256SUMS.txt](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/SHA256SUMS.txt)
  covers the other 13 assets, including the documentation ZIP and both
  byte-identical APKs.

| Target | Result |
| --- | --- |
| Windows server/updater | 4 server/DSP/updater suites (`gui_tick_timer`, `updater`, `voice_effects`, `voice_ui`), 10 standalone native CTest suites (including `video_protocol`, `input_protocol`, `peer_control`, `client_connection`), and live GPU `window_stream_test` (55.0 fps, median 5.7 ms, p95 15.6 ms, including video sharing off/on) passed; production updater accepted the packaged ZIP (36 allowed files). |
| Windows desktop UI | 75 visual scenarios plus keyboard, accessibility, routing, PC mic, video sharing toggle, remote control, pairing/permissions and updater workflows passed with 0 axe-core WCAG 2.1 AA violations. Linux parity audit passed (21 webview bindings, 17 orchestration callbacks). |
| Android client | 111 Flutter tests (including Android Back backgrounding regression test) and Android `:app:testReleaseUnitTest` passed. APK package ID (`com.audiobridge.audiobridge`), version 0.4.1/build 21, and exact signing certificate SHA-256 match to 0.4.0 verified. |
| Linux server | Ubuntu 24.04, Debian 12 and Arch CPU and Ubuntu CUDA CI jobs passed (13 native CTest suites each, synthetic audio, GTK server/receiver, and package/SHA-256 checks). The Inworld model and notice are preserved. |
| Linux client | Ubuntu 24.04, Debian 12 and Arch CI jobs passed, including Flutter tests, native video/transport tests and virtual audio; Debian PipeWire fixture passed. |
| macOS server/client | Built the arm64 server and universal client on hosted Intel macOS. Ran `video_protocol_test`, `input_protocol_test` and `h264_encoder_test` in a separate native Intel build. Architecture, bundle version/build and client code-signature checks passed. |
| iOS client | Simulator build and version/build assertions passed; no signed device IPA. |

CI evidence: [Linux servers](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/53109549592),
[Linux clients](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/53109549587),
and [Apple builds](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/53109549578).
All ten jobs passed. The Ubuntu 24.04 CPU server job required a rerun after
a crash during teardown following the WebKit smoke test. The rerun passed.

These checks did not cover physical Bluetooth hardware, subjective audio
quality, GPU inference on NVIDIA hardware or physical Apple-device audio and
video. The macOS downloads are non-notarized.

---

# Release validation — 0.4.0 (2026-12-31)

AudioBridge 0.4.0 adds encrypted window and display video streaming across
Windows, Linux, and macOS servers and Android, iOS, macOS, and Linux clients,
a top-level **Video sharing** toggle in the main server window, and optional
remote mouse and virtual game controller input.

The versioned 0.4.0/build 20 release was rebuilt and checked from commit
`f4209ebc90cda7f845cc444cacc61b29207ac854`.

| Target | Result |
| --- | --- |
| Windows server/updater | 4 server/DSP/updater suites (`gui_tick_timer`, `updater`, `voice_effects`, `voice_ui`), 10 standalone native CTest suites (including `video_protocol`, `input_protocol`, `peer_control`), and live GPU `window_stream_test` (including video sharing toggle off/on denial & resume) passed; production updater accepted the packaged ZIP (36 allowed files). |
| Windows desktop UI | 75 visual scenarios plus keyboard, accessibility, routing, PC mic, video sharing toggle, remote control, pairing/permissions and updater workflows passed with 0 axe-core WCAG 2.1 AA violations. Linux parity audit passed (21 webview bindings, 17 orchestration callbacks). |
| Android client | 110 Flutter tests and Android `:app:testReleaseUnitTest` passed. APK package ID (`com.audiobridge.audiobridge`), version 0.4.0/build 20, and exact signing certificate SHA-256 match to 0.3.3 verified. |
| Linux server | Ubuntu 24.04, Debian 12 and Arch CPU and Ubuntu CUDA CI jobs passed (native CTest suites, synthetic audio, GTK server/receiver, and package checks). The Inworld model and notice are preserved. |
| Linux client | Ubuntu 24.04, Debian 12 and Arch CI jobs passed, including Flutter tests, native video/transport tests and virtual audio; Debian PipeWire fixture passed. |
| macOS server/client | arm64 server (with `video_protocol_test`, `input_protocol_test`, `h264_encoder_test`) and universal client built on hosted Intel macOS; architecture, bundle version/build and client code-signature checks passed. |
| iOS client | Simulator build and version/build assertions passed; no signed device IPA. |

CI evidence: [Linux servers](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/53060365621),
[Linux clients](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/53060365484),
and [Apple builds](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/53060365566).
The final documentation-only commit does not change the tested binaries.
No new physical Bluetooth, audible quality, GPU inference on physical NVIDIA
hardware, physical Apple-device audio/video or notarization validation is claimed.

---

# Release validation — 0.3.3 (2026-12-07)

The permission-refresh patch moves Windows/Linux server periodic work onto the
native GUI event loop while retaining synchronous desktop action confirmation.
The client fails closed on stale permission status and recovers when fresh
snapshots arrive.

- Native timer regression tests passed on Windows and Linux (WSL), including
  continued refresh beyond the client's three-second expiration window without
  webview polling and suppression of reentrant callbacks.
- The patched 0.3.2 engineering build was installed on a physical Pixel 7 Pro
  before the version bump. On December 7 it paired via DTLS, streamed audio,
  enforced Read only, transitioned to Admin, applied PC media play/pause and
  confirmed Antlion PC microphone off/on with the Windows server minimized.
  At 331 seconds minimized the controls remained enabled, and additional
  off/on requests were confirmed by the server. Audio packets continued
  arriving to the intentional disconnect; no audible quality claim is made.
- 55 targeted Flutter desktop-control and mobile-workflow tests passed.

This hardware test used the patch source before the release-version change.
The versioned 0.3.3/build 19 release was rebuilt and checked from commit
`0364e0cf91ad2ab4f176d9d314c39cabfc296b04`.

| Target | Result |
| --- | --- |
| Windows server/updater | 4 server/DSP/updater suites and 8 standalone client/server suites passed; production updater accepted the packaged ZIP (35 allowed files). |
| Windows desktop UI | 72 visual scenarios plus keyboard, routing, PC mic, pairing/permissions and updater workflows passed. |
| Android client | 76 Flutter tests and 8 Android release unit tests passed. APK package ID, version 0.3.3/build 19 and certificate match to the digest-verified 0.3.2 APK checked. |
| Linux server | Ubuntu 24.04, Debian 12 and Arch CPU and Ubuntu CUDA CI jobs passed (9 native suites each, including timer, synthetic audio, GTK server/receiver and package checks). The Inworld model and notice are preserved. |
| Linux client | Ubuntu 24.04, Debian 12 and Arch CI jobs passed, including Flutter/native tests and virtual audio; Debian PipeWire fixture passed. |
| macOS server/client | arm64 server and universal client built on hosted Intel macOS; architecture, bundle version/build and client code-signature checks passed. |
| iOS client | Simulator build and version/build assertions passed; no signed device IPA. |

CI evidence: [Linux servers](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47973897194),
[Linux clients](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47973897290),
and [Apple builds](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47973897180).
The final documentation-only commit does not change the tested binaries.
No new physical Bluetooth, audible quality, GPU inference on physical NVIDIA
hardware, Apple-device audio or notarization validation is claimed.

---

# Release validation — 0.3.2 (2026-12-07)

0.3.2 is a documentation/version and release-build refresh of 0.3.1, not an
audio or protocol feature change. Android build 18 retains the existing app
identifier and signing certificate. The release binaries were rebuilt from
the versioned source; validation results below are fresh for this release.

| Target | Result |
| --- | --- |
| Windows server/updater | Release build, 3 server/DSP/updater suites and 8 standalone client/server suites passed; packaged ZIP accepted by `updater_test`. |
| Windows desktop UI | 72 visual scenarios plus keyboard, accessibility, routing, PC mic, pairing/permissions and updater workflows passed. |
| Android client | 75 Flutter tests, 8 Android release unit tests, release build, APK package/version check and exact 0.3.1 signing-certificate match passed. |
| Linux server: Ubuntu 24.04, Debian 12, Arch CPU; Ubuntu 24.04 CUDA | 4 CI jobs passed (8 native suites each, synthetic audio/GUI routing and packaged bundle verification). CUDA build tested without usable GPU. |
| Linux client: Ubuntu 24.04, Debian 12, Arch | 3 CI jobs passed (Flutter, native transport, virtual audio and distro bundles); Debian PipeWire fixture passed. |
| macOS server/client | Hosted Intel macOS runner built an arm64 server and universal client with arm64 support. Archive/architecture, app version/build and client code signature verified; no Apple Silicon runtime hardware test. |
| iOS client | iOS simulator debug build and bundle version/build assertions passed; no signed physical-device IPA. |

CI evidence: [Linux servers](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47854321742),
[Linux clients](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47854322087),
and [Apple build jobs](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47860223384).
The unchanged Inworld model and accompanying notice were recovered from the
checksum-pinned prior release for the Linux packages. All app packages are
versioned 0.3.2; normal stable release asset names and compatibility APK alias
are retained. Documentation-only additions to the final release commit do not
change the compiled application code.

No new physical Bluetooth, Wi-Fi soak, live virtual-driver, real Linux GPU,
macOS/iOS audio hardware or notarization checks are claimed.

---

# Baseline release validation — 0.3.1 (2026-12-04)

This is a historical engineering record. The prior release is 0.3.1 at
tag `v0.3.1` (merge commit `c60e5a4`); see the [published release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.3.1)
for associated downloads and validation claims. The updated implementation
adds the native iOS and macOS clients, fixes the macOS server build and
CoreAudio capture/render conversion, and standardizes Client/Server names.
Android is build 17.

- The Android/iOS/macOS native backends share the C++ client connection,
  jitter-buffer/playback and microphone encoder. Review changes addressed
  late connection events and Android JNI activity lifetime, AUHAL hardware
  sample-rate conversion and callback remainders, and iOS route/interruption
  recovery. The new `client_audio_test` and `client_connection_test` cover
  the common engine without requiring a physical phone.
- The release reports an independent review without P0/P1/P2 findings and
  passing Windows client/server tests, Android release compilation/unit tests,
  Flutter tests, macOS server/client builds, iOS simulator build and all six
  Linux CI jobs. This is published release evidence, not a rerun here.
- Linux 0.3.0 introduced the current server and receiver across Ubuntu 24.04,
  Debian 12 and Arch. The original synthetic-audio and loopback results are in
  [Linux parity](linux/PARITY.md) and [Linux receiver validation](flutter_app/linux/README.md#initial-port-validation-2026-12-01-x86-64).
  A CUDA build was tested without a usable GPU; accelerated inference and
  physical Bluetooth/Wi-Fi/latency quality still need real-hardware tests.
- The macOS server still has a smaller feature set than Windows/Linux
  (fixed 10 ms Opus, default input capture, no shared DSP/admin interface or
  updater). Apple Silicon artifacts are non-notarized; no device-signed iOS
  IPA or physical iPhone installation/audio validation was reported.
- No new signed/live Windows virtual-driver endpoint validation was reported.
  Treat the October Windows/Pixel results below as observations of those
  builds, not proof of every current hardware configuration.

For current regression commands, see [tests/README.md](tests/README.md).

---

# Volume and multi-phone streaming — 2026-10-30

- Fixed double volume attenuation: AAudio already applies Android system media volume, including exclusive MMAP playback. The app now applies only its independent slider gain. This corrects the earlier assumption behind applying both gains in the callback; see [AOSP AudioStreamInternalPlay::doSetVolume](https://android.googlesource.com/platform/frameworks/av/+/master/media/libaaudio/src/client/AudioStreamInternalPlay.cpp). The user confirmed that the installed fix is loud enough. The final phone screen showed app volume 59%.
- Replaced the single-client transport with a shared, bounded eight-client state machine used by Windows, Linux and macOS. Each receiver has independent DTLS, sequence numbers, pause and timeout state. Pairing does not block existing playback. PCM batches are split into packets of at most 240 stereo frames to keep datagrams below the LAN MTU. This supersedes the busy-only behavior documented below.
- Desktop and phone UIs show receiver count. The first connected phone owns microphone return; secondary phones show “Mic on first phone” and stop recording. Eligibility passes to the next oldest connection after disconnect, with decoder reset. Verified this on the Pixel as the second receiver and after handoff. The connected screen scrolls so Disconnect remains accessible above the Android gesture bar.
- Validation: all five native CTest suites and three Flutter widget tests passed. The new production-server test covers eight concurrent DTLS clients, exact PCM at all frame sizes, Opus/metadata delivery, sequence continuity, pause isolation, slot limits, pending approval, wrong-key isolation, mic ownership and individual disconnect/revocation/expiry. Windows and Android release builds passed; the Linux networking source passed an NDK/POSIX syntax check. Full Linux/macOS builds and runtime tests were not performed. Flutter analysis has no errors; existing warning/info diagnostics remain.
- Hardware and LAN soak: Pixel logs from 12:07:38–12:11:23 show more than three minutes of nonzero output with unchanged startup underrun counters, zero missed packets, decode errors and device xruns. Two independent encrypted test receivers ran alongside the Pixel: 240 seconds / 96,001 packets and 200 seconds / 80,001 packets, both with zero sequence gaps. A separate 90-second receiver run passed with 36,001 packets and zero gaps while testing microphone ownership. These receivers were software probes, not additional physical phones; their results do not establish audible quality or synchronized playback on multiple phones. Temporary test pairings were revoked.
- Release APK 1.0.3+4 is installed on the Pixel and served by the existing LAN download. The final UI-only rebuild was followed by saved-key reconnect, mute/volume/mic controls and layout inspection. The earlier full phone-control integration suite was not rerun in its entirety for this change. Local evidence is in the ignored `windows/build/pixel-multistream.log` and `pixel-multistream-final.png`. The unsigned native microphone-driver prototype is unchanged; hardware microphone return still uses VB-CABLE.

# PC-to-phone audio investigation — 2026-10-30

- Reproduced a timeout on the plugged-in Pixel while the desktop was already streaming an authenticated session to another LAN device. The single-client server silently discarded the Pixel's connect request. Windows, Linux and macOS now return an explicit busy response without replacing the active session. A production-server regression test and a request to the running desktop verify the response and preserve the connected client.
- The Pixel's system media volume was 1/25 while its independent app slider showed 100%. Restarted the occupied desktop session, compared a fresh pairing code, reconnected the Pixel and raised system media volume. DTLS delivered nonzero decoded audio, and the user confirmed audible PC-to-phone playback. Encryption remains mandatory; no downgrade or cryptographic change was needed.
- Android callback diagnostics now report the peak of the actual samples passed to Oboe after app/system gain, alongside decoded peak and both gains. This distinguishes successful decryption from output attenuated to silence. The updated release APK was installed preserving pairing; the rebuilt Windows app was deployed. A live second-client request returned the busy message while Pixel playback continued.
- Native regression validation: an initial UDP server test timed out, then its direct rerun and all four suites repeated five times passed. Full Windows and Android release builds passed. Linux/macOS changes are equivalent source edits; those platforms were not built here.
- Release hardware observation: 11:18:27–11:23:21 (almost five minutes), PCM 2.5 ms / 40 ms jitter target. Every periodic callback reported nonzero post-gain output, with no disconnects or DTLS/decode errors. The stream received 118,000 packets. This was not a glitch-free run: a transient delivery outage lost 160 packets, output underruns rose from 18 to 226 (mostly during that outage), and device xruns reached 8. Playback recovered and remained audible; these findings do not establish flawless Wi-Fi/audio scheduling. Evidence is in the ignored local `windows/build/pixel-audio-fix.log`. Installed-APK SHA-256 matched the release artifact, and the existing LAN download serves that artifact.

# Phone-control and native microphone validation — 2026-10-30

- Implemented a separate Windows 11 x64 capture driver, app-lifetime software-device service, bounded PCM transport, app routing, and signature-verifying installer. The driver, service, and Windows app build; WDK InfVerif and Inf2Cat pass. **The kernel driver remains unsigned and was not loaded. VB-CABLE was used for physical phone-mic tests.** See `windows/driver/MICROPHONE.md` for the remaining kernel/endpoint validation.
- Added a real-device Flutter integration suite. On the connected Pixel 7 Pro, it passed name cancel/blank/save/restore, scan start/stop, discovery/connect, latency details, ten mic toggles, injected mic-start failure/retry, mute/unmute, volume 25/75/0/100%, Phone/Bluetooth/Auto controls, media controls/refresh, three saved-key reconnects, and a 180-second DTLS connectivity soak. Native recording/mute/volume/playback states were asserted. Desktop logs confirm successful SMTC Previous, Next, and Play/Pause actions. All eight PCM/Opus × 2.5/5/10/20 ms settings were delivered to the phone during streaming.
- Fixed findings from control/lifecycle testing: play/pause icons and notification actions now follow reported media state; a failed microphone start no longer reports Mic On; microphone operations are serialized at the UI; reconnect reapplies the UI's volume/mute; late scan/connect completions are ignored after cancellation/disposal; teardown continues when an individual native cleanup call fails. Android decoder lifecycle is synchronized with packet feeding, and obsolete device-error callbacks cannot restart a stopped/replaced player or recorder. The real-time playback callback does not acquire the lifecycle mutex.
- Release APK built and installed. Notification mic-off produced exact zero PCM at the PC recording endpoint; mic-on restored a nonzero signal. Notification Play/Pause labels tracked the desktop state, Stop removed the notification and disconnected, tap-to-open returned to the app, recording continued on the home screen, and hardware volume moved 1 → 0 → 1. The endpoint probe collects only counts/peak/RMS, never audio recordings.
- Release streaming passed a separate three-minute steady observation with the mic enabled: 04:17:04.580–04:20:04.582, PCM 2.5 ms / 40 ms jitter target. Received packets increased from 2,352 to 74,352; jitter/output underrun counters stayed at their startup values of 3/36, with zero missed packets, decode errors, or device xruns. Continued observation later recorded a brief underrun around 04:22:16 (counters 6/40), without packet loss or disconnect. The clean interval meets the requested three-minute check; it does not establish glitch-free operation under all Wi-Fi scheduling conditions.
- Regression validation: four native CTest suites and three Flutter widget tests passed; a 180-second / 9,000-packet microphone IPC soak passed with the production session handler and a fake driver. Flutter analysis has no errors; existing unused-field/deprecation diagnostics remain. The device test installer required fresh app permissions/pairing, and a first test attempt's slider tap was corrected to stay inside the widget's hit area.
- Limits: no subjective listening verification, no physical Bluetooth headset routing test, no live unsigned microphone-driver test, and no full Linux/macOS runtime test. The debug control run encountered buffering underruns during startup/format transitions; its 180-second result certifies connection continuity, not glitch-free sound. Local diagnostic logs are in `windows/build/pixel-control-debug.log` and `windows/build/pixel-controls-release.log`.

# Security transport update — 2026-10-29

- Implemented X25519 pairing with a committed client public key, HKDF-SHA-256, a six-digit code comparison on both devices, and mutual DTLS PSK authentication. Old unversioned PSKs require pairing again. No PSK is transmitted over UDP.
- Every application packet uses DTLS 1.2 AES-128-GCM with replay protection. Removed legacy plaintext audio/control/disconnect paths and all encryption fallback branches from Windows, Linux, macOS and Android. A plaintext connection request cannot evict an authenticated client.
- Microphone audio is queued off the Oboe callback and sent through the same authenticated connection. Connection cancellation is serialized with setup/teardown. Fixed the nonblocking handshake pump, cookie exchange, datagram queue, Windows socket-handle width, and the encrypted READY barrier before streaming.
- Builds: Windows release executable and Android release APK succeeded. Installed both on the desktop and connected Pixel 7 Pro. Linux networking source passed an Android NDK/POSIX syntax check; full Linux and macOS builds/runtime tests were not available.
- Regression tests: 3 native suites (playback, cryptographic transport, production server integration) and 3 Flutter tests passed. Security tests include tampering, duplicate and previous-session replay, wrong keys/identities, approval/denial, saved-key reconnect, mic/metadata delivery, and rejection of raw controls and disconnects.
- Hardware: compared matching codes, paired successfully, exercised encrypted play control and metadata, and reconnected using the saved key without another approval. The final app streamed 2.5 ms stereo PCM with its microphone enabled. The original 10 ms buffer underrun on Wi-Fi bursts; 20/30 ms also had brief underruns. Saved a 40 ms jitter target. From phone log time 23:16:20 through 23:19:55 (over 3 minutes), received packets rose from 138,000 to 224,000, missing packets and decode errors stayed zero, and underrun counters stayed unchanged (jitter: 8, output: 9). There were no disconnects or device xruns in this interval. Listening quality was not verified because the user could not listen during the test. This is a successful observation window, not a guarantee about future Wi-Fi conditions.
- Evidence: local build log at `windows/build/pixel-security-soak-40ms.log`. The prior executable backup is `windows/build/secure-release/audiobridge-previous.exe`. Protocol details are in `SPEC.md`.

The historical review below predates these changes. Its mic-encryption, Android decoder-lifecycle, and per-packet DTLS logging findings are resolved; sequence increments are now atomic across server platforms. The 0.3.1 CoreAudio capture code also now accumulates converted frames across callbacks (the old macOS remainder-loss finding). Historical Windows capture allocation/copy performance was not remeasured in this documentation update. The line references below refer to the original review's source, not current line numbers.

---

# Logic review — 2026-09-07

## Implemented

- Android decodes up to 960 stereo frames (20 ms), records the decoded length, and consumes PCM through a callback-owned cursor. Two 5 ms packets can fill a 10 ms callback; a 20 ms packet survives across callbacks. Mixed packet sizes work while settings change.
- Windows frame-size updates use a validated atomic value, loaded once per capture batch.
- Jitter targets round up to whole packets and support 150 ms at all supported durations (20 ms packets round to 160 ms).
- Flutter disposal now stops discovery before disposing its animation and clears the native event handler. The new smoke test exposed the previous cleanup failure.

## Findings recorded on 2026-09-07

These findings describe the original review. See the [later transport and
lifecycle updates](#security-transport-update--2026-10-29) for their status.

1. **P1 — Microphone bypasses encryption and is dropped by the Windows server in DTLS mode.** `flutter_app/android/app/src/main/cpp/native_audio.cpp:665` sends microphone packets directly through the recorder's UDP socket. `windows/src/network.cpp:510` only processes plaintext binary packets when DTLS is inactive. Route mic packets through the connection manager's encrypted send path; queue them off the audio callback to avoid network blocking.
2. **P1 — Android decoder has concurrent owners.** `native_audio.cpp:291` decodes network packets while `native_audio.cpp:409` invokes concealment on the same decoder from the playback callback. Stop/restart also destroys that decoder. Give decoding and concealment one thread owner and synchronize lifecycle changes. A mutex in the real-time callback alone would introduce blocking and would not repair packet ordering.
3. **P1 — macOS drops capture remainders.** `mac/src/audio_capture.cpp:154` only emits complete 480-frame chunks from each CoreAudio callback. A 256-frame callback emits nothing; a 512-frame callback loses 32 frames. Preserve remainders across callbacks, as on Windows.
4. **P2 — Packet sequence generation still races.** `windows/src/network.cpp:617` increments a plain sequence counter before the send lock. Audio, GUI settings, media, and network responses can call header generation concurrently. Allocate sequence values atomically or serialize packet construction; synchronize resets as well. Linux/macOS copies use the same plain counter pattern.
5. **P2 — Logging performs per-packet I/O in the streaming path.** `common/dtls_session.cpp:320`, `:351`, and `:372` log successful sends/receives; `windows/src/main.cpp:151` makes stdout unbuffered. At 5 ms this adds hundreds of synchronous log writes per second. Keep errors and periodic aggregate counters; gate packet tracing behind an opt-in debug setting.
6. **P2 — Windows capture does avoidable allocation/copy work.** `windows/src/audio_capture.cpp:442` allocates a vector for every audio packet, after individual deque pushes/pops. Reuse storage and batch copies, then measure capture-thread time and underruns before/after.

The source review covered the audio, network/DTLS, application lifecycle, UI bindings, Android service, and serving/build/test code across the platform implementations. These are static findings, not hardware reproductions or an exhaustive certification. Generated platform scaffolding, fetched dependencies, and release binaries were not audited as application logic.

## Validation

- Native playback regression executable: passed 20 combinations covering 5/10/20 ms packets, mixed packet durations, callback sizes 192/240/480/512/960, exact sample ordering, guard samples, and cursor reset/empty behavior.
- Flutter tests: 2 passed (startup/native cleanup and history serialization). Replaced the stale template test referencing nonexistent MyApp.
- Android arm64 release native library: built successfully using the existing SDK/CMake cache.
- Windows audio_capture.cpp: compiled successfully with MSVC and the Windows SDK.
- Full Windows CMake build: blocked by the installed Visual Studio instance not being registered with its installer. No full executable link verified.
- Flutter analysis: 70 existing warning/info diagnostics, chiefly unused fields/helpers and deprecated withOpacity calls; no analyzer errors reported.
- No physical-device listening, timing, packet-loss, Bluetooth, Linux, or macOS runtime tests were performed. Native PCM tests do not exercise Opus, Oboe scheduling, or networking.
