# Getting started with AudioBridge Client

Use **AudioBridge Client** to listen to audio from another computer on your
local network. You can also send your device's microphone back to that computer
for calls, games, and voice chat.

This guide covers all four available client platforms in **AudioBridge 0.3.2**:

- [Android phones and tablets](#android)
- [iPhone and iPad](#iphone-and-ipad)
- [macOS](#macos)
- [Linux](#linux)
- [Connect for the first time](#connect-for-the-first-time)
- [Listen and adjust volume](#listen-and-adjust-volume)
- [Use your microphone for calls](#use-your-microphone-for-calls)
- [Reconnect, disconnect, and update](#reconnect-disconnect-and-update)
- [Troubleshooting](#troubleshooting)

There is no functional native Windows or web receiver yet. The Windows app
is **AudioBridge Server**, not a client.

## Before you install the client

1. On the computer whose audio you want to hear, install and open AudioBridge
   **Server**. Follow the [Windows server quickstart](SERVER_GETTING_STARTED.md#windows),
   [Linux server quickstart](SERVER_GETTING_STARTED.md#linux), or
   [macOS server quickstart](SERVER_GETTING_STARTED.md#macos).
2. Connect the computer and your receiving device to the same trusted local
   network. Either device can be connected by Ethernet or Wi-Fi; they must
   be able to reach each other. An isolated guest Wi-Fi network may block this.
3. If a server firewall asks, allow AudioBridge on your trusted local network.
   Discovery uses UDP port 4011, and the encrypted audio session uses UDP
   port 4012. You do not need internet-facing port forwarding.
4. On Windows/Linux, select the source in **Audio I/O**. For music, games or
   other computer playback, use system loopback and the playback device where
   that audio goes. On macOS, the server captures the default input; system
   playback requires a virtual loopback input configured on the Mac.

Download the client for your **receiving device**, not the server computer.
Official packages are on the [latest release page](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest).
Compare the downloaded file's SHA-256 with its entry in `SHA256SUMS.txt`
from that release. See [download verification](#verify-a-downloaded-file).

## Android

**Requirements:** a compatible Android phone or tablet (API 24 or above with
the current Flutter tooling; Android 8.1/API 27 or newer is recommended for
low-latency playback).

1. Download [AudioBridge-Client-Android.apk](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.3.2/AudioBridge-Client-Android.apk)
   to your phone. This is version 0.3.2, build 18. The identical legacy-named
   `AudioBridge-Android.apk` is intended for older in-app updaters.
2. Open the APK from your Downloads or Files app. If Android asks, grant that
   installer source permission to install apps and confirm the normal system
   installation dialog. You can revoke the installer-source permission later.
   If an older release is already installed, install over it rather than
   uninstalling so the existing pairing data is preserved.
3. Open **AudioBridge Client** from the app launcher. Allow microphone access
   if you want to send your mic to the PC. Nearby devices/Bluetooth permission
   is needed for supported headset routes; notification permission enables
   streaming controls in Android's notification area.
4. Tap **Scan for Servers**, select your PC, and follow the
   [first-pair steps](#connect-for-the-first-time). Check the mic indicator:
   microphone capture may start automatically when you connect if eligible.

You can listen to the PC through your phone's speaker, wired headphones, or
Bluetooth headset. The default automatic mic selection can use a connected
Bluetooth headset; choose **Mic: Phone** for the phone's built-in microphone
or **Mic: Bluetooth** for the headset mic. A Bluetooth microphone can switch
the headset to a hands-free profile with lower playback fidelity. Supported
Android headsets can toggle soft microphone mute with a double-tap gesture.

Android supports a foreground streaming service with notification controls
and recording while you switch apps or lock the device, subject to Android's
permissions and audio routing. Use **App updates** for future upgrades.
See the [Android client documentation](flutter_app/README.md#android-install-and-use)
for the development build and additional details.

## iPhone and iPad

**Requirements:** iOS/iPadOS 13 or newer (project deployment target), a Mac
with Xcode, Git, Flutter and CMake 3.21+, and an Apple developer signing team
(a Personal Team can be used for local testing).

There is currently **no App Store download, TestFlight release or signed IPA**.
Version 0.3.2 includes the iOS client source; you must build and sign it on a
Mac. The simulator build passed release validation, but physical iPhone
installation and audio still require target-device testing.

1. Install Xcode and the [Flutter SDK](https://docs.flutter.dev/get-started/install/macos/mobile-ios),
   and install CMake (for example, `brew install cmake`). Check your setup with
   `flutter doctor -v`.
2. Get a checkout of the current release, prepare Flutter, and open the Xcode
   workspace on the Mac:

   ```bash
   git clone --branch v0.3.2 https://github.com/Zigdon-Code-Factory/audiobridge.git
   cd audiobridge/flutter_app
   flutter pub get
   open ios/Runner.xcworkspace
   ```

3. In Xcode, select the **Runner** target, open **Signing & Capabilities**,
   and select your signing team. Keep the bundle identifier
   `com.audiobridge.audiobridge` if it is available to your team, or select
   a unique identifier. Use the same team and identifier for later builds.
4. Connect your unlocked iPhone/iPad to the Mac, trust the computer if asked,
   and enable Developer Mode if required on your iOS version. Select the
   physical device in Xcode, or run `flutter devices` and install from the
   `flutter_app` directory:

   ```bash
   flutter run --release -d DEVICE_ID
   ```

   Replace `DEVICE_ID` with the ID reported by Flutter. Follow any normal
   iOS developer-signing confirmation. Personal Team provisioning normally
   expires after seven days; rebuild and sign again to renew it.
5. Launch **AudioBridge Client** and allow Local Network access. Allow
   Microphone access if you want to return your voice. You can change these
   permissions later in iOS Settings.
6. Tap **Add PC by IP address**, enter your server's local IPv4 address, tap
   **Find PC**, and select the discovered server. iOS uses direct-IP discovery instead of
   network broadcast. See [find the server IP](#find-the-server-ip-address)
   if you do not know the address.
7. Follow the [first-pair steps](#connect-for-the-first-time). Recent server
   addresses are remembered for subsequent scans. Update the saved address
   if the PC's address changes. Check the mic indicator when you connect.

Choose Auto, Phone (built-in microphone) or Bluetooth mic from the connected
screen. Bluetooth headset audio is managed by iOS and the active route; a
headset mic needs a hands-free-capable connection. The app declares background
audio support, but lock-screen, route recovery and hardware behavior are not
release-certified. Android notification controls and Android headset gestures
do not apply to iOS.

See the [complete iOS build guide](flutter_app/ios/README.md) for signing,
simulator builds, and native troubleshooting. Update by rebuilding and
reinstalling with the same signing identity.

## macOS

**Requirements:** macOS 12 or newer and an Apple Silicon Mac (M-series chip)
for the supported arm64 client download. Its universal app includes an
Intel slice, but Intel runtime behavior has not been release-validated.

1. Download [AudioBridge-Client-macOS-arm64.zip](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.3.2/AudioBridge-Client-macOS-arm64.zip).
   Do not download the similarly named macOS **Server** archive unless this
   Mac is the computer sending audio.
2. Verify the archive and extract it in Finder. Move the extracted
   **AudioBridge Client.app** into Applications or another folder you own.
3. Open the app. The current download is non-notarized; follow macOS's normal
   app-opening/security prompts. Allow Local Network access if requested,
   and grant microphone access if you plan to send your voice.
4. Click **Scan for Servers** or **Add PC by IP address**. Select the PC, then
   follow the [first-pair instructions](#connect-for-the-first-time).
5. Playback uses the Mac's default sound output. To listen through speakers,
   headphones, or AirPods, choose the device in macOS System Settings > Sound
   > Output. The app's independent **App volume** slider still controls the
   received stream.

The shared UI uses some phone-oriented mic labels: **Mic: Phone** selects a
built-in Mac microphone, Auto uses the system default input, and Bluetooth
selects an available Bluetooth input. Check the mic indicator on connection
and reconnection, as capture may start automatically if eligible. If input
does not work, check System Settings > Privacy & Security > Microphone and
the Mac's input/output device selection. Use **Disconnect** or quit the app
to end the session.

Update by replacing the app bundle while preserving its Application Support
data and signing identity. See [the macOS client guide](flutter_app/macos/README.md)
for local source builds and the current validation limits.

## Linux

**Requirements:** a graphical x86-64 Linux desktop, GTK 3, and a working
PulseAudio-compatible audio service (PulseAudio or PipeWire with
`pipewire-pulse`). The released versions are distro-specific.

1. Download the client archive matching your Linux installation:

   | Distribution | Download |
   | --- | --- |
   | Ubuntu 24.04 x64 | [audiobridge-client-ubuntu-24.04-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.3.2/audiobridge-client-ubuntu-24.04-x64.tar.gz) |
   | Debian 12 x64 | [audiobridge-client-debian-12-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.3.2/audiobridge-client-debian-12-x64.tar.gz) |
   | Arch Linux x64 | [audiobridge-client-arch-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.3.2/audiobridge-client-arch-x64.tar.gz) |

2. Install missing runtime packages if needed (not the full Flutter build
   toolchain). For the existing desktop audio service, ensure `pactl info`
   works; install the distro's `pactl` utility if necessary.

   | Distribution | Command for missing runtime packages |
   | --- | --- |
   | Ubuntu 24.04 | `sudo apt install libgtk-3-0t64 libpulse0 pulseaudio-utils` |
   | Debian 12 | `sudo apt install libgtk-3-0 libpulse0 pulseaudio-utils` |
   | Arch Linux | `sudo pacman -Syu --needed gtk3 libpulse` |

   Use the command for your distribution only. Do not install a competing
   sound daemon if PulseAudio or PipeWire is already working.
3. Verify the archive, extract the complete bundle into a user-owned folder,
   and run the client from that folder. For example, if the Ubuntu archive
   is in your current directory:

   ```bash
   mkdir -p "$HOME/AudioBridgeClient"
   tar -xzf audiobridge-client-ubuntu-24.04-x64.tar.gz -C "$HOME/AudioBridgeClient"
   "$HOME/AudioBridgeClient/bundle/audiobridge-client"
   ```

   Replace the archive name for Debian or Arch. Keep the bundle's `lib/`,
   `data/` and licenses with its executable. Launch as your normal desktop
   user, not as root.
4. Click **Scan for Servers**. If your PC is not listed, choose **Find server
   by IP address**, enter its LAN IPv4 address, and click **Find**. Select the server and
   complete pairing.
5. Playback uses the default system output. Choose your speakers or headset
   in your desktop sound settings. Unlike the other clients, the Linux
   microphone is **off until you explicitly enable it on each connection**.

Under **Client microphone source** choose System default, Local
(non-Bluetooth), or Bluetooth. For a Bluetooth microphone, enable the
headset's mic-capable profile in the system sound settings first. Use
**Mute microphone** for soft mute, or click the main Mic button to stop
capture. After changing the default input, stop and restart capture.

Future updates are manual: close the client, replace the complete bundle,
and retain its data under `${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-client/`.
Other distributions and ARM64 require a compatible source build; see the
[Linux client development and runtime guide](flutter_app/linux/README.md).

## Connect for the first time

1. Leave AudioBridge **Server** running on the sending computer. In the
   client, scan or probe the server's IP as described above.
2. Select the discovered server by name. A six-digit pairing code appears on
   the client and in a pending pairing request on the server.
3. Compare **all six digits** on both screens. If they match, approve the
   request on the server. On Windows/Linux, the button is **Codes match ·
   approve** (look for **Review pairing** if the request is not visible).
   If the codes differ or the request is unexpected, deny it. If the request
   expires, start a fresh connection and compare the new codes.
4. Wait for the connected screen. Audio and control traffic now use the
   authenticated encrypted connection; no plaintext-audio mode is available.
5. Play a sound on the sending computer to verify that you can hear it on
   the client. New Windows/Linux pairings start **Read only**, which is
   enough to listen and use the eligible microphone. Only the server owner
   can grant Admin under **Devices** if you also need PC settings/media control.

Up to eight clients can receive the same stream independently. They are not
speaker-synchronized; the first connected client owns microphone return.

### Find the server IP address

Find the active network interface's local **IPv4 address** on the computer
running the server (not the client and not your public internet IP):

- **Windows:** open Command Prompt or PowerShell, run `ipconfig`, and look for
  the IPv4 Address under the active Wi-Fi or Ethernet adapter.
- **Linux:** open Terminal and run `hostname -I` or look in your desktop
  network settings. Select the address of the interface on your LAN if
  several addresses are listed.
- **macOS:** open System Settings > Network, select the connected Wi-Fi or
  Ethernet interface, then check its Details/TCP/IP settings.

Enter that address in the iOS/macOS **Add PC by IP address** field or Linux
**Find server by IP address** field. The normal discovery/stream ports are
selected automatically. Android uses broadcast discovery and recent servers.

## Listen and adjust volume

- Play audio on the PC and confirm that its selected server capture source
  receives the signal. On Windows/Linux, the default stream settings are
  raw PCM, 2.5 ms frames and a 10 ms client jitter target.
- On the connected client screen, use **App volume** and the speaker/mute
  button. The app gain is independent of your device's system volume, so
  check both if sound is quiet. The speaker button mutes your own playback,
  not the sound being captured on the server.
- Use your device's sound settings to choose a speaker or headphones. If
  multiple devices connect, they can each adjust their own volume/mute.
- Tap the latency indicator for a **Latency Breakdown**. It provides an
  estimate of network, capture and queued/output buffering, not a direct
  measurement of end-to-end audible latency.
- If sound cuts out, increase the server's jitter target a little at a time
  on Windows/Linux under stream tuning. For example, try 20–40 ms rather
  than the default 10 ms on bursty Wi-Fi. More buffering trades latency for
  stability; actual performance depends on your devices and network.

## Use your microphone for calls

Microphone return is optional. Android, iOS and macOS may start or resume
microphone capture automatically on connection, so check the mic status if
you only intend to listen. Linux requires explicit activation each time.

1. The server must be routing client mic return to an appropriate destination.
   Make sure **PC microphone passthrough** is not replacing the client mic on
   a Windows/Linux server if you want to use the remote microphone.
2. On the client, grant the operating system mic permission if required.
   Pick the microphone source and use the **Mic Off** / **Mic On** button
   to start or stop capturing. Read the status underneath it: a soft-muted
   mobile microphone may display Mic Off but retain its capture route.
   If the status says it is muted, tapping the mobile mic button unmutes;
   tap again to stop capture, or disconnect to end the session.
3. Set the mic destination on the **sending computer**, not on the receiver:

   | Server platform | Calling application's microphone |
   | --- | --- |
   | Windows | Select CABLE Input as AudioBridge's mic destination (with [VB-CABLE configured](windows/VOICE_EFFECTS.md#one-cable-setup)); choose **CABLE Output** in the calling app. Alternatively use **AudioBridge Microphone** when its optional signed driver/service is working. |
   | Linux | Select the server's **AudioBridge Microphone** virtual destination, then choose **AudioBridge Microphone** in the calling app. See [Linux call routing](linux/README.md#stream-and-receive-microphone-audio). |
   | macOS | The current server sends mic return to its default audio output. Configure an appropriate separate virtual audio route to expose that signal to the calling app; there is not yet a built-in virtual microphone. See [macOS routing](mac/README.md#audio-routing-and-pairing). |

4. Speak into the selected microphone and check the server's mic meter (where available) and
   your calling application's input meter. Use headphones where possible to
   avoid echo, and keep the microphone destination out of the audio being
   captured and sent back to you. Noise cleanup is not echo cancellation.

Only the first connected client can return microphone audio. If you see
**Mic on first phone** or **Mic on another client**, that client owns the
microphone path. When it disconnects, the oldest remaining connection becomes
eligible. Read-only permission does not prevent eligible mic return. On
Windows/Linux, use **Audio Processing** on the server to configure noise
removal, gate and other effects, if needed.

## Reconnect, disconnect, and update

- Next time, choose the PC under **Recent** or scan again. A remembered valid
  pairing reconnects without another code approval. Repeat pairing if it has
  been revoked or expired; do not approve mismatching codes.
- Use **Disconnect** on the connected screen when done. This stops playback,
  microphone return and the encrypted session. If an operation reports an
  unknown state, retry stopping the microphone/disconnecting; if the state
  remains uncertain, quit the Mac/Linux client, close the iOS app from the
  app switcher, or stop AudioBridge Client from Android's app settings. To
  revoke trust, remove that pairing from the server's paired-device list.
- Android can update with **App updates**. macOS and Linux clients are
  updated manually by replacing the app/bundle with a newer release;
  iOS/iPadOS is updated by rebuilding and signing with the same identity.
  Keep app settings, identity and saved pairing data separate from runtime
  files. See [update and data retention instructions](UPDATING.md).

## Troubleshooting

| What you see | What to check |
| --- | --- |
| No servers found | Confirm the server is running, both devices are on the same reachable LAN, and the server firewall permits UDP 4011/4012 on that LAN. iOS requires the server's IPv4 address; macOS/Linux can try direct-IP discovery. Check for guest-network isolation, a VPN that prevents local access, or Local Network permission denial on Apple devices. |
| Pairing code expired or did not match | Cancel/deny and reconnect. Approve only when both screens display the same code. |
| Connection fails or repeatedly times out | Confirm the server has room for another receiver and UDP 4012 is accessible; use compatible current versions. If the saved pairing is no longer valid, re-pair with a fresh code. |
| Connected but silent | Play a known audio source on the PC, check the capture source and server meter, then check client App volume, mute, system volume and selected output device. |
| Choppy audio or high delay | Check Wi-Fi quality/congestion and system load. On Windows/Linux, try a higher jitter target for dropouts or a lower one for excess buffering when the link is stable. |
| Bluetooth playback sounds muffled | The Bluetooth mic may have selected a hands-free route. Try the phone/Mac's built-in mic instead, or turn off mic return for listening and reselect the normal headset output. |
| Mic unavailable or waiting for input | Check microphone ownership, OS permission, selected input source/profile and device connection. Stop/start capture or disconnect/reconnect after fixing the input. |
| Call app cannot hear the mic | Verify the server mic-return destination, local PC mic passthrough setting, virtual audio route, and the calling application's chosen recording input. |
| PC settings/media buttons disabled | The server must support remote desktop controls and grant your client Admin. Read-only permits listening and eligible mic return; the macOS server does not offer those controls yet. |
| Android APK will not install | Check Android version, the installer-source permission, and whether the existing app has the same signing identity. Do not uninstall the existing app as a first troubleshooting step; that can erase pairings/settings. |
| Mac client will not open or iOS app expired | Check the OS/architecture requirements and normal Apple signing prompts. Personal Team iOS builds require periodic re-signing. |
| Linux client will not launch | Run `bundle/audiobridge-client` from Terminal for errors, check that the whole matching distro bundle is intact and that GTK 3/libpulse and the PulseAudio-compatible service are available. |

### Verify a downloaded file

Download the release's [`SHA256SUMS.txt`](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.3.2/SHA256SUMS.txt)
and compare the hash of the exact file you downloaded. For example, on the
computer where it was downloaded:

```powershell
# Windows (Android APK example)
Get-FileHash .\AudioBridge-Client-Android.apk -Algorithm SHA256
```

```bash
# macOS
shasum -a 256 AudioBridge-Client-macOS-arm64.zip

# Linux (Ubuntu client example)
sha256sum audiobridge-client-ubuntu-24.04-x64.tar.gz
```

Use the actual filename for your device. If the digest does not match the
manifest entry, do not install that file; download it again from the official
release. The manifest verifies integrity relative to that release, not an
independent publisher signature.
