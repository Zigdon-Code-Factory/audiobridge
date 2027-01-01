# Getting started with AudioBridge Server

Run **AudioBridge Server** on the computer whose sound you want to share.
Run **AudioBridge Client** on the phone, tablet or desktop that will listen.
The server can also accept a client's microphone for calls, share a window
or display and let trusted viewers control the mouse or use a game controller.

This guide covers the **0.4.1** server release on all three supported server
platforms. Download only the archive that matches your sending computer:

- [Windows](#windows)
- [Linux (Ubuntu, Debian, Arch)](#linux)
- [macOS](#macos)
- [Pair your first client](#pair-your-first-client)
- [Stream audio and tune latency](#stream-audio-and-tune-latency)
- [Set up microphone return for calls](#set-up-microphone-return-for-calls)
- [Manage devices and permissions](#manage-devices-and-permissions)
- [Share a window or display](#share-a-window-or-display)
- [Updates and troubleshooting](#updates-and-troubleshooting)

The server does not run on Android or iPhone/iPad. For receiving audio on
those devices or on a Mac/Linux computer, use the
[client getting-started guide](GETTING_STARTED.md).

## Before you begin

1. Connect the server computer and receiver(s) to the same reachable, trusted
   local network using Wi-Fi or Ethernet. Avoid isolated guest networks.
   Allow inbound UDP **4011** for discovery (including direct IP) and **4012**
   for the encrypted audio, video and control session. Limit firewall access
   to your trusted LAN. No port forwarding is needed.
2. Download the appropriate server archive from the
   [official 0.4.1 release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1).
   Verify its SHA-256 against the release's `SHA256SUMS.txt` before extraction.
   See [how to verify a file](GETTING_STARTED.md#verify-a-downloaded-file).
3. Install the server in a user-writable folder, keeping its complete runtime
   together. The standard bundles do not require Flutter, Python or a C++
   development toolchain to run.
4. Install the matching client on each device where you want to hear the
   audio, following the [client guide](GETTING_STARTED.md). Keep the server
   running whenever you want to stream.
5. **Before pairing**, leave client microphone permission off for listening
   only. Android, iOS and macOS can start sending audio automatically.
   For calls, [set up the return route](#set-up-microphone-return-for-calls)
   before granting microphone access.

## Windows

You need Windows 10/11 x64 and Microsoft Edge WebView2 Runtime.
Windows on ARM/32-bit Windows are not supported by the published build.

1. Download [AudioBridge-Server-Windows-x64.zip](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/AudioBridge-Server-Windows-x64.zip).
2. In File Explorer, right-click the verified ZIP and choose **Extract All**.
   Extract it into a folder you own, such as `Documents\AudioBridgeServer`.
   Keep `audiobridge-server.exe`, `audiobridge-updater.exe`, DLLs,
   `voice-models/` and license files together. Do not run just the EXE from
   inside the ZIP.
3. If WebView2 is missing, install the
   [official Microsoft Edge WebView2 Evergreen Runtime](https://developer.microsoft.com/en-us/microsoft-edge/webview2/).
   The server release is unsigned. Verify the official download before
   responding to any normal Windows app-opening prompt.
4. Launch `audiobridge-server.exe`. If Windows Firewall asks about network
   access, allow it on your trusted **Private** network. Run as your ordinary user.
5. Expand **Audio I/O** in the [server window](docs/images/windows-server.png).
   Set **Capture** to **System audio** and **Send PC audio**
   to the output used by your game, browser or media player. Alternatively,
   select **Recording device** and choose an input device you want to share.
6. Check **Microphone destination**. Windows can play the returned microphone
   through the default speakers. Capturing those same speakers can send your
   voice to every listener and cause feedback. For calls, select a
   [separate destination](#windows-microphone-routing).
7. Play a sound on the PC, open the client, and
   [pair it](#pair-your-first-client). Check the PC audio level and client
   volume to confirm the route.

If upgrading from 0.3.0 or earlier, close the old app, back up
`audiobridge_settings.txt` and `approved_peers.txt`, extract the new ZIP into
the existing folder, and launch **`audiobridge-server.exe`**. Update pinned
shortcuts and remove the old `audiobridge.exe` after confirming the new
version works.

The Windows server does not need a driver for ordinary PC-to-client playback.
For calling applications, configure VB-CABLE or a working optional virtual
microphone as described [below](#windows-microphone-routing). See the
[Windows server guide](windows/README.md) for building from source, runtime
dependencies, firewall guidance and advanced setup.

## Linux

You need an x64 Linux desktop with GTK 3, WebKitGTK 4.1, session D-Bus,
and a working PulseAudio-compatible audio service (PulseAudio or PipeWire
with `pipewire-pulse`). The release includes distro-specific CPU builds.

1. Download the server archive matching your distribution:

   | Distribution | Download |
   | --- | --- |
   | Ubuntu 24.04 x64 | [audiobridge-server-ubuntu-24.04-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/audiobridge-server-ubuntu-24.04-x64.tar.gz) |
   | Debian 12 x64 | [audiobridge-server-debian-12-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/audiobridge-server-debian-12-x64.tar.gz) |
   | Arch Linux x64 | [audiobridge-server-arch-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/audiobridge-server-arch-x64.tar.gz) |

   Start with the CPU bundle. An optional
   [Ubuntu 24.04 CUDA server](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz)
   requires compatible NVIDIA hardware, drivers and CUDA/cuDNN libraries.
   The CPU bundle handles basic streaming and voice cleanup.
2. Install any missing runtime packages for your distribution. You do not
   need the full build dependencies to run the release:

   | Distribution | Runtime packages |
   | --- | --- |
   | Ubuntu 24.04 | `sudo apt install libgtk-3-0t64 libwebkit2gtk-4.1-0 libpulse0 libcurl4t64 libarchive13t64 libjson-glib-1.0-0 libx11-6 libxcomposite1 libxrandr2 libxfixes3 libxext6 libxtst6 ca-certificates pulseaudio-utils` |
   | Debian 12 | `sudo apt install libgtk-3-0 libwebkit2gtk-4.1-0 libpulse0 libcurl4 libarchive13 libjson-glib-1.0-0 libx11-6 libxcomposite1 libxrandr2 libxfixes3 libxext6 libxtst6 ca-certificates pulseaudio-utils` |
   | Arch Linux | `sudo pacman -Syu --needed gtk3 webkit2gtk-4.1 libpulse curl libarchive json-glib libx11 libxcomposite libxrandr libxfixes libxext libxtst ca-certificates` |

   For [full display sharing and mouse control](#share-a-window-or-display),
   log in to an X11 session on this computer.

   Run `pactl info` from your desktop session to check the existing sound
   service. If it is unavailable, follow your distro's PulseAudio/PipeWire
   setup instructions. Avoid running competing audio daemons.
3. Verify and extract the entire archive. For example, with the Ubuntu CPU
   archive in your current directory:

   ```bash
   mkdir -p "$HOME/AudioBridgeServer"
   tar -xzf audiobridge-server-ubuntu-24.04-x64.tar.gz -C "$HOME/AudioBridgeServer"
   "$HOME/AudioBridgeServer/bundle/audiobridge-server"
   ```

   Substitute the Debian/Arch filename as appropriate. Keep the complete
   `bundle/`, including `lib/`, `voice-models/`, licenses and the portable
   marker. Run it from your graphical desktop as your normal user.
4. If a firewall is configured, allow UDP 4011 and 4012 from the trusted LAN.
   In **Audio I/O**, set **Capture** to **System audio** and select the output
   your application plays to. This captures the playback monitor source.
   Choose **Recording device** to share a recording input.
5. Play audio on the PC, open a client and [pair it](#pair-your-first-client).
   For calls, the server can create a virtual **AudioBridge Microphone**
   source via your existing sound service.

The official CPU portable bundle supports **App updates**. CUDA/custom and
package-managed installations update manually. Other distributions, CPU
architectures and GPU providers need compatible builds. See the
[Linux server guide](linux/README.md) for source builds, optional CUDA/AMD
provider setup, runtime dependencies and validation.

## macOS

The arm64 download targets Apple Silicon Macs running macOS 12.0 or newer.
It captures the Mac's default input. Sharing system playback requires a
virtual loopback device. [Video sharing](#share-a-window-or-display) requires
macOS 12.3 or newer.

1. Download [AudioBridge-Server-macOS-arm64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.1/AudioBridge-Server-macOS-arm64.tar.gz).
   The similarly named macOS **Client** ZIP is for receiving audio.
2. Verify and extract the download into a folder you own. The archive
   contains the server executable at its root.
   For example, from the directory containing the download:

   ```bash
   mkdir -p "$HOME/AudioBridgeServer"
   tar -xzf AudioBridge-Server-macOS-arm64.tar.gz -C "$HOME/AudioBridgeServer"
   cd "$HOME/AudioBridgeServer"
   ```

   It is a non-notarized download. Follow normal macOS
   app-opening/security prompts. Keep system security enabled.
   No root access is required.
3. The server captures the **default input** selected in System Settings >
   Sound > Input. Choose the source before starting the server. If you just
   want to stream a physical microphone, select it directly. To send system
   playback, install a virtual audio loopback device. Configure
   the desired PC/app output to feed that virtual input, and select it as
   the default input. Use Audio MIDI Setup to inspect or configure virtual
   devices and any required multi-output route. The server itself does not
   install a loopback driver or create a virtual system microphone.
4. Run `./audiobridge-server` from the extracted folder in Terminal. Allow
   microphone/input access and Local Network access if prompted. For
   playback-only use, disable microphone return on the client (you can
   also leave its OS microphone permission off). If your default Mac output
   feeds the virtual input, returning the client mic to that same output
   can cause an audio feedback loop. A separate route is needed for calls.
5. [Pair a client](#pair-your-first-client) and play sound into the selected
   input route. Restart the server after changing the default audio devices.

macOS sends Opus audio in fixed 10 ms frames. Use **Jitter Buffer** on the
Mac to adjust playback buffering (0–50 ms, default 10 ms). Admin clients can
control Spotify or Music and watch shared windows. Audio settings are local
to the Mac. The Mac server lacks the Windows/Linux voice cleanup tools.
See the [macOS server guide](mac/README.md) for source builds and limitations.

## Pair your first client

1. Open **AudioBridge Client** and choose **Scan for Servers** on Android,
   Linux or macOS. On iPhone/iPad, choose **Add PC by IP address**, enter
   the [server's local IPv4 address](GETTING_STARTED.md#find-the-server-ip-address)
   and tap **Find PC**. Linux and macOS clients can also search by IP.
2. Select the discovered server. A six-digit pairing code appears on the
   client and the server. On Windows/Linux, open **Review pairing** if the
   request is not visible.
3. Compare every digit on both devices. Approve using **Codes match · approve**
   (the Mac server has an equivalent approve button) only if the codes match.
   Deny unknown or mismatching requests. Expired requests need a fresh attempt.
4. Check the client's microphone status. Android, iOS and macOS may start
   capture automatically. Play a known sound into the server capture source. The
   client should display its connected screen and play the audio. Check
   the server's receiver count/stream status and the client's app volume.

Each receiver uses its own authenticated encrypted connection. Up to eight
active or pending receivers share one audio configuration. Playback is
not synchronized across devices. The first connected receiver owns
mic return, and the next oldest takes over if it disconnects.

## Stream audio and tune latency

On Windows/Linux, use **Audio I/O > Stream tuning**. Start with the defaults
before experimenting:

| Setting | When to change it |
| --- | --- |
| **Audio format — Raw PCM** (default) | For a reliable local network and no codec lookahead. Stereo PCM uses more bandwidth than Opus. |
| **Audio format — Opus** | Saves bandwidth with multiple receivers or limited network capacity. Adds encoding and decoding delay. |
| **Packet duration — 2.5 ms** (default) | Short packets keep latency low. Other options are 5, 10 and 20 ms. |
| **Playback buffer — 10 ms** (default) | Try 20–40 ms for dropouts on busy Wi-Fi. Reduce the buffer only if the connection stays stable. The slider covers 0–100 ms. |

The server capture source and stream tuning apply to all receivers. Their
own playback volume and mute are independent. Actual latency depends on
capture, device buffers, codec and network scheduling. The client latency
breakdown is an estimate.

## Set up microphone return for calls

For listening only, leave microphone permission off on the client or stop
capture. Android, iOS and macOS can start or resume capture automatically.
Linux clients start with the mic off on each connection. See the
[client microphone controls](GETTING_STARTED.md#use-your-microphone-for-calls)
for source selection, mute and switching between receivers.

### Windows microphone routing

1. For Discord, Zoom, Teams or games, install
   [VB-CABLE from its official vendor](https://vb-audio.com/Cable/) if you
   do not already have a working virtual microphone. Install normally with
   any required Windows restart, then restart AudioBridge.
2. In **Audio I/O**, keep the PC playback device under **Send PC audio**.
   Under **Microphone destination**, select **CABLE Input** (the virtual
   cable playback device). Turn **Use a PC microphone** off to use the
   receiver's mic.
3. In the calling app, choose **CABLE Output** as the microphone/recording
   device and your normal PC playback device as its output. Do not choose
   CABLE Input as the speakers or PC-to-client capture source.
4. Enable the eligible client's microphone and speak. Check the server mic
   meter and the calling app's input meter. Listen with headphones and keep
   the returned mic out of the captured PC playback bus to avoid feedback.

Alternatively choose **AudioBridge Microphone** where a working, properly
signed optional driver and service are installed. The release does not install
this prototype and live endpoint certification remains pending. See
[Windows cable routing and effects](windows/VOICE_EFFECTS.md) and
[optional driver status](windows/driver/MICROPHONE.md).

### Linux microphone routing

1. Check `pactl info` and the desktop sound service. In **Audio I/O**, select
   **AudioBridge Microphone** under **Microphone destination**. Turn off
   **Use a PC microphone** to use the receiver's mic.
2. Select **AudioBridge Microphone** as the recording/input source in the
   calling application. Keep its playback device set to the actual system
   playback sink being shared.
3. Enable the client's microphone and speak. Verify the input meter in the
   calling app. If the virtual source is missing, run `pactl list short sources`
   while the server runs and check the [Linux audio setup](linux/README.md).

### macOS microphone routing

The Mac server plays returned mic audio through the default output. It does
not expose a built-in virtual microphone. For calls, use separate virtual
audio routing that exposes this mic signal as an input to the calling app
without feeding it back into the server's captured default input. Use the
[macOS routing guide](mac/README.md#choose-audio-routes-before-launch) before enabling
mic return on a system-audio loopback. For simple playback-only use, leave
client microphone return off.

### Use a local PC microphone or voice cleanup (Windows/Linux)

- If you prefer the microphone plugged into the server PC, turn on **Use a PC
  microphone** and select **PC microphone** under Audio I/O. Its audio goes to
  the same microphone destination through the same processing pipeline,
  replacing the receiver's mic while the local capture is active. Turn it
  off again when you want to use the client's mic.
- Open **Audio Processing** to enable or adjust noise removal, strength,
  voice gate, and model/rendering device. Start with the default working CPU
  model (DeepFilterNet3). Check timing and overload warnings before
  moving to a heavier model or a GPU. Windows can use DirectML. On Linux the
  standard bundle is CPU-only and optional provider builds need compatible
  hardware.
- Use **Fine-tune audio & gate** to adjust level after cleanup, rumble removal
  and speech gate settings. Use **Record sample** to capture up to 10 seconds
  and listen to **Original** and **Processed**. Samples stay in memory until
  the server closes, and playback uses the PC's default output. Noise
  removal is not echo cancellation.

See the [voice processing guide](windows/VOICE_EFFECTS.md) for model and
performance tradeoffs.

## Manage devices and permissions

Open **Devices & access** on Windows/Linux or **Devices & Access** on macOS.
Use the role selector next to each paired device.

- **Read only** is the default for new pairings. The client can listen,
  adjust its own playback and return its mic when eligible.
- **Admin** adds media controls and access to shared video. On Windows/Linux,
  Admins can also change shared audio settings, select a recording source
   and turn on PC microphone passthrough. If no device was chosen, the
   server can use the first eligible input. Passthrough can stay on when
   the client disconnects. Grant this role only to trusted
  devices. Review [device permissions](windows/DEVICE_PERMISSIONS.md) before
  upgrading a client's access.

Use **Disconnect** on the client to end a session and retain the pairing.
On Android, Back on the main screen keeps the session running. **Stop** in
the streaming notification disconnects it. To revoke access, choose
**Remove** then **Remove device** on Windows/Linux or **Revoke pairing** (×)
on macOS. The device must pair again. Quit the server to stop all streams.

## Share a window or display

1. Review the [Admin devices](#manage-devices-and-permissions) and check
   **Video sharing** at the top of the server window. It defaults to **on**
   where supported. All Admins can see shareable window titles, choose a
   window or display and bring windows to the front. Turn sharing off before
   granting Admin if you want to keep your screen private.
2. On the client, select **Watch a PC window** and choose a source. Up to
   two Admin clients can watch at once. Switching windows leaves the audio
   source unchanged. See the [viewer controls](GETTING_STARTED.md#watch-a-window-or-display).
3. For mouse or gamepad input, enable **Allow remote control** under
   **Devices** (macOS **Devices & Access**). It defaults to **off** and
   applies to every Admin viewer. They can move the real pointer and click
   visible controls, including the server's own permission settings.

| Server | Viewing and input requirements |
| --- | --- |
| Windows | Requires Windows Graphics Capture. Install ViGEmBus separately for virtual Xbox 360 controllers. [Windows video setup](windows/README.md#video-sharing-and-remote-input) |
| Linux | Use X11 for whole displays and mouse control. On Wayland, only XWayland windows are available. Controllers need [write access to `/dev/uinput`](linux/README.md#optional-controller-access). |
| macOS | On macOS 12.3+, grant **Screen Recording** under System Settings > Privacy & Security to the server or the terminal launching it. Restart if prompted. Mouse control and **Keep in view** need **Accessibility**. Mac servers cannot emulate game controllers. |

Turn off **Allow remote control** to keep sharing video without mouse or
controller input. Turn off **Video sharing** to stop active video, block
window listing and suspend input while audio continues. The server saves
these switches separately. Check both before sharing again.

## Updates and troubleshooting

| Server | Updating and keeping settings |
| --- | --- |
| Windows | Use **App updates** for 0.3.1+ or a manual ZIP upgrade from older versions. Keep `audiobridge_settings.txt` and `approved_peers.txt` beside the executable. |
| Linux | Use **App updates** for official user-owned portable CPU bundles. Update CUDA, custom or package-managed installations manually. Keep `${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-server/`. |
| macOS | Close the server, manually replace the downloaded executable, and keep `approved_peers.txt` and `audiobridge_settings.ini` in the same directory. |

Keep pairing files private because they contain authentication credentials.
Back up settings and pairings before replacing files. See [update and data
retention instructions](UPDATING.md).

| What you see | What to check |
| --- | --- |
| Server fails to open | Extract the complete matching archive. Check WebView2 and bundled DLLs on Windows, desktop and sound libraries on Linux, and Apple Silicon compatibility and input permission on macOS. |
| Client cannot find this PC | Confirm the server is running and UDP 4011 is reachable on the trusted LAN. Check firewall scope, guest isolation and VPN settings. Enter the [server IPv4 address](GETTING_STARTED.md#find-the-server-ip-address) on iOS, macOS or Linux clients. |
| Server found but connection fails or drops | Check UDP 4012 and receiver capacity. Review the disconnect log below. |
| Pairing request missing | Check **Review pairing** or the server pairing area. If an earlier request expired or slots are occupied, retry after an available slot opens. Approve only matching codes. |
| Connected but no audio | Check the capture source and whether the PC app is actually playing into it. With macOS verify the default input/virtual loopback. Check app and system volume/mute on the receiver. |
| Playback drops out | Check Wi-Fi congestion and CPU load. On Windows/Linux, try Opus or raise **Playback buffer**. On macOS, raise **Jitter Buffer**. |
| Client mic is silent | Check mic permission, source, first-receiver eligibility, **Use a PC microphone**, destination availability and calling app input. |
| Echo or feedback | Use headphones, and remove the microphone return bus from the server's captured output or mic input. On macOS use separate virtual routes or disable mic return. |
| Voice effects unavailable or overloaded | Restore the complete model/runtime bundle, restart the server, select a working CPU model or compatible provider, and check readiness. The server can pass unprocessed mic audio if effects fail. |
| PC media controls disabled | Confirm Admin access and wait for current permission status. Linux requires an MPRIS-capable player. On macOS, open Spotify or Music and allow automation if prompted. |
| Window missing or blank | Check [video sharing requirements](#share-a-window-or-display), restore minimized windows and refresh the list. Protected content may appear black. |
| Video works but mouse or controller does not | Check **Allow remote control**, server permissions and the controller requirements above. For mouse input choose **Use as touchpad** on the client. |

For unexpected disconnects in 0.4.1, look for `[NET] Peer` entries in
`audiobridge.log` beside the Windows executable or in the terminal running
the Linux or Mac server. `CTRL_DISCONNECT` means the client ended the session.
A timeout means the server received no packets for five seconds. Check the
network and whether the client is still running. For `revoked`, confirm
the device was removed from the paired list. A failed save can leave its
pairing intact. See [all four disconnect messages](RELEASE_NOTES.md#fixed-in-041).

For receiver-specific setup problems, see the
[client troubleshooting guide](GETTING_STARTED.md#troubleshooting). For source
builds and release verification, see the [platform server guides](README.md#documentation)
and [regression tests](tests/README.md).
