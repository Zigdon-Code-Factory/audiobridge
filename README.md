# AudioBridge

AudioBridge streams audio from a computer to receivers on the same local
network, and can send a receiver's microphone back to the computer. Audio and
control traffic use authenticated, encrypted DTLS over UDP. Up to eight
receivers can listen independently; their playback is not sample-synchronized.

**Current release: [0.4.1](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1)** (Android build 21).
Download the complete archive for your platform from the
[latest release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest).
Check its SHA-256 against the release's `SHA256SUMS.txt` before installation.

## Choose your app

The **Server** runs on the computer sending audio. The **Client** plays that
audio and optionally returns a microphone. Install them separately.

| Platform | Server | Client |
| --- | --- | --- |
| Windows x64 | `AudioBridge-Server-Windows-x64.zip` · [setup](SERVER_GETTING_STARTED.md#windows) (audio, window video, mouse & virtual gamepad) | No native Windows client yet |
| Android | — | `AudioBridge-Client-Android.apk` · [setup](GETTING_STARTED.md#android) (audio, window viewer, touchpad & gamepad) |
| iPhone/iPad | — | [Build with Xcode](GETTING_STARTED.md#iphone-and-ipad); no signed IPA published (audio, window viewer, touchpad & gamepad) |
| macOS Apple Silicon | `AudioBridge-Server-macOS-arm64.tar.gz` · [setup](SERVER_GETTING_STARTED.md#macos) (audio, window video & mouse control) | `AudioBridge-Client-macOS-arm64.zip` · [setup](GETTING_STARTED.md#macos) (audio, window viewer, mouse/touchpad & gamepad) |
| Linux x64 | `audiobridge-server-<distro>-x64.tar.gz` · [setup](SERVER_GETTING_STARTED.md#linux) (audio, X11 window video, mouse & uinput gamepad) | `audiobridge-client-<distro>-x64.tar.gz` · [setup](GETTING_STARTED.md#linux) (audio, window viewer, mouse/touchpad & gamepad) |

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
gate, low cut, makeup gain and mic-check recordings. Servers grant **Read only**
access by default; only the desktop owner can grant a paired client **Admin**
access to supported PC settings, media controls, window viewing, and remote
input. The macOS server uses CoreAudio without the Windows/Linux voice-cleanup
DSP stack, while supporting Admin/Read-only device permissions, window/display
streaming, and remote mouse control.

### Watch a PC window (Windows, Linux & macOS servers; Android, iOS, macOS & Linux clients)

Grant the client **Admin** on the server, keep **Video sharing** on in the main
server window (you can flip it off anytime to immediately stop active streams
and block window sharing), connect, and select **Watch a PC window**. Pick a
window or display, then switch with the bar below the picture;
PC audio keeps playing throughout. On mobile clients, full screen rotates to
suit the picture; on all clients, a double tap fills the screen, pinching zooms,
and the options menu holds quality, frame rate, **Keep in view**, and a live
latency readout.

- 30, 60, 90 or 120 fps is remembered for each quality, and all these options
  separately for each server. Rates above the client screen's refresh rate are
  not offered. A window can never be faster than its app draws or the monitor it
  is on refreshes, so use a 120 Hz or faster monitor for 90 and 120.
- For a Discord stream, pop it out into its own window on the computer and pick that.
- Choosing a minimized window opens it on the server without taking keyboard focus.
  A Mac server does not list minimized windows; open them on the Mac first.
- Browsers and Discord may stop drawing while completely covered by other
  windows. The app then offers **Show on PC**. To prevent it, choose **Keep in
  view** in the options menu: while watched, the window stays on top, optionally
  on another display, and reopens if minimized. It returns to its place afterwards.
- Protected video (many paid streaming services) appears black.
- **Linux server:** window and display capture uses X11 (XComposite/XRandR/XFixes)
  and EWMH window controls for Keep-in-view. Log in to an X11 session for all of
  it. In a Wayland session only programs running through XWayland are listed,
  displays are not offered, and the mouse cannot be controlled.
- **macOS server:** window and display capture uses ScreenCaptureKit with
  hardware VideoToolbox encoding and requires granting **Screen Recording**
  permission in System Settings → Privacy & Security.

**Mouse and controller.** On the server, turn on **Devices → Allow remote
control** (off by default). Then:

- The mouse button above the picture enables touchpad/mouse control: slide to
  move, tap to click, tap and slide to drag. With two fingers, tap to
  right-click, slide to scroll, or pinch to zoom. Three fingers middle-click. On
  macOS and Linux clients, a real mouse over the picture moves, clicks and
  scrolls directly, and Esc leaves full screen. The pointer stays inside the
  watched window, and a click never lands in another window covering it.
- A game controller connected to an Android, iOS, macOS, or Linux client by USB
  or Bluetooth appears on the server as a virtual Xbox 360-style controller while
  you watch. Vibration is not passed on.
  - **Windows server:** requires the
    [ViGEmBus driver](https://github.com/nefarius/ViGEmBus/releases) on the PC
    (also used by Sunshine and similar programs). Programs running as
    administrator ignore remote input, a Windows restriction.
  - **Linux server:** uses XTest for mouse input and `/dev/uinput` for virtual
    game controllers. Your user needs access to `/dev/uinput`; see the
    [Linux server guide](linux/README.md).
  - **macOS server:** uses CoreGraphics for remote mouse input and requires
    **Accessibility** permission in System Settings → Privacy & Security (also
    used for Keep-in-view). Virtual game controller emulation is not supported on
    macOS servers because macOS does not provide a built-in user-space virtual
    gamepad driver.
- Menus that open outside a window only show when you watch the whole display.

## Updates

- **Windows 0.3.0 and earlier:** manually extract the complete new ZIP into
  the existing installation (back up settings/pairings first), launch
  `audiobridge-server.exe` instead of `audiobridge.exe`, and update shortcuts.
  Later updates can use **App updates**.
- **Android:** **App updates** or install the new APK over the older one.
  The 0.4.1 release also publishes the identical legacy-named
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

AudioBridge 0.4.1 builds on 0.4.0 (encrypted window and display video streaming
across Windows, Linux, and macOS servers and Android, iOS, macOS, and Linux
clients, top-level **Video sharing** toggle, and optional remote mouse and game
controller input) by keeping the Android client connected in the background on
Back navigation and adding explicit server `[NET]` disconnect-reason logging.
See the [0.4.1 release notes](RELEASE_NOTES.md).

The 0.4.1 release rebuild passed 14 Windows native CTest suites plus live GPU
`window_stream_test`, 75 Windows desktop UI scenarios, 111 Flutter tests,
Android release unit tests, all seven Linux client/server CPU/CUDA CI jobs,
the macOS server and client builds, and the iOS simulator build. The macOS
packages were compiled on a hosted Intel Mac for Apple Silicon support and
their architectures/version metadata were checked. Physical Apple-device audio
and video, Bluetooth hardware, real-GPU inference on Linux, notarization, and
audible quality remain unverified. See [validation history](REVIEW.md) and the
[published release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1).
