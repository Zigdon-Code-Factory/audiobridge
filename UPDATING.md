# Updates and release versions

**[AudioBridge 0.4.1](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1)**
ships Android build 21. Update each device separately. The Android update
keeps the session active when you press Back. The server update adds
[disconnect diagnostics](RELEASE_NOTES.md#fixed-in-041). Window viewing
and remote input require 0.4.0 or later on both ends.

Finish any calls or streams before updating. Updating a server interrupts
all its clients. An upgrade keeps existing Admin grants. **Video sharing**
defaults to on where supported, so [review access](SERVER_GETTING_STARTED.md#share-a-window-or-display)
before reconnecting trusted devices from an older installation.

## Using the update buttons

Open **App updates**, choose **Check for updates**, then **Update now**
when a newer release is available.

- **Android client** — Use the top bar and confirm **Install update**. The app
  verifies the APK and stops audio before installation. Android may ask for
  **Allow from this source** or an installation confirmation. An eligible
  self-update on Android 12 or later can finish without a second prompt.
  Version 0.3.0 can use the identical `AudioBridge-Android.apk` release asset.
- **Windows server 0.3.1 and later** — Use the button at the bottom of the
  window. Keep `audiobridge-updater.exe` next to `audiobridge-server.exe`
  in a folder you can write to. The updater verifies the full ZIP, closes
  the server, replaces runtime files and restarts it. It leaves drivers,
  VB-CABLE and Windows defaults alone.
- **Linux server** — Official portable CPU bundles from 0.3.0 support updates
  in place. Keep the hidden `.audiobridge-portable` marker, own the bundle
  directory and make sure its parent is writable. The updater selects the
  archive for the installed distribution and keeps the previous bundle.

Use the manual steps below if your installation lacks an update button or
the updater cannot find a matching bundle.

## Manual downloads and data retention

Download from the [official release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1)
and [verify the SHA-256](GETTING_STARTED.md#verify-a-downloaded-file). Close
the app, back up settings and pairings, then install the complete package.
Pairing files contain credentials. Keep them and their backups private.

| App | Current asset / source | Persistent data |
| --- | --- | --- |
| Windows server | `AudioBridge-Server-Windows-x64.zip` | `audiobridge_settings.txt`, `approved_peers.txt` next to executable |
| Android client | `AudioBridge-Client-Android.apk` | Install over the existing app with the same signing identity |
| Linux server | `audiobridge-server-{arch,debian-12,ubuntu-24.04}-x64.tar.gz` | XDG data `audiobridge-server/` |
| Linux CUDA server | `audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz` | Same server XDG data (manual updates only) |
| Linux client | `audiobridge-client-{arch,debian-12,ubuntu-24.04}-x64.tar.gz` | XDG data `audiobridge-client/` |
| macOS server | `AudioBridge-Server-macOS-arm64.tar.gz` | `audiobridge_settings.ini` and `approved_peers.txt` next to executable |
| macOS client | `AudioBridge-Client-macOS-arm64.zip` | App sandbox/Application Support `AudioBridge` |
| iOS client | [Signed local build](flutter_app/ios/README.md) | App sandbox/Application Support `AudioBridge` |

- **Windows 0.3.0 or earlier** needs one manual upgrade because 0.3.1 changed
  both the executable and archive names. Extract the full ZIP over the
  existing folder. Launch `audiobridge-server.exe`, update shortcuts and
  confirm settings and pairings before retiring the old `audiobridge.exe`.
- **Linux clients and CUDA or custom servers** need manual upgrades. Extract
  each archive into a separate directory because both use a top-level
  `bundle/` folder. Use the package manager for package-managed installs.
  XDG data defaults to `$HOME/.local/share`.
- **macOS** users can replace the server executable or the client app bundle
  with the Apple Silicon download. Keep the server files listed above.
  **iPhone and iPad** users must [rebuild with Xcode](flutter_app/ios/README.md)
  using the same bundle ID and signing team. No signed IPA is published.

## Verification and recovery

Updates use the latest stable release from `Zigdon-Code-Factory/audiobridge`.
All three updaters check the initial GitHub asset URL, file name, size and
SHA-256 digest. Windows and Android restrict HTTPS redirects to approved
GitHub hosts. Linux follows up to four HTTPS redirects and checks the digest
before extracting the archive.
The digest confirms that the download matches GitHub's metadata. It cannot
protect against a compromised publishing account.

Starting with 0.3.1 the Android updater selects `AudioBridge-Client-Android.apk`
and the Windows updater selects `AudioBridge-Server-Windows-x64.zip`. Older
Android updaters select the compatibility filename until upgraded.

Android additionally checks package name, a strictly increasing Android build
number, matching release version and the installed APK's signing identity.
Downloaded APKs are held in private cache and streamed into the owned system
installation session. Callback intents target a non-exported receiver and must
match both the active session ID and a private per-session identity. Session
receipts survive process/activity replacement. Completion is announced only after
the installed build is verified. System confirmation intents must resolve to a
system application before they can be opened, and are opened only while
AudioBridge is in the foreground. An interrupted or rejected update does not
replace the installed app.
Denial of install permission is recoverable through **Continue installation**.
Active installations can be canceled from the update dialog. Android remains
responsible for deciding whether additional approval is required.

Windows validates ZIP paths, file allowlists, duplicate entries, required runtime
files and unpacked-size limits. The helper verifies the download again, confirms
the original process identity and waits for it to exit. It backs up runtime files
and rolls back on copy failure. Pairings, settings, logs and drivers are outside
the replacement allowlist. A failed helper shows an error. Its transaction folder
under `%TEMP%\AudioBridge-Update-*` contains `update-error.txt` and any backup.
If rollback is incomplete, restore that backup before reopening AudioBridge.
Downloaded transactions are retained for diagnosis. They can be deleted after
closing AudioBridge and confirming the update succeeded.

On Linux, the portable updater verifies the archive and its contents before
swapping directories. If it cannot launch the replacement, it attempts to
restore the old bundle. Look beside the installation for
`.audiobridge-backup-*`. Settings and pairings stay in the XDG data directory.

## Versioning and signing

The public release is **0.4.1**. [Early test builds](releases/v1.0.1/RELEASE_NOTES.md)
used `1.0.x` display names. Android 0.4.1 has `versionCode` **21**, up
from 20 in 0.4.0.
Increase both the semantic version and Android build number for each release.

This sideload release retains the existing Android debug signing identity for
upgrade compatibility. A new signing key or Play Store release needs a
signing and data migration plan. Keep keys outside this repository.
Windows artifacts are unsigned and
an initial download may trigger SmartScreen. Mac releases are non-notarized.
Device-signed iOS distribution requires Apple provisioning.

## Publishing

1. Update both version macros in `common/app_version.h` (also used by
   `windows/src/version.rc`), the three server `CMakeLists.txt` files and
   `flutter_app/pubspec.yaml` including the build number. Update the version
   and output defaults in `windows/package-release.ps1`. Check the visible
   versions in `windows/src/gui_html.h` (shared with Linux), `mac/src/gui_html.h`,
   `flutter_app/lib/main.dart` and `flutter_app/lib/app_updates.dart`. Refresh
   the release notes and versioned download links.
2. Build the Windows app and updater together and the Android release APK.
   Build the Linux server and receiver on each supported distro with the
   current source and version. See the [Linux server](linux/README.md) and
   [Linux client](flutter_app/linux/README.md) guides.
   Build the [macOS server](mac/README.md) and [client](flutter_app/macos/README.md)
   on a Mac, and compile the [iOS simulator client](flutter_app/ios/README.md).
   On Windows, use a short checkout/build path for Android's native
   dependencies. Run `flutter build apk --release` in `flutter_app/` with
   normal package resolution so Flutter excludes development plugin
   registrations from the release APK.
3. Run the [host/UI/native regression suites](tests/README.md), including
   `updater_test`, `client_audio_test` and `client_connection_test`, Android
   unit tests and the Linux client/server CI matrices.
   Push the tested commit to a `release/v*` branch to build the distro-specific
   Linux CPU/CUDA archives and native Apple targets. The Apple workflow uses
   an Intel Mac to cross-build the arm64 server, check that the Mac client
   includes arm64 and compile the iOS simulator app. Check all jobs and collect
   artifacts before publishing. Check the Linux server SHA-256 sidecars and
   verify that the Android APK's package ID and signing certificate match
   the previous public release.
4. To reproduce the Windows release with Inworld Realtime, prepare
   `voice-models/inworld_realtime_fp16.onnx` and
   `voice-models/licenses/inworld-voice-isolator.txt` beside the release
   executables. Restore both from a verified build or run
   `windows/export_inworld_model.py` with the model output path. The
   exporter needs `torch`, `safetensors` and `onnx` and writes the notice
   alongside the model in `licenses/`. The normal build skips this export.
5. Run `windows/package-release.ps1` from the repository root with a fresh
   `-OutputDirectory`. Set `-BuildDirectory` to the directory containing the
   release executables and `-DependencyDirectory` to the CMake `_deps` folder
   containing the dependency licenses. Validate the Windows ZIP with
   `updater_test.exe <zip-path>`. Check separately for the Inworld model
   and `licenses/voice-models/inworld-voice-isolator.txt` inside the ZIP.
   The script also creates a local `AudioBridge-<version>-All.zip` with
   Windows and Android files only.
6. Stage the public files separately. Include `AudioBridge-Client-Android.apk`,
   the identical `AudioBridge-Android.apk` compatibility copy,
   `AudioBridge-Server-Windows-x64.zip` and the archives produced by CI.
   Use `audiobridge-server-{arch,debian-12,ubuntu-24.04}-x64.tar.gz` for
   CPU bundles and `audiobridge-client-{arch,debian-12,ubuntu-24.04}-x64.tar.gz`
   for receivers. The NVIDIA bundle is `audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz`.
   Use the unmodified Apple workflow archives `AudioBridge-Client-macOS-arm64.zip`
   and `AudioBridge-Server-macOS-arm64.tar.gz`. The server archive includes
   the README and Opus, mbedTLS and webview licenses.
7. Record the build commit and validation in [REVIEW.md](REVIEW.md).
   Create `AudioBridge-Documentation-v<version>.zip` with the Markdown guides
   and `docs/images/`, preserving relative paths. Point links to source files
   outside the ZIP at the tagged GitHub revision. Check that the README images
   and links work after extraction. Rebuild `SHA256SUMS.txt` from the public
   assets only, excluding the manifest itself and the local convenience ZIP.
   For 0.4.1, the manifest has 13 entries and the release has 14 files.
8. Tag the tested revision and upload to a draft release. Verify every
   GitHub asset's `sha256:` digest against the local files before publishing
   as the latest stable release.
9. For the live Android upgrade test, an internal bootstrap can be built from the
   new source using the previous version/build number. Keep that APK out of the
   public release. Upgrade from it to the final published APK through
   **App updates** to exercise the Android session installer.

Tests cover fixtures and isolated file transactions. They do not establish
TalkBack/Switch Access conformance, hardware audio quality, all Windows antivirus
behaviors, or every OEM's Android installer behavior.
