# Updates and release versions

Current release: **0.3.2 / Android build 18**.
See [downloads and setup](README.md) and the
[official GitHub release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.3.2).

## Using the update buttons

- **Android:** use **App updates** in the top bar, then **Check for updates** and
  **Update now**. The app downloads and verifies the APK, confirms audio shutdown,
  then streams it into an owned Android PackageInstaller session. On Android 12+
  it requests eligible self-updates without another approval prompt. Android may
  require **Allow from this source** or a system installation confirmation.
  Canceling keeps the installed
  version. No silent installation, uninstall, or pairing reset is performed.
- **Windows:** use **App updates** at the bottom of the window. **Update now**
  confirms the audio interruption, downloads the complete runtime, verifies it,
  closes AudioBridge Server normally, replaces runtime files, and restarts it. Keep
  `audiobridge-updater.exe` next to `audiobridge-server.exe`; install the entire ZIP,
  not just the main executable. Use a user-writable application folder.
- **Linux server:** use **App updates** in a user-owned portable CPU bundle.
  The matching distro archive is verified, staged and swapped while XDG
  settings and pairings remain separate. GPU/custom installs, package-managed
  installations and the Linux Flutter receiver must be upgraded manually.
- **macOS server/client:** manually replace the executable or app bundle using
  the matching Apple Silicon download. Preserve the server's adjacent pairing
  file and client's Application Support data. No macOS in-app updater is implemented.
- **iOS/iPadOS:** build and reinstall with the same bundle ID and signing team;
  no published IPA or in-app updater is available. See [iOS build guide](flutter_app/ios/README.md).
- **Upgrading Windows from 0.3.0 or earlier** requires one manual installation because 0.3.1 renamed the executable and release archive (`audiobridge-server.exe`, `AudioBridge-Server-Windows-x64.zip`). Close the app, back up settings and pairings, extract the full Windows ZIP over your existing folder, launch `audiobridge-server.exe`, and update pinned shortcuts. Remove the obsolete `audiobridge.exe` after confirming the upgrade. Future releases from 0.3.1 onward can use **App updates** as usual.
- **Android 0.3.0** can upgrade to 0.3.2 via **App updates** because the release publishes a compatibility `AudioBridge-Android.apk` alongside `AudioBridge-Client-Android.apk`.
- **Linux server 0.3.0** portable CPU bundles already use `audiobridge-server` and can upgrade to 0.3.2 using **App updates**.
- Older versions without update buttons need one manual installation of a current release.
  Update the phone and PC separately. The updater never installs or changes a
  microphone driver, VB-CABLE, Windows defaults, or another device's permissions.

## Manual downloads and data retention

| App | Current asset / source | Persistent data |
| --- | --- | --- |
| Windows server | `AudioBridge-Server-Windows-x64.zip` | `audiobridge_settings.txt`, `approved_peers.txt` next to executable |
| Android client | `AudioBridge-Client-Android.apk` | Existing application container; install over same signing identity |
| Linux server | `audiobridge-server-{arch,debian-12,ubuntu-24.04}-x64.tar.gz` | XDG data `audiobridge-server/` |
| Linux CUDA server | `audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz` | Same server XDG data (manual updates only) |
| Linux client | `audiobridge-client-{arch,debian-12,ubuntu-24.04}-x64.tar.gz` | XDG data `audiobridge-client/` |
| macOS server | `AudioBridge-Server-macOS-arm64.tar.gz` | `approved_peers.txt` next to executable |
| macOS client | `AudioBridge-Client-macOS-arm64.zip` | App sandbox/Application Support `AudioBridge` |
| iOS client | [Signed local build](flutter_app/ios/README.md) | App sandbox/Application Support `AudioBridge` |

Close the app before replacing it and keep the complete bundle together. XDG
data defaults to `$HOME/.local/share`. Keep backups private: pairing files
contain credentials. For manual installs, compare the downloaded SHA-256 with
the release's `SHA256SUMS.txt`. Apple Silicon downloads are not notarized;
no Intel Mac artifact or iOS IPA is currently published.

## Verification and recovery

Updates use the latest stable, non-draft release from the fixed public repository
`Zigdon-Code-Factory/audiobridge`. Only HTTPS and GitHub's download hosts are
accepted. Asset names, bounded size and GitHub's SHA-256 asset digest are checked.
The digest protects integrity relative to GitHub release metadata; it is not an
independent publisher signature or protection against a compromised GitHub account.

Starting with 0.3.1 the Android updater selects `AudioBridge-Client-Android.apk`
and the Windows updater selects `AudioBridge-Server-Windows-x64.zip`. Older
Android updaters select the compatibility filename until upgraded.

