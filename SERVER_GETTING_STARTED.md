# Getting started with AudioBridge Server

Run **AudioBridge Server** on the computer whose sound you want to share.
Run **AudioBridge Client** on the phone, tablet or desktop that will listen.
The server can also accept an eligible client's microphone for calls.

This guide covers the **0.4.0** server release on all three supported server
platforms. Download only the archive that matches your sending computer:

- [Windows](#windows)
- [Linux (Ubuntu, Debian, Arch)](#linux)
- [macOS](#macos)
- [Pair your first client](#pair-your-first-client)
- [Stream audio and tune latency](#stream-audio-and-tune-latency)
- [Set up microphone return for calls](#set-up-microphone-return-for-calls)
- [Manage devices and permissions](#manage-devices-and-permissions)
- [Updates and troubleshooting](#updates-and-troubleshooting)

The server does not run on Android or iPhone/iPad. For receiving audio on
those devices or on a Mac/Linux computer, use the
[client getting-started guide](GETTING_STARTED.md).

## Before you begin

1. Connect the server computer and receiver(s) to the same reachable, trusted
   local network using Wi-Fi or Ethernet. Avoid isolated guest networks.
2. Download the appropriate server archive from the
   [official latest app release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest).
   Verify its SHA-256 against the release's `SHA256SUMS.txt` before extraction.
   See [how to verify a file](GETTING_STARTED.md#verify-a-downloaded-file).
3. Install the server in a user-writable folder, keeping its complete runtime
   together. The standard bundles do not require Flutter, Python or a C++
   development toolchain to run.
4. Install the matching client on each device where you want to hear the
   audio, following the [client guide](GETTING_STARTED.md). Keep the server
   running whenever you want to stream.

## Windows

**Requirements:** Windows 10/11 x64 and Microsoft Edge WebView2 Runtime.
Windows on ARM/32-bit Windows are not supported by the published build.

1. Download [AudioBridge-Server-Windows-x64.zip](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.0/AudioBridge-Server-Windows-x64.zip).
2. In File Explorer, right-click the verified ZIP and choose **Extract All**.
   Extract it into a folder you own, such as `Documents\AudioBridgeServer`.
   Keep `audiobridge-server.exe`, `audiobridge-updater.exe`, DLLs,
   `voice-models/` and license files together. Do not run just the EXE from
   inside the ZIP.
3. If WebView2 is missing, install the
   [official Microsoft Edge WebView2 Evergreen Runtime](https://developer.microsoft.com/en-us/microsoft-edge/webview2/).
   The server release is unsigned; verify the official download before
   responding to any normal Windows app-opening prompt.
4. Launch `audiobridge-server.exe`. If Windows Firewall asks about network
   access, allow it on your trusted **Private** network. No port forwarding
   or internet-facing firewall rule is needed. Run as your ordinary user.
5. Expand **Audio I/O**. Set **Capture** to **System audio** and **Send PC audio**
   to the output used by your game, browser or media player. Alternatively,
   select **Recording device** and choose an input device you want to share.
6. Play a sound on the PC, open the client, and
   [pair it](#pair-your-first-client). Check the PC audio level and client
   volume to confirm the route.

If upgrading from 0.3.0 or earlier, close the old app, back up
`audiobridge_settings.txt` and `approved_peers.txt`, extract the new ZIP into
the existing folder, and launch **`audiobridge-server.exe`** rather than the
old `audiobridge.exe`. Update pinned shortcuts and remove the obsolete binary
after confirming the new version works.

The Windows server does not need a driver for ordinary PC-to-client playback.
For calling applications, configure VB-CABLE or a working optional virtual
microphone as described [below](#windows-microphone-routing). See the
[Windows server guide](windows/README.md) for building from source, runtime
dependencies, firewall guidance and advanced setup.

## Linux

**Requirements:** x64 Linux desktop with GTK 3, WebKitGTK 4.1, session D-Bus,
and a working PulseAudio-compatible audio service (PulseAudio or PipeWire
with `pipewire-pulse`). The release includes distro-specific CPU builds.

1. Download the server archive matching your distribution:

   | Distribution | Download |
   | --- | --- |
   | Ubuntu 24.04 x64 | [audiobridge-server-ubuntu-24.04-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.0/audiobridge-server-ubuntu-24.04-x64.tar.gz) |
   | Debian 12 x64 | [audiobridge-server-debian-12-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.0/audiobridge-server-debian-12-x64.tar.gz) |
   | Arch Linux x64 | [audiobridge-server-arch-x64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.0/audiobridge-server-arch-x64.tar.gz) |

   Start with the CPU bundle. An optional
   [Ubuntu 24.04 CUDA server](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.0/audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz)
   requires compatible NVIDIA hardware, drivers and CUDA/cuDNN libraries;
   it is not needed for basic streaming or CPU voice cleanup.
2. Install any missing runtime packages for your distribution. You do not
   need the full build dependencies to run the release:

   | Distribution | Runtime packages |
   | --- | --- |
   | Ubuntu 24.04 | `sudo apt install libgtk-3-0t64 libwebkit2gtk-4.1-0 libpulse0 libcurl4t64 libarchive13t64 libjson-glib-1.0-0 ca-certificates pulseaudio-utils` |
   | Debian 12 | `sudo apt install libgtk-3-0 libwebkit2gtk-4.1-0 libpulse0 libcurl4 libarchive13 libjson-glib-1.0-0 ca-certificates pulseaudio-utils` |
   | Arch Linux | `sudo pacman -Syu --needed gtk3 webkit2gtk-4.1 libpulse curl libarchive json-glib ca-certificates` |

   Watching windows from a client needs an X11 session on this computer, and
   controllers need access to `/dev/uinput`; see the
   [Linux server guide](linux/README.md).

   Run `pactl info` from your desktop session to check the existing sound
   service. If it is unavailable, follow your distro's PulseAudio/PipeWire
   setup instructions; do not install competing audio daemons.
3. Verify and extract the entire archive. For example, with the Ubuntu CPU
   archive in your current directory:

   ```bash
   mkdir -p "$HOME/AudioBridgeServer"
   tar -xzf audiobridge-server-ubuntu-24.04-x64.tar.gz -C "$HOME/AudioBridgeServer"
   "$HOME/AudioBridgeServer/bundle/audiobridge-server"
   ```

   Substitute the Debian/Arch filename as appropriate. Keep the complete
   `bundle/`, including `lib/`, `voice-models/`, licenses and the portable
   marker. Run it from your graphical desktop as your normal user, not root.
4. If a firewall is configured, allow UDP 4011 and 4012 from the trusted LAN.
   In **Audio I/O**, set **Capture** to **System audio** and select the output
   your application plays to. This captures the playback monitor source.
   Choose **Recording device** instead to share a recording input.
5. Play audio on the PC, open a client and [pair it](#pair-your-first-client).
   For calls, the server can create a virtual **AudioBridge Microphone**
   source via your existing sound service; no Windows driver is necessary.

The official CPU portable bundle supports **App updates**. CUDA/custom and
package-managed installations update manually. Other distributions, CPU
architectures and GPU providers need compatible builds; see the
[Linux server guide](linux/README.md) for source builds, optional CUDA/AMD
provider setup, runtime dependencies and validation.

## macOS

**Requirements:** an Apple Silicon Mac for the published native arm64 server.
No Intel Mac release has been validated/published. The server has a smaller
feature set than Windows/Linux, including default-input capture rather than
automatic system playback loopback.

1. Download [AudioBridge-Server-macOS-arm64.tar.gz](https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.4.0/AudioBridge-Server-macOS-arm64.tar.gz).
   The similarly named macOS **Client** ZIP is the receiver; use the server
   archive when this Mac is the sending computer.
2. Verify and extract the download into a folder you own. The archive
   contains the server executable at its root, rather than `bundle/`.
   For example, from the directory containing the download:

   ```bash
   mkdir -p "$HOME/AudioBridgeServer"
   tar -xzf AudioBridge-Server-macOS-arm64.tar.gz -C "$HOME/AudioBridgeServer"
   cd "$HOME/AudioBridgeServer"
   ```

   It is a non-notarized download. Follow normal macOS
   app-opening/security prompts; do not disable system security globally.
   No root access is required.
3. The server captures the **default input** selected in System Settings >
   Sound > Input. Choose the source before starting the server. If you just
   want to stream a physical microphone, select it directly. To send system
   playback, you need an installed virtual audio loopback device; configure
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
5. Keep the server running, allow local LAN traffic if required and pair a
   client. Play the sound into the selected input route to verify reception.

macOS currently sends fixed 10 ms Opus audio and does not offer the
Windows/Linux PCM/frame controls, working remote PC settings,
shared voice cleanup or verified in-app updates. To update, close the server,
replace its executable and preserve the adjacent `approved_peers.txt` and
`audiobridge_settings.ini` files. Watching Mac windows needs macOS 12.3 or newer
and the **Screen Recording** permission; controlling the mouse and **Keep in
view** need **Accessibility**, both in System Settings > Privacy & Security.
See the [macOS server guide](mac/README.md) for source builds and limitations.

## Pair your first client

1. With the server open, start **AudioBridge Client** on your receiver and
   choose **Scan for Servers**. On iPhone/iPad, add the server's address
   manually. Linux/macOS clients can also discover a known server by IP.
   See [find the server IPv4 address](GETTING_STARTED.md#find-the-server-ip-address).
2. Select the discovered server. A six-digit pairing code appears on the
   client and the server. On Windows/Linux, open **Review pairing** if the
   request is not visible.
3. Compare every digit on both devices. Approve using **Codes match · approve**
   (the Mac server has an equivalent approve button) only if the codes match.
   Deny unknown or mismatching requests. Expired requests need a fresh attempt.
4. When connected, play a known sound into the server capture source. The
   client should display its connected screen and play the audio. Check
   the server's receiver count/stream status and the client's app volume.

Each receiver uses its own authenticated encrypted connection. There can be
up to eight active/pending receivers, with one shared stream configuration;
their sound is not sample-synchronized. The first connected receiver owns
mic return, and the next oldest takes over if it disconnects.

## Stream audio and tune latency

On Windows/Linux, use **Audio I/O > Stream tuning**. Start with the defaults
before experimenting:

| Setting | When to change it |
| --- | --- |
| **Audio format — Raw PCM** (default) | For a reliable local network and no codec lookahead. Stereo PCM uses more bandwidth than Opus. |
| **Audio format — Opus** | Lower bandwidth for a network with limited capacity or multiple receivers; adds codec processing/delay. |
| **Packet duration — 2.5 ms** (default) | Small capture/encoding quantum for low latency; other options are 5, 10 and 20 ms. |
| **Playback buffer — 10 ms** (default) | Raise gradually (try 20–40 ms) for bursty Wi-Fi/dropouts; reduce only if the connection stays stable. The server slider covers 0–100 ms, while the supported setting/protocol range extends to 150 ms. |

The server capture source and stream tuning apply to all receivers. Their
own playback volume and mute are independent. Actual latency depends on
capture, device buffers, codec and network scheduling; the client latency
breakdown is an estimate, not a guaranteed end-to-end delay.

## Set up microphone return for calls

To hear someone's PC through your client without sending your own microphone,
leave mic return off. Android/iOS/macOS may begin capture when eligible, so
check the client's mic status at connection time. Linux clients start with
mic return off on each connection.

### Windows microphone routing

1. For Discord, Zoom, Teams or games, install
   [VB-CABLE from its official vendor](https://vb-audio.com/Cable/) if you
   do not already have a working virtual microphone. Install normally with
   any required Windows restart, then restart AudioBridge.
2. In **Audio I/O**, keep the PC playback device under **Send PC audio**.
   Under **Microphone destination**, select **CABLE Input** (the virtual
   cable playback device). Turn **Use a PC microphone** off if you want
   the receiver's mic instead of the server computer's physical mic.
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
   **AudioBridge Microphone** under **Microphone destination**.
2. Select **AudioBridge Microphone** as the recording/input source in the
   calling application. Keep its playback device set to the actual system
   playback sink being shared, not the microphone bus.
3. Enable the client's microphone and speak. Verify the input meter in the
   calling app. If the virtual source is unavailable, check the audio service
   and session permissions rather than installing a separate kernel driver.

### macOS microphone routing

The Mac server renders returned mic audio into the default output; it does
not expose a built-in virtual microphone. For calls, use separate virtual
audio routing that exposes this mic signal as an input to the calling app
without feeding it back into the server's captured default input. Use the
[macOS routing guide](mac/README.md#audio-routing-and-pairing) before enabling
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
  model (DeepFilterNet3); check real-time timing/overload feedback before
  moving to a heavier model or a GPU. Windows can use DirectML; on Linux the
  standard bundle is CPU-only and optional provider builds need compatible
  hardware. Windows hardware benchmark rankings are not Linux benchmarks.
- Use **Fine-tune audio & gate** to adjust level after cleanup, rumble removal
  and speech gate settings. Use **Record sample** to capture up to 10 seconds
  and listen to **Original** and **Processed**. Samples stay in memory until
  the server closes, and playback uses the PC's default output. Noise
  removal is not echo cancellation.

See the [voice processing guide](windows/VOICE_EFFECTS.md) for model and
performance tradeoffs.

## Manage devices and permissions

On Windows/Linux, expand **Devices** (or click **Devices & access**) to see
paired clients, their connection status and access level. Every new pairing
is **Read only**: the client can listen, control its local playback and use
eligible mic return. Grant **Admin** only to trusted devices that need to
change server audio settings, toggle local mic passthrough, or operate PC
media controls, or watch its windows. Roles can be changed or revoked on the
server, on a Mac under **Devices & Access**. Using the mouse in a watched window
needs **Allow remote control** there as well; it is off by default.

To end a session, disconnect on the client, or close the server to stop all
streams. Remove a saved pairing on the server to revoke that client's future
access. With a valid saved pairing, the client can reconnect without comparing
a new code; removed/expired pairings need approval again.

## Updates and troubleshooting

| Server | Updating and keeping settings |
| --- | --- |
| Windows | **App updates** for 0.3.1+; manual ZIP upgrade from older versions. Keep `audiobridge_settings.txt` and `approved_peers.txt` beside the executable. |
| Linux | **App updates** for official user-owned portable CPU bundles; manual bundle replacement for CUDA/custom or package-managed installations. Keep `${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-server/`. |
| macOS | Close the server, manually replace the downloaded executable, and keep `approved_peers.txt` and `audiobridge_settings.ini` in the same directory. |

Always keep pairing files private; they contain authentication credentials.
Back up settings and pairings before replacing files. See [update and data
retention instructions](UPDATING.md).

| What you see | What to check |
| --- | --- |
| Server fails to open | Extract the complete matching archive. Windows needs WebView2 and bundled DLLs; Linux needs GTK/WebKitGTK/libpulse and a working desktop session/audio service; macOS requires the matching Apple Silicon build and normal OS approval/input permission. |
| Client cannot find this PC | Confirm the server is running and UDP 4011/4012 are reachable on the trusted LAN. Check firewall scopes, guest isolation and VPN local-network settings. iOS adds the server IPv4 manually; macOS/Linux clients can also use direct IP. |
| Pairing request missing | Check **Review pairing** or the server pairing area. If an earlier request expired or slots are occupied, retry after an available slot opens. Approve only matching codes. |
| Connected but no audio | Check the capture source and whether the PC app is actually playing into it. With macOS verify the default input/virtual loopback. Check app and system volume/mute on the receiver. |
| Playback drops out | Improve LAN/Wi-Fi quality, reduce contention, try Opus or increase the Windows/Linux playback buffer. Check capture/processor overload. |
| Client mic is silent | Check mic permission, source, first-receiver eligibility, **Use a PC microphone**, destination availability and calling app input. |
| Echo or feedback | Use headphones, and remove the microphone return bus from the server's captured output or mic input. On macOS use separate virtual routes or disable mic return. |
| Voice effects unavailable or overloaded | Restore the complete model/runtime bundle, restart the server, select a working CPU model or compatible provider, and check readiness. The server can pass unprocessed mic audio if effects fail. |
| PC media controls disabled | Grant Admin to a trusted client on Windows/Linux if needed; an MPRIS-capable media application is required on Linux. The current Mac server does not advertise remote control permissions. |

For receiver-specific setup problems, see the
[client troubleshooting guide](GETTING_STARTED.md#troubleshooting). For source
builds and release verification, see the [platform server guides](README.md#choose-your-app)
and [regression tests](tests/README.md).
