# Getting started with AudioBridge Client

Use **AudioBridge Client** to listen to audio from another computer on your
local network. You can also send your device's microphone back to that computer
for calls, games, and voice chat. With the server owner's permission you can
also watch a window or display and use a mouse, touchpad or game controller.

This guide covers all four available client platforms in **AudioBridge 0.4.1**:

- [Android phones and tablets](#android)
- [iPhone and iPad](#iphone-and-ipad)
- [macOS](#macos)
- [Linux](#linux)
- [Connect for the first time](#connect-for-the-first-time)
- [Listen and adjust volume](#listen-and-adjust-volume)
- [Use your microphone for calls](#use-your-microphone-for-calls)
- [Watch a window or display](#watch-a-window-or-display)
- [Reconnect, disconnect, and update](#reconnect-disconnect-and-update)
- [Troubleshooting](#troubleshooting)

Windows supports **AudioBridge Server** only. There is no web receiver.

## Before you install the client

1. On the computer whose audio you want to hear, install and open AudioBridge
   **Server**. Follow the [Windows server quickstart](SERVER_GETTING_STARTED.md#windows),
   [Linux server quickstart](SERVER_GETTING_STARTED.md#linux), or
   [macOS server quickstart](SERVER_GETTING_STARTED.md#macos).
2. Connect the computer and your receiving device to the same trusted local
   network over Ethernet or Wi-Fi. An isolated guest network may block this.
3. If a server firewall asks, allow AudioBridge on your trusted local network.
   Discovery uses UDP 4011, including when you enter an IP address. The
   encrypted session uses UDP 4012 for audio, video and controls. No port
   forwarding is needed.
4. On Windows/Linux, select the source in **Audio I/O**. For music, games or
   other computer playback, use system loopback and the playback device where
   that audio goes. On macOS, the server captures the default input. System
   playback requires a virtual loopback input configured on the Mac.
5. **For listening only**, leave microphone permission off on the client.
   Android, iOS and macOS can start capture on connection. For calls,
   [choose a separate microphone destination](SERVER_GETTING_STARTED.md#set-up-microphone-return-for-calls)
   before pairing so your voice stays out of the audio sent to listeners.

Download the client for your **receiving device** from the
[0.4.1 release page](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1).
Compare the downloaded file's SHA-256 with its entry in `SHA256SUMS.txt`
from that release. See [download verification](#verify-a-downloaded-file).

## Android

Use an Android phone or tablet running Android 7.0 (API 24) or newer.
Android 8.1 (API 27) or newer is recommended for low-latency playback.

1. Download [AudioBridge-Client-Android.apk](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/AudioBridge-Client-Android.apk)
   to your phone. This is version 0.4.1, build 21. The identical legacy-named
   `AudioBridge-Android.apk` is intended for older in-app updaters.
2. Open the APK from your Downloads or Files app. If Android asks, grant that
   installer source permission to install apps and confirm the normal system
   installation dialog. You can revoke the installer-source permission later.
   Install over an older release to preserve pairing data.
3. Open **AudioBridge Client** from the app launcher. Allow microphone access
   if you want to send your mic to the PC. Allow **Nearby devices** for
   Bluetooth routing on Android 12+ and **Notifications** for streaming
   controls on Android 13+.
4. Tap **Scan for Servers**, select your PC, and follow the
   [pairing steps](#connect-for-the-first-time). Check the mic indicator on
   the [connected screen](docs/images/android-client.png) because capture
   may start automatically when you connect.

You can listen to the PC through your phone's speaker, wired headphones, or
Bluetooth headset. The default automatic mic selection can use a connected
Bluetooth headset. Choose **Mic: Phone** for the phone's built-in microphone
or **Mic: Bluetooth** to request the headset mic. If Android cannot select
it, recording can use another input. Verify the route with a mic check
before a call. A Bluetooth microphone can switch
the headset to a hands-free profile with lower playback fidelity. Supported
Android headsets can toggle soft microphone mute with a double-tap gesture.

**Back keeps your session running in 0.4.1.** On the main screen, pressing
Back or using the Back gesture while connecting, pairing or connected sends
the app to the background. Playback and microphone capture can continue,
even with the screen locked. Tap the streaming notification to return.
During pairing or when the notification is unavailable, reopen the app
from Recents or the launcher. To end the session, tap **Disconnect** or
**Stop** in the notification.

Use **App updates** for future upgrades.
See the [Android client documentation](flutter_app/README.md#android-install-and-use)
for the development build and additional details.

## iPhone and iPad

You need iOS/iPadOS 13 or newer (project deployment target), a Mac
with Xcode, Git, Flutter and CMake 3.21+, and an Apple developer signing team
(a Personal Team can be used for local testing).

There is currently **no App Store download, TestFlight release or signed IPA**.
Build and sign the 0.4.1 client from source on a Mac. The simulator build
passed release validation. Physical device behavior still needs testing.

1. Install Xcode and the [Flutter SDK](https://docs.flutter.dev/install),
   and install CMake (for example, `brew install cmake`). Check your setup with
   `flutter doctor -v`.
2. Get a checkout of the current release, prepare Flutter, and open the Xcode
   workspace on the Mac:

   ```bash
   git clone --branch v0.4.1 https://github.com/Zigdon-Code-Factory/audiobridge.git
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
   physical device in Xcode. To install from Terminal, run `flutter devices`
   and use the device ID in this command from the `flutter_app` directory.

   ```bash
   flutter run --release -d DEVICE_ID
   ```

   If prompted, trust the developer certificate under **Settings > General >
   VPN & Device Management**. Personal Team provisioning normally
   expires after seven days. Rebuild and sign again to renew it.
5. Launch **AudioBridge Client** and allow Local Network access. Allow
   Microphone access if you want to return your voice. You can change these
   permissions later in iOS Settings.
6. Tap **Add PC by IP address**, enter your server's local IPv4 address, tap
   **Find PC**, and select the discovered server. iOS probes known IP
   addresses directly. See [find the server IP](#find-the-server-ip-address)
   if you do not know the address.
7. Follow the [first-pair steps](#connect-for-the-first-time). Recent server
   addresses are remembered for subsequent scans. Update the saved address
   if the PC's address changes. Check the mic indicator when you connect.

Choose Auto, Phone (built-in microphone) or Bluetooth mic from the connected
screen. Bluetooth headset audio is managed by iOS and the active route. A
headset mic needs a hands-free-capable connection. The app declares background
audio support, but lock-screen, route recovery and hardware behavior are not
release-certified. Android notification controls and Android headset gestures
do not apply to iOS.

See the [complete iOS build guide](flutter_app/ios/README.md) for signing,
simulator builds, and native troubleshooting. Update by rebuilding and
reinstalling with the same signing identity.

## macOS

The supported arm64 download requires macOS 12 or newer and an Apple Silicon
Mac (M-series chip). The app includes an Intel slice. Intel runtime behavior
has not been release-validated.

1. Download [AudioBridge-Client-macOS-arm64.zip](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/AudioBridge-Client-macOS-arm64.zip).
   Do not download the similarly named macOS **Server** archive unless this
   Mac is the computer sending audio.
2. Verify the archive and extract it in Finder. Move the extracted
   **AudioBridge Client.app** into Applications or another folder you own.
3. Open the app. The current download is non-notarized. Follow macOS's normal
   app-opening/security prompts. Allow Local Network access if requested,
   and grant microphone access if you plan to send your voice.
4. Click **Scan for Servers** or **Add PC by IP address**. Select the PC, then
   follow the [first-pair instructions](#connect-for-the-first-time).
5. Playback uses the Mac's default sound output. To listen through speakers,
   headphones, or AirPods, choose the device in **System Settings > Sound >
   Output**. The **App volume** slider controls the received stream.

The shared UI uses some phone-oriented mic labels. **Mic: Phone** selects a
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

You need a graphical x86-64 Linux desktop, GTK 3, and a working
PulseAudio-compatible audio service (PulseAudio or PipeWire with
`pipewire-pulse`). The released versions are distro-specific.

1. Download the client archive matching your Linux installation:

   | Distribution | Download |
   | --- | --- |
   | Ubuntu 24.04 x64 | [audiobridge-client-ubuntu-24.04-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/audiobridge-client-ubuntu-24.04-x64.tar.gz) |
   | Debian 12 x64 | [audiobridge-client-debian-12-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/audiobridge-client-debian-12-x64.tar.gz) |
   | Arch Linux x64 | [audiobridge-client-arch-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/audiobridge-client-arch-x64.tar.gz) |

2. Install missing runtime packages for your distribution. Run `pactl info`
   to check the desktop audio service.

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
   `data/` and licenses with its executable. Launch as your normal desktop user.
4. Click **Scan for Servers**. If your PC is not listed, choose **Find server
   by IP address**, enter its LAN IPv4 address, and click **Find**. Select
   the server and [complete pairing](#connect-for-the-first-time).
5. Playback uses the default system output. Choose your speakers or headset
   in your desktop sound settings. The Linux microphone starts **off on
   every connection**.

Under **Client microphone source** choose System default, Local
(non-Bluetooth), or Bluetooth. For a Bluetooth microphone, enable the
headset's mic-capable profile in the system sound settings first. Use
**Mute microphone** for soft mute, or click the main Mic button to stop
capture. After changing the default input, stop and restart capture.

To update manually, close the client, replace the complete bundle,
and retain its data under `${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-client/`.
Other distributions and ARM64 require a compatible source build. See the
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
4. Wait for the connected screen and check the microphone status. For
   listening only, keep microphone permission off or stop capture. Android,
   iOS and macOS may start or resume capture automatically.
5. Play a sound through the server's selected source and listen on the
   client. Every server starts new pairings at **Read only**. This allows
   listening, local controls and eligible mic return. The server owner can
   [grant Admin](SERVER_GETTING_STARTED.md#manage-devices-and-permissions)
   for video, media controls and supported PC settings.

Up to eight clients can listen independently over encrypted connections.
Playback is not synchronized across devices. The first connection owns mic return.

### Find the server IP address

Find the active network interface's local **IPv4 address** on the computer
running the server.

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
  check both if sound is quiet. The speaker button mutes only your playback.
- Use your device's sound settings to choose a speaker or headphones. If
  multiple devices connect, they can each adjust their own volume/mute.
- Tap the latency indicator for a **Latency Breakdown**. It provides an
  estimate of network, capture and playback delays.
- If sound cuts out on Wi-Fi, try 20–40 ms under
  **Audio I/O > Stream tuning > Playback buffer** on Windows/Linux or
  **Jitter Buffer** on macOS. More buffering can smooth out dropouts and
  adds delay.

## Use your microphone for calls

The first connected client gets exclusive mic return, even with **Read only**
access. If you see **Mic on first phone** or **Mic on another client**,
disconnect the client that owns the mic to pass it to the next oldest
connection. Muting the mic keeps it assigned to the same client.

1. On a Windows/Linux server, turn off **Audio I/O > Use a PC microphone**
   to use the client's mic. Configure the destination on the sending computer.

   | Server platform | Calling application's microphone |
   | --- | --- |
   | Windows | Set the server destination to **CABLE Input** and choose **CABLE Output** in the calling app. See [VB-CABLE and the optional driver](SERVER_GETTING_STARTED.md#windows-microphone-routing). |
   | Linux | Choose **AudioBridge Microphone** on the server and in the calling app. See [Linux call routing](SERVER_GETTING_STARTED.md#linux-microphone-routing). |
   | macOS | The server plays mic audio through its default output. Use a [separate virtual route](SERVER_GETTING_STARTED.md#macos-microphone-routing) to feed your calling app. |

2. On the client, allow microphone access and choose a mic source. Check the
   status before tapping **Mic Off** to start or **Mic On** to stop capture.
   Linux starts with capture off on every connection.
3. Speak and check your calling app's input meter. Use headphones and keep
   mic audio out of the playback source the server sends back to you.

Soft mute keeps capture open. On Linux, use **Mute microphone** for silence
or the main mic button to stop capture. On Android, iOS and macOS, **Mic Off**
can also mean muted. If the status says **Microphone muted**, the first tap
unmutes. Use **Disconnect** to end the session without unmuting.
**Soft mute does not carry over to the next session.** An open mic can
resume live on reconnect. To keep listening without sharing your mic,
disable the client's microphone permission before reconnecting.

## Watch a window or display

1. Connect to the server. Ask its owner to grant your device **Admin** and
   check **Video sharing** in the main server window. See the
   [server setup and permissions](SERVER_GETTING_STARTED.md#share-a-window-or-display).
2. On the connected client, choose **Watch a PC window** and select a window
   or **Entire display** in the [source list](docs/images/android-window-picker.png).
   Audio continues from the server's selected source.
3. Open **Video options** to adjust quality and frame rate or turn on
   **Show latency**. Try **Data saver** on busy Wi-Fi. **Keep in view**
   can move a window or bring it to the front on the sending computer.
4. To stop watching, use Back to exit full screen, return to the window list
   and leave the viewer. Your audio session stays connected.

For input, the server owner must also enable **Allow remote control**.
Choose **Use as touchpad** in the viewer. On a phone or tablet, slide to
move, tap to click and slide two fingers to scroll. On a desktop, move and
click over the picture. For games, connect a supported USB or Bluetooth
controller to the client and keep the viewer active. Windows and Linux
servers can receive controller input automatically while you watch, even
with touchpad mode off.

## Reconnect, disconnect, and update

- Next time, choose the PC under **Recent** or scan again. A remembered valid
  pairing reconnects without another code approval. Repeat pairing if it has
  been revoked or expired. Approve only matching codes.
- Use **Disconnect** on the connected screen to stop playback, video and
  microphone return. On Android, Back on the main screen leaves the session
  running. Tap **Stop** in the streaming notification to disconnect.
- If you see **Shutdown not confirmed**, audio or the mic may still be on.
  Choose **Stop audio and retry disconnect**. If that fails, quit the Mac
  or Linux client, close the iOS app from the app switcher, or force stop
  AudioBridge Client from Android app settings.
- Android can update with **App updates**. macOS and Linux clients are
  updated manually by replacing the app/bundle with a newer release.
  Update iOS/iPadOS by rebuilding and signing with the same identity.
  Keep app settings, identity and saved pairing data separate from runtime
  files. See [update and data retention instructions](UPDATING.md).

## Troubleshooting

| What you see | What to check |
| --- | --- |
| No servers found | Check the trusted LAN, UDP 4011, guest isolation, VPN settings and Apple Local Network access. Use the [server IPv4 address](#find-the-server-ip-address) on iOS, macOS or Linux. For the first Android scan, allow local broadcasts. |
| Pairing code expired or did not match | Cancel/deny and reconnect. Approve only when both screens display the same code. |
| Server found but connection fails or drops | Check UDP 4012, available receiver slots and the [server disconnect log](SERVER_GETTING_STARTED.md#updates-and-troubleshooting). Update both apps. If pairing expired, compare a fresh code. |
| Connected but silent | Play a known audio source on the PC, check the capture source and server meter, then check client App volume, mute, system volume and selected output device. |
| Choppy audio or high delay | Check Wi-Fi quality/congestion and system load. On Windows/Linux, try a higher jitter target for dropouts or a lower one for excess buffering when the link is stable. |
| Bluetooth playback sounds muffled | The Bluetooth mic may have selected a hands-free route. Try the built-in mic or turn off mic return and reselect the normal headset output. |
| Mic unavailable or waiting for input | Check microphone ownership, OS permission, selected input source/profile and device connection. Stop/start capture or disconnect/reconnect after fixing the input. |
| Call app cannot hear the mic | Verify the server mic-return destination, local PC mic passthrough setting, virtual audio route, and the calling application's chosen recording input. |
| PC settings or media buttons disabled | Check [Admin access](SERVER_GETTING_STARTED.md#manage-devices-and-permissions) and wait for current permission status. Mac servers support Spotify and Music controls. Change Mac audio settings on the Mac. |
| Watch button missing or disabled | Check **Video sharing**, Admin access and [server capture requirements](SERVER_GETTING_STARTED.md#share-a-window-or-display). Up to two clients can watch at once. |
| Picture works but input does not | Keep the viewer active, check **Allow remote control** and enable **Use as touchpad** for mouse input. Check the server's controller requirements. |
| Android APK will not install | Check Android version, installer permission and signing identity. Uninstalling the app can erase pairings and settings. |
| Mac client will not open or iOS app expired | Check the OS/architecture requirements and normal Apple signing prompts. Personal Team iOS builds require periodic re-signing. |
| Linux client will not launch | Run `bundle/audiobridge-client` from Terminal for errors, check that the whole matching distro bundle is intact and that GTK 3/libpulse and the PulseAudio-compatible service are available. |

### Verify a downloaded file

Download the release's [`SHA256SUMS.txt`](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/SHA256SUMS.txt)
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
manifest entry, discard the file and download it again from the official
release. The manifest checks file integrity against that release.
