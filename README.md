# AudioBridge

AudioBridge streams audio from a computer to receivers on the same local
network, and can send a receiver's microphone back to the computer. Audio and
control traffic use authenticated, encrypted DTLS over UDP. Up to eight
receivers can listen independently; their playback is not sample-synchronized.

**Current release: [0.3.3](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.3.3)** (Android build 19).
Download the complete archive for your platform from the
[latest release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest).
Check its SHA-256 against the release's `SHA256SUMS.txt` before installation.

## Choose your app

The **Server** runs on the computer sending audio. The **Client** plays that
audio and optionally returns a microphone. Install them separately.

| Platform | Server | Client |
| --- | --- | --- |
| Windows x64 | `AudioBridge-Server-Windows-x64.zip` · [setup](SERVER_GETTING_STARTED.md#windows) | No native Windows client yet |
| Android | — | `AudioBridge-Client-Android.apk` · [setup](GETTING_STARTED.md#android) |
| iPhone/iPad | — | [Build with Xcode](GETTING_STARTED.md#iphone-and-ipad); no signed IPA published |
| macOS Apple Silicon | `AudioBridge-Server-macOS-arm64.tar.gz` · [setup](SERVER_GETTING_STARTED.md#macos) | `AudioBridge-Client-macOS-arm64.zip` · [setup](GETTING_STARTED.md#macos) |
| Linux x64 | `audiobridge-server-<distro>-x64.tar.gz` · [setup](SERVER_GETTING_STARTED.md#linux) | `audiobridge-client-<distro>-x64.tar.gz` · [setup](GETTING_STARTED.md#linux) |

For Linux, replace `<distro>` with `arch`, `debian-12`, or `ubuntu-24.04`.
An optional `audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz` bundle requires
compatible NVIDIA drivers and CUDA/cuDNN libraries. Apple downloads are
non-notarized. The supported Apple download target is Apple Silicon; Intel
Mac runtime behavior has not been release-validated.

**Setting up the computer that sends audio?** Follow the
[server getting-started guide](SERVER_GETTING_STARTED.md):
[Windows](SERVER_GETTING_STARTED.md#windows) · [Linux](SERVER_GETTING_STARTED.md#linux) ·
[macOS](SERVER_GETTING_STARTED.md#macos). It covers prebuilt downloads,
first pairing, audio capture, voice return, permissions and troubleshooting.

**Setting up a receiver for the first time?** Follow the
[client getting-started guide](GETTING_STARTED.md) for platform-specific
installation and first pairing, audio, microphone return and troubleshooting:
[Android](GETTING_STARTED.md#android) · [iPhone/iPad](GETTING_STARTED.md#iphone-and-ipad) ·
[macOS](GETTING_STARTED.md#macos) · [Linux](GETTING_STARTED.md#linux).

## Connect and stream

1. Start the server. Select the audio source you want to share (Windows/Linux
   can capture system playback or a recording source; macOS uses an input
   device and needs a virtual loopback route to capture system playback).
2. Connect both devices to the same trusted LAN. Allow UDP 4011 (discovery)
   and 4012 (streaming) if the server firewall blocks them. No internet-facing
   port forwarding is needed.
3. On the client, scan for servers. On iOS, add the server's IPv4 address
   manually; Linux and macOS also offer direct-IP discovery.
4. Select the server, compare all six pairing digits on both screens, and
   approve only a match. Subsequent connections use the stored pairing key.
5. Adjust the receiver's own volume and mute. On Windows/Linux, tune the
   common PCM/Opus codec, frame duration (2.5/5/10/20 ms) and jitter target
   from the server. Increase the target if network bursts cause dropouts.
6. For microphone return, enable the eligible client's microphone. The first
   connected receiver owns microphone return; eligibility passes to the next
   oldest upon disconnect. Set up your server's microphone destination before
   selecting it in a calling application.

Windows and Linux servers offer **Audio I/O**, **Audio Processing** and
**Devices** controls, selectable local PC microphone passthrough, voice cleanup,
gate, low cut, makeup gain and mic-check recordings. They grant **Read only**
access by default; only the desktop owner can grant a paired client **Admin**
access to supported PC settings and media controls. The macOS server has a
smaller CoreAudio feature set and does not yet have those DSP/admin controls.

## Updates

- **Windows 0.3.0 and earlier:** manually extract the complete new ZIP into
  the existing installation (back up settings/pairings first), launch
  `audiobridge-server.exe` instead of `audiobridge.exe`, and update shortcuts.
  Later updates can use **App updates**.
- **Android:** **App updates** or install the new APK over the older one.
  The 0.3.3 release also publishes the identical legacy-named
  `AudioBridge-Android.apk` for older updaters.
- **Linux server:** official portable CPU bundles support **App updates**;
  GPU/custom bundles, package-managed installs and Linux clients update manually.
- **macOS/iOS:** replace the macOS download or rebuild/reinstall the iOS app
  with the same signing identity. There is no Apple-platform in-app updater.

See [Updates and release versions](UPDATING.md) for verification, recovery and
publisher instructions.

## Documentation

- [Getting started with all clients](GETTING_STARTED.md)
- [Getting started with all servers](SERVER_GETTING_STARTED.md)
- Developer/platform server guides: [Windows](windows/README.md), [Linux](linux/README.md), [macOS](mac/README.md)
- [Release history](RELEASE_NOTES.md) and [validation history](REVIEW.md)
- [Communication specification](SPEC.md) and [device permissions](windows/DEVICE_PERMISSIONS.md)
- [Microphone routing and voice effects](windows/VOICE_EFFECTS.md)
- [Optional Windows microphone driver](windows/driver/MICROPHONE.md) and
  [separate virtual-speaker driver](windows/driver/README.md)
- [Linux server parity](linux/PARITY.md) and [regression tests](tests/README.md)

The 0.3.3 patch fixes PC permission status when Windows/Linux server windows
are minimized; the fix was tested on a physical Pixel 7 Pro. See the
[0.3.3 release notes](RELEASE_NOTES.md).

The preceding 0.3.2 release rebuild passed 11 Windows native suites, 72 Windows desktop UI
scenarios, 75 Flutter tests, 8 Android release unit tests, all seven Linux
client/server CPU/CUDA jobs, the macOS server and client builds, and the iOS
simulator build. The macOS packages were compiled on a hosted Intel Mac for
Apple Silicon support and their architectures/version metadata were checked.
Physical Apple-device audio, Bluetooth hardware, real-GPU inference on Linux,
notarization, and end-to-end latency on real networks remain unverified. See
[validation history](REVIEW.md) and the [published release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.3.2).
