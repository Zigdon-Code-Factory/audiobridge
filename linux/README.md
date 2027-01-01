# AudioBridge Linux streaming server

The top-level `linux/` application is the PC **sender/server**, not the
[Flutter receiver](../flutter_app/linux/README.md). In 0.4.0 it uses the shared
Windows desktop controls and voice-processing pipeline with native Linux audio
and desktop services. A Linux PC can stream to Android, iOS, macOS or Linux receivers
that support the AudioBridge v2 protocol.

For a prebuilt release installation, first pairing, virtual microphone and
stream tuning, use the [Linux server getting-started guide](../SERVER_GETTING_STARTED.md#linux).

## Run a release bundle

Use the x64 archive built for your distribution: Ubuntu 24.04, Debian 12, or
Arch Linux, from the [latest release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/latest).
Verify it against `SHA256SUMS.txt`. Extract the entire archive into a directory you own, keeping the
executable, `voice-models/`, `lib/`, licenses and portable marker together:

```bash
tar -xzf audiobridge-server-ubuntu-24.04-x64.tar.gz
./bundle/audiobridge-server
```

Run as your normal desktop user, not root. A working GTK 3 desktop and
WebKitGTK 4.1, a session D-Bus, and either PulseAudio or PipeWire with
`pipewire-pulse` are required. Verify the existing sound service with
`pactl info`. Do not install competing sound services.

Install any missing runtime libraries:

| Distribution | Packages |
| --- | --- |
| Ubuntu 24.04 | `libgtk-3-0t64 libwebkit2gtk-4.1-0 libpulse0 libcurl4t64 libarchive13t64 libjson-glib-1.0-0 libx11-6 libxcomposite1 libxrandr2 libxfixes3 libxext6 libxtst6 ca-certificates` |
| Debian 12 | `libgtk-3-0 libwebkit2gtk-4.1-0 libpulse0 libcurl4 libarchive13 libjson-glib-1.0-0 libx11-6 libxcomposite1 libxrandr2 libxfixes3 libxext6 libxtst6 ca-certificates` |
| Arch | `gtk3 webkit2gtk-4.1 libpulse curl libarchive json-glib libx11 libxcomposite libxrandr libxfixes libxext libxtst ca-certificates` |

Arch is a rolling release; rebuild if its system libraries change. Linux
archives are distro-specific because glibc and other library ABIs differ.

## Stream and receive microphone audio

1. Open the server. Under **Audio I/O**, choose system audio (a playback
   monitor) or a recording device and select the source. The system default
   follows desktop sound-routing changes.
2. Allow inbound UDP **4011** (discovery) and **4012** (streaming) on your trusted
   local network if the firewall blocks them. On the receiver scan for servers,
   or use its direct-IP discovery field. Compare all six pairing digits before
   approving a new receiver.
3. Choose PCM or low-delay Opus, a 2.5/5/10/20 ms frame interval, and the
   receiver's jitter target. Up to eight independent encrypted receivers are
   supported; they are not sample-synchronized speakers.
4. For calls, select **AudioBridge Microphone** as the server's microphone
   destination and select the same source in the calling application. The
   server creates a virtual microphone using the existing audio service; no
   Windows-style driver installation is needed. Other playback destinations
   are also available. Keep the microphone bus out of the captured output to
   avoid feedback. If the virtual endpoint is unavailable, check the sound
   service and its permissions.
5. Enable the receiver microphone, or select a local PC microphone in
   **Audio I/O**. The PC selection is remembered across disconnects and the
   app retries a disconnected local microphone. Its audio replaces phone-mic
   audio while capture is active.
6. Configure cleanup, low cut, voice gate, makeup gain, model and processor
   in **Audio Processing**. The mic-check recorder compares original and
   processed audio. Live measurements distinguish missing routes, DSP errors,
   timing and overload.
7. In **Devices**, manage paired receivers and grant **Admin** only to devices
   you trust to change PC settings, control PC media, and watch PC windows or
   displays. Read-only receivers can stream audio without gaining control.
   Media metadata and transport controls use the Linux MPRIS session interface;
   an MPRIS-capable media player is required.
8. **Window/display video streaming and remote control**: Admin receivers can
   stream individual X11 windows or full displays (encoded with the bundled
   OpenH264 H.264 encoder, no external codec dependencies), keep a watched
   window on top or moved to another monitor, and—when **Allow remote control**
   is switched on in **Devices**—use the mouse (via XTest) and connect a
   virtual Xbox 360 game controller (via Linux `/dev/uinput`).
   - Log in to an X11 session. In a Wayland session only windows of programs
     running through XWayland can be watched; displays are not offered and the
     mouse cannot be controlled.
   - Virtual controllers require write access to `/dev/uinput`. Load the module
     (`sudo modprobe uinput`) and give whoever is logged in at the desktop
     access to it:

     ```bash
     echo 'KERNEL=="uinput", SUBSYSTEM=="misc", OPTIONS+="static_node=uinput", TAG+="uaccess"' \
       | sudo tee /etc/udev/rules.d/60-uinput.rules
     sudo udevadm control --reload && sudo udevadm trigger /dev/uinput
     ```

     Avoid adding yourself to the `input` group for this: that lets every
     program you run read the keyboard. If `/dev/uinput` is unavailable,
     AudioBridge tells the client.

Bluetooth device profiles are managed by the desktop audio service rather than
AudioBridge itself. The network uses DSCP EF as the Linux QoS counterpart to
Windows voice-priority requests; Wi-Fi/AP/router policy determines whether it
is honored.

## Build from source

Run from the repository root. CMake 3.20+, a C++17 compiler, Python 3
(model preparation only), Git and an internet connection are required.

Debian / Ubuntu:

```bash
sudo apt update
sudo apt install build-essential cmake ninja-build pkg-config git python3 \
  libpulse-dev libgtk-3-dev libwebkit2gtk-4.1-dev libcurl4-openssl-dev \
  libarchive-dev libjson-glib-dev libx11-dev libxcomposite-dev \
  libxrandr-dev libxfixes-dev libxext-dev libxtst-dev
```

Arch:

```bash
sudo pacman -Syu --needed base-devel cmake ninja pkgconf git python \
  libpulse gtk3 webkit2gtk-4.1 curl libarchive json-glib \
  libx11 libxcomposite libxrandr libxfixes libxext libxtst
```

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
x64; other architectures require a compatible external ONNX Runtime.

Install `nasm` before configuring on x64: OpenH264 then uses its assembly code
and encodes window video several times faster. Without it the build still works.
OpenH264 is BSD-licensed, but H.264 itself is covered by patents. Cisco pays the
patent fees only for the binaries that Cisco distributes, not for copies built
from source, such as this one.

### GPU acceleration

The default CPU bundle works without proprietary GPU dependencies. The 0.3.2
release also publishes `audiobridge-server-ubuntu-24.04-cuda-x64.tar.gz` as a
separate manually updated NVIDIA bundle. To build
the NVIDIA version with the pinned CUDA-enabled ONNX Runtime, use a **separate**
build directory:

```bash
cmake -S linux -B linux/build-cuda -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DAUDIOBRIDGE_ORT_VARIANT=cuda
cmake --build linux/build-cuda --parallel
```

Install the CUDA/cuDNN dependencies matching ONNX Runtime 1.24.4 and the
appropriate driver for your GPU. For AMD, supply a compatible
ROCm- or MIGraphX-enabled ONNX Runtime build via
`-DAUDIOBRIDGE_ORT_ROOT=/path/to/onnxruntime` (headers in `include/`,
shared libraries in `lib/`). Linux uses these execution providers instead of
DirectML. Device enumeration requires both a provider and a usable driver
device. Unavailable GPU choices report an error instead of silently claiming
acceleration; CPU processing can be restored. GPU utilization is only shown
when process-owned DRM engine telemetry is available.

For the optional GPU-only Inworld Realtime model, prepare the same exported
model and license used by Windows:

```bash
python3 -m venv /tmp/ab-model-export
source /tmp/ab-model-export/bin/activate
pip install torch safetensors onnx
python windows/export_inworld_model.py "$PWD/linux/build/inworld/inworld_realtime_fp16.onnx"
cmake -S linux -B linux/build-cuda \
  -DAUDIOBRIDGE_INWORLD_MODEL="$PWD/linux/build/inworld/inworld_realtime_fp16.onnx" \
  -DAUDIOBRIDGE_INWORLD_LICENSE="$PWD/linux/build/inworld/licenses/inworld-voice-isolator.txt"
cmake --build linux/build-cuda --parallel
```

GPU acceleration and real-time performance require validation on the actual
Linux GPU; Windows hardware rankings are not Linux benchmark results.

## Settings, releases and updates

The server keeps its settings and paired-device credentials in
`${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-server/` with private
permissions. Keep this directory when upgrading. The receiver has separate
storage. Legacy server pairings are migrated where available.

```bash
cmake --install linux/build --prefix "$PWD/linux/build/package/bundle" \
  --component AudioBridgeRuntime
tar -C linux/build/package -czf audiobridge-server-ubuntu-24.04-x64.tar.gz bundle
```

Change the archive name to match the distro on which it was built. Official
self-updates require a matching distro release asset with GitHub's SHA-256
digest. Only user-owned, marked CPU portable bundles are automatically
replaced. Package-managed installs and GPU/custom builds require manual
updates. The updater stages and verifies the complete archive, rejects unsafe
entries, preserves XDG data, and retains the previous bundle when replacing
it. Close the app before manual replacement.

## Verification

Install Node.js and `dbus-run-session` to enable all eight CTest suites.
The live audio and GUI tests additionally need PulseAudio tools and Xvfb.
Run the tests as an ordinary non-root user:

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
`/dev/snd`, with PipeWire, pipewire-pulse and WirePlumber installed:

```bash
bash flutter_app/linux/native/tests/run_pipewire_audio_test.sh \
  linux/build/linux_audio_routing_test
```

See [Linux parity review](PARITY.md) for the Windows baseline comparison,
validation evidence and remaining physical-hardware checks.
