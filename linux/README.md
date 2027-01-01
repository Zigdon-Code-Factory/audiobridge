# AudioBridge Linux streaming server

AudioBridge Server 0.4.1 sends Linux desktop audio and optional video to
Android, iOS, macOS and Linux clients. For setup on the listening device,
see the [client guide](../GETTING_STARTED.md) or the
[Linux receiver](../flutter_app/linux/README.md). The
[online server guide](https://github.com/Zigdon-Code-Factory/audiobridge/blob/master/SERVER_GETTING_STARTED.md#linux)
covers installation and first pairing.

## Run a release bundle

Download the x64 archive for your distribution and `SHA256SUMS.txt` from the
[0.4.1 release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1).
Library versions vary by distribution. Arch users may need to rebuild after
a system upgrade.

| Desktop | Server archive |
| --- | --- |
| Ubuntu 24.04 | `audiobridge-server-ubuntu-24.04-x64.tar.gz` |
| Debian 12 | `audiobridge-server-debian-12-x64.tar.gz` |
| Arch Linux | `audiobridge-server-arch-x64.tar.gz` |
| Ubuntu 24.04 with [NVIDIA voice processing](#gpu-acceleration) | `audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz` |

In a fresh directory you own, verify the archive before extracting it.
Substitute your filename in this Ubuntu example and continue only if the
checksum command reports `OK`.

```bash
archive=audiobridge-server-ubuntu-24.04-x64.tar.gz
grep -F "  $archive" SHA256SUMS.txt | sha256sum -c -
```

Keep the entire `bundle/` together, including `lib/`, `voice-models/`, licenses
and any hidden files. Launch from a terminal as your regular desktop user.

```bash
tar -xzf "$archive"
./bundle/audiobridge-server
```

Use a graphical session with GTK 3, WebKitGTK 4.1, a session D-Bus and
either PulseAudio or PipeWire with `pipewire-pulse`. Check the existing
service with `pactl info`. Debian and Ubuntu provide `pactl` in
`pulseaudio-utils`, Arch in `libpulse`. Install any missing runtime libraries.

| Distribution | Packages |
| --- | --- |
| Ubuntu 24.04 | `libgtk-3-0t64 libwebkit2gtk-4.1-0 libpulse0 libcurl4t64 libarchive13t64 libjson-glib-1.0-0 libx11-6 libxcomposite1 libxrandr2 libxfixes3 libxext6 libxtst6 ca-certificates` |
| Debian 12 | `libgtk-3-0 libwebkit2gtk-4.1-0 libpulse0 libcurl4 libarchive13 libjson-glib-1.0-0 libx11-6 libxcomposite1 libxrandr2 libxfixes3 libxext6 libxtst6 ca-certificates` |
| Arch | `gtk3 webkit2gtk-4.1 libpulse curl libarchive json-glib libx11 libxcomposite libxrandr libxfixes libxext libxtst ca-certificates` |

## Pair and stream audio

1. Open the server. Under **Audio I/O**, choose system audio (a playback
   monitor) or a recording device and select the source. The system default
   follows desktop sound-routing changes.
2. For listening only, leave microphone permission off on Android, iOS
   and macOS clients. They can start sending mic audio when you connect.
   For calls, [choose a microphone destination](#microphone-return) first.
3. On the same trusted LAN, allow inbound UDP **4011** for discovery and
   **4012** for the encrypted session. Scan from the client, select the PC
   and approve the request on the PC only if all six digits match. Check
   the client's mic indicator.
4. Under **Stream tuning**, start with the defaults of 48 kHz stereo raw
   PCM, 2.5 ms packets and a 10 ms playback buffer. Try low-delay Opus to
   reduce bandwidth. Packet durations are 2.5, 5, 10 and 20 ms. Increase
   the buffer if audio breaks up. Up to eight receivers can listen at once,
   each with independent playback timing.

### Microphone return

1. Under **Audio I/O**, select **AudioBridge Microphone** as the microphone
   destination and choose it as the input in the calling app. Check the
   app's input meter. A playback destination sends the mic to speakers or
   headphones. Keep it out of the captured output to prevent feedback.
2. Choose which microphone to send to the destination.
   - **Client mic.** Leave **Use a PC microphone** off and enable the first
     connected client's mic. When it disconnects the longest-connected
     remaining client takes over. **Read only** clients are eligible.
   - **PC mic.** Select a local source and enable **Use a PC microphone**.
     This replaces client mic audio. The server remembers the choice,
     retries a lost device and accepts client mic audio during the outage.
3. In **Audio Processing**, choose the model and processor, adjust noise
   removal, low cut, gate and makeup gain, then record a sample to compare
   original and processed audio.

If the virtual mic is missing, check `pactl list short sources` while the
server runs. The sound service must allow `module-null-sink` and
`module-remap-source`. Manage Bluetooth profiles in desktop sound settings.

## Video sharing and remote input

New clients start as **Read only**. In **Devices**, grant **Admin** only to
trusted clients. They can change PC audio settings, control playback in
MPRIS-compatible players and watch video when sharing is enabled.

- **Video sharing** starts on. Up to two Admin clients can
  [watch a window or display](../GETTING_STARTED.md#watch-a-window-or-display)
  over the existing session. Turning it off stops video, blocks
  source listing and disables remote input while audio continues. The
  server saves this choice across restarts.
- Use an X11 session for full display capture and XTest mouse control.
  **Keep in view** relies on the window manager for raising and positioning
  windows. Restore minimized windows if video pauses. On Wayland, only
  XWayland windows are available. Native Wayland windows, whole displays
  and mouse control are unavailable.
- **Allow remote control** under **Devices** starts off. Enabling it lets
  every Admin viewer move, click and scroll with the PC's pointer in the
  watched target or connect a virtual Xbox 360 controller. Controller events
  go to the Linux input system. Check this switch before turning video
  sharing back on. The server remembers both settings separately.

### Optional controller access

Check `test -w /dev/uinput && echo ready` as your desktop user. If the
device is missing, load it with `sudo modprobe uinput`. On a system using
systemd-logind, an administrator can grant the active local user access by
adding this line to `/etc/udev/rules.d/60-uinput.rules`.

```text
KERNEL=="uinput", SUBSYSTEM=="misc", OPTIONS+="static_node=uinput", TAG+="uaccess"
```

Run `sudo udevadm control --reload && sudo udevadm trigger /dev/uinput`,
then check write access again. This permission lets any process running as
that user create input devices. Avoid broad `input` group access, which can
also expose keyboard events. The client receives a notice if access fails.

## Connection troubleshooting

- **No server found.** Check guest Wi-Fi isolation, VPN routing and both
  UDP ports. On iOS, macOS or Linux clients, enter the PC's LAN IPv4 address
  from `ip -4 addr` in the direct-IP field. Direct discovery still uses
  UDP 4011. Keep these ports local to the trusted network.
- **Unexpected disconnect.** Check the terminal for `[NET]` messages.
  `CTRL_DISCONNECT` means the client ended the session. A five-second
  timeout means the server stopped receiving packets. For timeouts or
  `dropped after 5 DTLS send errors`, check client sleep, Wi-Fi and firewall rules.
  Network equipment decides whether to honor Linux DSCP EF prioritization.
- **Pairing fails.** Check `[DTLS]` handshake messages and the device list.
  Revoked devices and those unused for over 30 days need fresh pairing.
  Compare the new code before approving. See [client troubleshooting](../GETTING_STARTED.md#troubleshooting).

## Build from source

Run from the repository root with a C++17 compiler, Git, Python 3 and
internet access. The project declares CMake 3.20 as its minimum. Use 3.24+
for the bundled runtime's `DOWNLOAD_EXTRACT_TIMESTAMP` option. Python prepares
models and runs the parity audit. The installed server runs without it.

### Debian and Ubuntu

```bash
sudo apt update
sudo apt install ca-certificates build-essential cmake nasm ninja-build pkg-config git python3 \
  libpulse-dev libgtk-3-dev libwebkit2gtk-4.1-dev libcurl4-openssl-dev \
  libarchive-dev libjson-glib-dev libx11-dev libxcomposite-dev \
  libxrandr-dev libxfixes-dev libxext-dev libxtst-dev
```

### Arch Linux

```bash
sudo pacman -Syu --needed ca-certificates base-devel cmake nasm ninja pkgconf git python \
  libpulse gtk3 webkit2gtk-4.1 curl libarchive json-glib \
  libx11 libxcomposite libxrandr libxfixes libxext libxtst
```

### Configure and run

For the full test suite, install the [test dependencies](#verification) before configuring.

```bash
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build --parallel
./linux/build/audiobridge-server
```

The build fetches Opus 1.5.2, mbedTLS 3.6.2, webview 0.12.0, Cisco OpenH264
2.7.0 (compiled statically) and the SHA-256-pinned ONNX Runtime
1.24.4 CPU library. It uses the same pinned voice
models and notices as Windows, including the two OpenAL Tiny checkpoints,
FastEnhancer OpenAL, v5 and GarbleRestoreNet. The default bundled runtime is
x64. Other architectures require a compatible external ONNX Runtime.

On x64, `nasm` enables OpenH264 assembly optimizations. Without it CMake
builds the slower portable encoder. OpenH264 uses a BSD license. Cisco's
H.264 patent fee arrangement covers Cisco-distributed binaries only.
AudioBridge builds the encoder from source.

### GPU acceleration

The optional Ubuntu CUDA bundle accelerates voice processing. Video still
uses the bundled OpenH264 software encoder. For NVIDIA, install a compatible
driver and the [CUDA and cuDNN libraries](https://onnxruntime.ai/docs/execution-providers/CUDA-ExecutionProvider.html#requirements)
for ONNX Runtime 1.24.4. To build it locally, use a separate build directory.

```bash
cmake -S linux -B linux/build-cuda -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DAUDIOBRIDGE_ORT_VARIANT=cuda
cmake --build linux/build-cuda --parallel
```

For AMD, supply a compatible
ROCm- or MIGraphX-enabled ONNX Runtime build via
`-DAUDIOBRIDGE_ORT_ROOT=/path/to/onnxruntime` (headers in `include/`,
shared libraries in `lib/`). Device enumeration requires both a provider
and a usable GPU. Select CPU again if GPU initialization fails. GPU
utilization requires process-specific DRM engine telemetry.

Release bundles include the GPU-only Inworld Realtime model and its license.
For a local CUDA build, optionally export them after the CUDA configuration
above. Install `python3-venv` on Debian or Ubuntu for this step.

```bash
python3 -m venv linux/build-cuda/model-env
source linux/build-cuda/model-env/bin/activate
python -m pip install torch safetensors onnx
python windows/export_inworld_model.py "$PWD/linux/build/inworld/inworld_realtime_fp16.onnx"
cmake -S linux -B linux/build-cuda \
  -DAUDIOBRIDGE_INWORLD_MODEL="$PWD/linux/build/inworld/inworld_realtime_fp16.onnx" \
  -DAUDIOBRIDGE_INWORLD_LICENSE="$PWD/linux/build/inworld/licenses/inworld-voice-isolator.txt"
cmake --build linux/build-cuda --parallel
```

Measure real-time performance on the target Linux GPU. The in-app model
timings come from Windows benchmarks.

## Settings, releases and updates

The server keeps `audiobridge_settings.txt` and `approved_peers.txt` in
`${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-server/` with private
permissions. Keep this directory when upgrading. The receiver has separate
storage. Legacy server pairings are migrated where available.

Use **App updates** in a user-owned portable CPU bundle with the
`.audiobridge-portable` marker and a writable parent directory. The updater
verifies the matching distro archive against GitHub's SHA-256 digest, stages
the replacement and keeps the previous bundle. For CUDA, external runtimes
and package-managed installations, close the app and [update manually](../UPDATING.md).

To package a local CPU build, adjust the archive name for the build distribution.

```bash
cmake --install linux/build --prefix "$PWD/linux/build/package/bundle" \
  --component AudioBridgeRuntime
tar -C linux/build/package -czf audiobridge-server-ubuntu-24.04-x64.tar.gz bundle
```

## Verification

Install Node.js and `dbus-run-session` before configuring to register all
13 CTest suites. Install `xvfb-run` and `xauth` so capture and input tests
use an isolated X display. Reconfigure and rebuild if you add these later.

| Distribution | CTest packages | Extra packages for the private audio daemon and GUI checks |
| --- | --- | --- |
| Debian and Ubuntu | `nodejs dbus-daemon xvfb xauth` | `pulseaudio pulseaudio-utils` |
| Arch | `nodejs dbus xorg-server-xvfb xorg-xauth` | `pulseaudio mesa` |

Run as a regular user. If the extra packages conflict with your desktop
sound service, use a disposable container as in the
[Linux server workflow](../.github/workflows/linux-server.yml).

```bash
ctest --test-dir linux/build --output-on-failure
bash flutter_app/linux/native/tests/run_virtual_audio_test.sh -- \
  linux/build/linux_audio_routing_test
bash flutter_app/linux/native/tests/run_virtual_audio_test.sh -- \
  xvfb-run -a linux/build/audiobridge-server --smoke-test
bash flutter_app/linux/native/tests/run_virtual_audio_test.sh -- \
  bash linux/tests/run_server_receiver_e2e.sh \
  linux/build/audiobridge-server linux/build/linux_server_receiver_test
```

The audio fixture uses a private sound daemon, virtual input/output devices
and temporary settings. No physical microphone is recorded. For PipeWire
testing, run the following only in a disposable container **without**
`/dev/snd`, with PipeWire, pipewire-pulse and WirePlumber installed.

```bash
bash flutter_app/linux/native/tests/run_pipewire_audio_test.sh \
  linux/build/linux_audio_routing_test
```

See [Linux parity review](PARITY.md) for the Windows baseline comparison,
validation evidence and remaining physical-hardware checks.
