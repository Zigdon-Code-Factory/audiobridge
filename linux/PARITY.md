# Linux server parity review

## AudioBridge 0.4.1

The [release validation record](../REVIEW.md) reports that all four
[Linux server jobs](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/53109549592)
passed 13 CTest suites each, synthetic audio routing, GTK server and native
receiver checks, and package and SHA-256 checks. The
[0.4.1 release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.4.1)
includes Ubuntu 24.04, Debian 12 and Arch x64 CPU bundles and an Ubuntu
24.04 x64 CUDA bundle. The [Linux client jobs](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/53109549587)
cover the receiver separately.

The original Linux port used the Windows 0.2.9 server at commit `9772af7`
as its acceptance baseline. The table includes subsequent additions such as
0.4.0 video and input. Version 0.4.1 adds [disconnect diagnostics](README.md#connection-troubleshooting)
to the shared session engine. The wire protocol and audio formats are unchanged.

## Capabilities and evidence

Linux shares the Windows desktop HTML, voice processing and DTLS session
engine. The [parity audit](tests/parity_audit.py) compares the two source
trees in the current checkout. Run `python3 linux/tests/parity_audit.py .`
from the repository root. It checks 21 webview bindings, 17 server
callbacks, six voice parameter cases and two remote control methods in 0.4.1.
Runtime tests cover the behavior described below.

| Windows capability | Linux implementation | Verification |
|---|---|---|
| Discovery, six-digit pairing, reconnect, revocation, expiry and encryption | Shared v2 protocol, DTLS and private XDG credential storage | Server security test, native receiver reconnect and discovery checks |
| Eight independent client sessions | Shared session transport with one mic owner | Multistream test |
| Read only and Admin roles, saved grants and revision checks | Shared wire commands and ownership rules | Peer control test and native receiver Admin settings |
| PCM, Opus, jitter buffer and 2.5/5/10/20 ms packets | 48 kHz capture and shared packet format | Audio fixture and live format changes |
| System playback, recording sources and mic destinations | Default or explicit PulseAudio and PipeWire Pulse routes | Synthetic audio in both modes, output and source removal |
| Client mic return and local PC mic override | Virtual source or playback endpoint, saved PC source and retry | Virtual mic round trip and live mic handover |
| Virtual microphone for calls | AudioBridge Microphone via a null sink and remapped source | PulseAudio and PipeWire fixtures check routing and default devices |
| Cleanup, gate, low cut, gain, limiting and mic checks | Shared ONNX processing, models, settings and recording logic | Model, clipping, voice detection, alignment, capture, rerender and failure tests |
| Processor selection and GPU models | CUDA or external ROCm/MIGraphX provider | CUDA runtime packaging, CPU processing and unavailable-device recovery |
| Utilization and processing overload | Process CPU time, available DRM engine data and shared processing alerts | CPU telemetry regression and unavailable GPU state |
| Desktop controls, meters, compact layout and settings | Shared markup and JavaScript adapted to GTK and WebKitGTK | Parity audit, UI tests, GUI timer and WebKit launch |
| Playback controls and metadata | MPRIS on the session bus | Mock MPRIS player |
| Video sharing, Keep in view and raise | Up to two Admin viewers, X11 capture, XRandR displays, OpenH264 software encoding and EWMH window placement | `video_protocol` and `linux_window_stream` cover H.264, Xvfb capture, viewer limit and window close |
| Optional remote mouse and virtual Xbox 360 controller | Admin viewers with remote control enabled, XTest mouse input in the watched target and a `/dev/uinput` gamepad | `input_protocol` and `linux_remote_input` cover XTest bounds, clicks, scroll, inactivity, gamepad mapping and unavailable-device notice |
| Network priority | DSCP EF socket marking | Socket state and transport checks |
| Updates and data retention | Distro-specific SHA-256 verification, staging, bundle replacement and private XDG data | Metadata, archive, swap, rollback and installed bundle checks |

## Reproduce validation

Follow the [build and verification instructions](README.md#build-from-source).
The [server workflow](../.github/workflows/linux-server.yml) runs CPU jobs on
all three distributions. Release branches add the Ubuntu CUDA job and restore
the licensed Inworld model for packaging. The Debian job also tests PipeWire
in isolation. The PulseAudio route, GTK smoke, server-to-receiver and installed
package checks run separately from CTest.

## Historical results

The [0.3.1 release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.3.1)
reported passing all six Linux server and client CI jobs.

The 0.3.2 release rebuilt the three CPU servers and Ubuntu CUDA server
through [Linux server CI](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47854321742)
and all three [Linux clients](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47854322087).
Every job passed, including the eight server suites per configuration and
synthetic routing and packaging checks.

### Original 0.3.0 worktree verification

The original checks used Ubuntu 24.04 under WSL and Debian 12 and Arch x64
root filesystems with synthetic audio and virtual displays. The CUDA build
exercised recovery without a GPU. Shared DSP and UI tests also ran on Windows.

| Target | CTest | PulseAudio | Actual GTK server + native receiver | Installed bundle |
|---|---:|---|---|---|
| Ubuntu 24.04 x64 | 8/8 | Pass | Pass | Pass |
| Debian 12 x64 | 8/8 | Pass | Pass | Pass |
| Arch x64 | 8/8 | Pass | Pass | Pass |
| Ubuntu 24.04 CUDA runtime, without a usable GPU | 8/8 | CPU fallback verified | GPU inference not tested | CPU-mode launch |

Debian 12 additionally passed the PipeWire audio-route fixture. All three
CPU bundles passed executable linkage, installed GUI startup and safe archive
extraction checks. The CUDA bundle deliberately omits the self-update marker
so it cannot be replaced with a CPU release. These worktree checks preceded
publication of 0.3.0 and 0.3.1.

## Remaining acceptance limits

- Linux GPU inference, memory bindings, driver compatibility, utilization
  and real-time performance still need tests on NVIDIA and AMD hardware.
- Physical microphone/headset unplug, Bluetooth profile changes, desktop
  display/session behavior and actual Wi-Fi loss/QoS require a real Linux
  desktop and network. Synthetic routing and encrypted loopback tests do not
  establish device compatibility or real-world latency.
- Media control needs an MPRIS-compatible player. Updater tests use
  fixtures and packaged archives. A live release upgrade remains unverified.
  CUDA, external runtime and package-managed installations update manually.
- On Wayland, capture is limited to XWayland windows. Native portal capture,
  display streaming and mouse control are unavailable. Xvfb cannot verify a
  desktop window manager's response to **Keep in view**.
- Virtual controllers need [write access to `/dev/uinput`](README.md#optional-controller-access).
  The unprivileged tests cover translation and error handling. A real game
  must still verify that it recognizes and receives input from the device.
- Android Telecom and Apple audio routing belong to the clients. The
  [iOS](../flutter_app/ios/README.md) and [macOS](../flutter_app/macos/README.md)
  clients arrived in 0.3.1 and still need physical-device testing.