Android additionally checks package name, a strictly increasing Android build
number, matching release version and the installed APK's signing identity.
Downloaded APKs are held in private cache and streamed into the owned system
installation session. Callback intents target a non-exported receiver and must
match both the active session ID and a private per-session identity. Session
receipts survive process/activity replacement; completion is announced only after
the installed build is verified. System confirmation intents must resolve to a
system application before they can be opened, and are opened only while
AudioBridge is in the foreground. An interrupted or rejected update does not
replace the installed app.
Denial of install permission is recoverable through **Continue installation**.
Active installations can be canceled from the update dialog. Android remains
authoritative about whether additional approval is required; no root, Shizuku or
system permission bypass is used.

Windows validates ZIP paths, file allowlists, duplicate entries, required runtime
files and unpacked-size limits. The helper verifies the download again, confirms
the original process identity and waits for it to exit. It backs up runtime files
and rolls back on copy failure. Pairings, settings, logs and drivers are outside
the replacement allowlist. A failed helper shows an error; its transaction folder
under `%TEMP%\AudioBridge-Update-*` contains `update-error.txt` and any backup.
If rollback is incomplete, restore that backup before reopening AudioBridge.
Downloaded transactions are retained for diagnosis; they can be deleted after
closing AudioBridge and confirming the update succeeded.

## Versioning and signing

The public release is **0.3.2**, following the 0.2.0 overhaul. Intermediate local
builds used `1.0.x` display names. Android 0.3.2 has
`versionCode` **18**, higher than the previous build 17, so changing the display
version does not require uninstalling or clearing app data. Future releases must
increase both the semantic version and Android build number.

This sideload release retains the existing Android debug signing identity for
upgrade compatibility. It is not a production-key migration or Play Store
release. Do not replace that identity without an explicit signing/data-migration
plan. No signing keys belong in this repository. Windows artifacts are unsigned;
an initial manual download may trigger SmartScreen.
Apple releases are non-notarized; device-signed iOS distribution
would require its own Apple provisioning and release process.

## Publishing

1. Update `common/app_version.h`, `windows/CMakeLists.txt`, `linux/CMakeLists.txt`,
   `mac/CMakeLists.txt`, Windows `src/version.rc` and `flutter_app/pubspec.yaml`;
   check all visible UI/package versions and increment the Android build number.
2. Build the Windows app and updater together and the Android release APK.
   Build the Linux server and receiver on each supported distro with the
   current source and version (see their README files).
   Build the [macOS server](mac/README.md) and [client](flutter_app/macos/README.md)
   on a Mac, and compile the [iOS simulator client](flutter_app/ios/README.md).
   On Windows, use a short checkout/build path for Android's native
   dependencies. Run `flutter build apk --release` with normal pub/tooling
   generation (not `--no-pub` after a test run), so Flutter excludes development
   plugin registrations from the release APK.
3. Run the [host/UI/native regression suites](tests/README.md), including
   `updater_test`, `client_audio_test` and `client_connection_test`, Android
   unit tests and the Linux client/server CI matrices.
   The release branch workflows (`release/v*`) also build the distro-specific
   Linux CPU/CUDA archives and native Apple targets. The Apple workflow uses
   an Intel macOS host to cross-build the arm64 server, compile/verify the
   universal client, and build the iOS simulator. Check all jobs and collect
   artifacts before publishing; no device-signed iOS IPA is generated.
4. Run `windows/package-release.ps1` with a fresh output directory. It bundles
   only explicit runtime files, Microsoft runtime DLLs, notices and documentation;
   it never includes pairings or settings.
5. Validate the ZIP with `updater_test.exe <zip-path>`, tag the tested commit, then
   create a GitHub release with `AudioBridge-Client-Android.apk` (and the
   compatibility copy `AudioBridge-Android.apk`), `AudioBridge-Server-Windows-x64.zip`,
   the Linux and macOS archives, complete documentation ZIP and `SHA256SUMS.txt`.
   Use `audiobridge-server-{arch,debian-12,ubuntu-24.04}-x64.tar.gz` for
   CPU bundles and `audiobridge-client-{arch,debian-12,ubuntu-24.04}-x64.tar.gz`
   for receivers; optional NVIDIA bundle `audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz`.
   On macOS, archive `AudioBridge Client.app` as `AudioBridge-Client-macOS-arm64.zip`
   and the server binary as `AudioBridge-Server-macOS-arm64.tar.gz`.
   Extend the packaging script's initial checksum manifest to include every
   published asset (except the checksum manifest itself), including Linux,
   macOS and documentation downloads. Upload to a draft and verify asset
   digests before publishing as the latest stable release.
   GitHub must expose each
   installable asset's `sha256:` digest before the release is published as latest.
6. For the live Android upgrade test, an internal bootstrap can be built from the
   new source using the previous version/build number. Keep that APK out of the
   public release. Upgrade from it to the final published APK through the in-app
   updater, not ADB, to exercise the new session installer.

Tests cover fixtures and isolated file transactions. They do not establish
TalkBack/Switch Access conformance, hardware audio quality, all Windows antivirus
behaviors, or every OEM's Android installer behavior.
