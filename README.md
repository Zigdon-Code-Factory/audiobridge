# AudioBridge

Listen to your computer on a phone, tablet or another computer on the same
local network. You can also use your phone as a microphone for calls or
[watch a window or display](#watch-a-pc-window) while listening.

**[Download AudioBridge 0.4.1](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1)**
· Android build 21 · [Release notes](RELEASE_NOTES.md) · [Upgrade guide](UPDATING.md)

Start with the [server setup guide](SERVER_GETTING_STARTED.md) on the computer
that sends audio, then the [client setup guide](GETTING_STARTED.md) on each
receiver. [Verify each download](GETTING_STARTED.md#verify-a-downloaded-file)
against the release's `SHA256SUMS.txt` before installing.

<p align="center">
  <a href="docs/images/windows-server.png"><img src="docs/images/windows-server.png" width="500" alt="Windows server streaming to a Pixel, with video sharing, audio routing, noise removal and mic check controls"></a>
  <a href="docs/images/android-client.png"><img src="docs/images/android-client.png" width="295" alt="Connected Android client showing latency, Watch a PC window, mic controls, volume and PC media buttons"></a>
</p>

*Windows server and Android client with sample devices. Select either
screenshot to enlarge it. The [AudioBridge Microphone](windows/driver/MICROPHONE.md)
shown on Windows requires the optional driver and service.*

## Choose your app

| Platform | Server | Client |
| --- | --- | --- |
| Windows x64 | `AudioBridge-Server-Windows-x64.zip` · [setup](SERVER_GETTING_STARTED.md#windows) | — |
| Android | — | `AudioBridge-Client-Android.apk` · [setup](GETTING_STARTED.md#android) |
| iPhone/iPad | — | [Build and sign with Xcode](GETTING_STARTED.md#iphone-and-ipad) |
| macOS Apple Silicon | `AudioBridge-Server-macOS-arm64.tar.gz` · [setup](SERVER_GETTING_STARTED.md#macos) | `AudioBridge-Client-macOS-arm64.zip` · [setup](GETTING_STARTED.md#macos) |
| Linux x64 | `audiobridge-server-<distro>-x64.tar.gz` · [setup](SERVER_GETTING_STARTED.md#linux) | `audiobridge-client-<distro>-x64.tar.gz` · [setup](GETTING_STARTED.md#linux) |

For Linux, replace `<distro>` with `arch`, `debian-12`, or `ubuntu-24.04`.
An optional `audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz` bundle requires
compatible NVIDIA drivers and CUDA/cuDNN libraries. The Mac downloads are
non-notarized and target Apple Silicon. There is no signed iOS IPA.

## Connect and stream

**Just listening?** Leave microphone permission off on the client. Android,
iOS and macOS can start sending mic audio as soon as they connect. For calls,
[set up a separate microphone destination](SERVER_GETTING_STARTED.md#set-up-microphone-return-for-calls)
before pairing. On Windows the default output can play the returned mic
through the same speakers you're streaming.

1. Start the server and select the audio source. Windows and Linux can capture
   system playback or a recording source. The Mac server uses an input device
   and needs a [loopback route](mac/README.md#audio-routing-and-pairing) for
   system playback.
2. Connect both devices to the same trusted LAN. Allow UDP 4011 (discovery)
   and 4012 (streaming) if the server firewall blocks them. No internet-facing
   port forwarding is needed.
3. Choose **Scan for Servers** on Android, Linux or macOS. On iPhone or iPad,
   use **Add PC by IP address** with the [server's IPv4 address](GETTING_STARTED.md#find-the-server-ip-address)
   for the first connection. Linux and macOS also offer direct-IP discovery.
4. Select the server, compare all six pairing digits on both screens, and
   approve only a match. Subsequent connections use the stored pairing key.
5. Adjust the receiver's own volume and mute. On Windows/Linux, tune the
   common PCM/Opus codec, frame duration (2.5/5/10/20 ms) and jitter target
   from the server. Increase the target if network bursts cause dropouts.
6. Check the client's mic indicator. Only the first connected receiver can
   send its microphone back. The next oldest takes over when it disconnects.
   [Soft mute can clear on reconnect](GETTING_STARTED.md#use-your-microphone-for-calls).

Up to eight clients can listen independently. Each has its own playback
timing and an authenticated, encrypted DTLS connection for audio, video
and controls. Windows and Linux also offer [local microphone passthrough,
voice cleanup and mic checks](windows/VOICE_EFFECTS.md).

**On Android 0.4.1**, pressing or swiping Back on the connected screen
keeps the app running in the background. Tap the streaming notification
to return. Back in the viewer first leaves full screen or the current picture.
To end the session, tap **Disconnect** in the app or **Stop** in the notification.

## Watch a PC window

1. On the server, open **Devices & access** and grant a trusted client
   **Admin**. New devices start as **Read only**. Admin also grants media
   controls and, on Windows and Linux, the ability to [change audio settings
   and enable a PC microphone](windows/DEVICE_PERMISSIONS.md).
2. Check **Video sharing** in the main server window. It defaults to on where
   supported. Up to two Admin clients can watch at once. They can see the
   source list and choose any available window or display.
3. On the connected client, select **Watch a PC window**. For Discord, pop
   the stream out into its own window on the computer and pick that window.
   Switch sources using the bar below the picture. The server's audio source
   stays the same when you switch.

<p align="center">
  <a href="docs/images/android-window-picker.png"><img src="docs/images/android-window-picker.png" width="410" alt="Android PC windows picker listing individual windows and the entire display, with refresh and video options buttons"></a>
</p>

**To stop sharing immediately**, turn off **Video sharing** on the server.
This ends active video, blocks the source list and suspends mouse and gamepad
input while audio continues. Check for a save warning before relying on the
setting after a restart.

### Picture and performance

- In **Video options**, pick a quality, choose a frame rate or turn on **Show
  latency**. The client remembers the frame rate per quality for each server.
  It offers 30 and 60 fps, plus 90 or 120 fps on compatible displays. The
  source app, capture hardware and network also affect the actual rate.
- Double-tap to switch between fit and fill, or pinch to zoom. A covered
  browser or Discord window may stop drawing. Choose **Bring to front on PC**
  or **Keep in view** to keep the window visible while you watch. Protected
  video can appear black.
- On Linux, use an X11 session for display capture and mouse control.
  Under Wayland, only XWayland windows can appear in the list.
- On macOS 12.3 or later, grant **Screen Recording** permission for capture.
  Open minimized windows on the Mac first. **Keep in view** and mouse
  control also require **Accessibility** permission.

### Mouse and controller

Turn on **Allow remote control** under **Devices & access** on the server
to let all Admin viewers send input. This is off by default. Viewers can
click visible controls, including the server's own permission settings.
Turning it off blocks mouse and gamepad input. Admin viewers can still
bring windows forward or reposition them with **Keep in view**.

- Select the mouse button above the picture. Slide to
  move, tap to click, tap and slide to drag. With two fingers, tap to
  right-click, slide to scroll, or pinch to zoom. Tap with three fingers
  to middle-click. On macOS and Linux clients, a mouse over the picture moves, clicks and
  scrolls directly, and Esc leaves full screen. In window mode the server
  checks where clicks will land. Sharing the whole display gives the viewer
  access to other visible windows on that display.
- A USB or Bluetooth gamepad can act as a virtual Xbox 360-style controller
  while you watch, even with touchpad mode off. Games can receive input
  system-wide, including when you watch a different window. Vibration is
  unavailable.
- Windows requires [ViGEmBus](https://github.com/nefarius/ViGEmBus/releases)
  for gamepads. Elevated apps can block injected mouse input. Linux requires
  [access to `/dev/uinput`](linux/README.md#optional-controller-access) for
  gamepads. Mac servers support remote mouse input only.

## Updates

Use **App updates** on Android, Windows servers from 0.3.1 onward and
official Linux portable CPU servers. Update each device separately.
Windows 0.3.0 and earlier require one manual upgrade because the executable
changed to `audiobridge-server.exe`. See [manual downloads and data
retention](UPDATING.md#manual-downloads-and-data-retention) for older Windows
installs, Linux clients, CUDA and custom servers, macOS and iOS.

## Documentation

- [Getting started with all clients](GETTING_STARTED.md)
- [Getting started with all servers](SERVER_GETTING_STARTED.md)
- [Flutter and Android development](flutter_app/README.md) · [iOS](flutter_app/ios/README.md) · [macOS](flutter_app/macos/README.md) · [Linux](flutter_app/linux/README.md)
- Server development for [Windows](windows/README.md), [Linux](linux/README.md) and [macOS](mac/README.md)
- [Release history](RELEASE_NOTES.md) and [validation history](REVIEW.md)
- [Communication specification](SPEC.md) and [device permissions](windows/DEVICE_PERMISSIONS.md)
- [Microphone routing and voice effects](windows/VOICE_EFFECTS.md)
- [Optional Windows microphone driver](windows/driver/MICROPHONE.md) and
  [separate virtual-speaker driver](windows/driver/README.md)
- [Linux server parity](linux/PARITY.md) and [regression tests](tests/README.md)

For unexpected disconnects, check the [server troubleshooting guide](SERVER_GETTING_STARTED.md#updates-and-troubleshooting)
and the [0.4.1 disconnect messages](RELEASE_NOTES.md#fixed-in-041).
