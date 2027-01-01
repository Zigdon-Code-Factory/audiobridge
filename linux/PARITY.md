# Linux server parity review

This document records the original 0.3.0 port's acceptance baseline and
execution evidence. AudioBridge 0.3.1 keeps those features and the shared
Windows/Linux contracts; the [published release](https://github.com/Zigdon-Code-Factory/audiobridge/releases/tag/v0.3.1)
reports passing all six Linux server/client CI jobs. The current release
includes all three distro CPU bundles and the optional Ubuntu CUDA bundle.
No new physical-device/GPU certification is implied.

The 0.3.2 release rebuilt the three CPU servers and Ubuntu CUDA server
through [Linux server CI](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47854321742)
and all three [Linux clients](https://github.com/Zigdon-Code-Factory/audiobridge/actions/runs/47854322087).
Every job passed, including the eight server suites per configuration and
synthetic routing/packaging checks. GPU hardware validation remains pending.

## Acceptance baseline

The reference is the Windows 0.2.9 server at master commit `9772af7`, not the
older Linux stub. The acceptance surface comes from its release notes,
desktop bindings, orchestration, protocol, shared DSP and regression suites.
The Linux port reuses the production HTML, the DTLS session engine and the
voice-processing implementation. This is a source-derived regression review
plus execution evidence, not an independent human review or hardware
certification.

| Windows capability | Linux equivalent | Verification |
|---|---|---|
| Discovery, six-digit pairing, reconnect, revocation, expiry, encrypted audio/control | Same v2 protocol and DTLS; private XDG credential storage | Shared server security test; real server/receiver reconnect; receiver discovery smoke |
| Eight concurrent peers | Same session transport | Multistream test |
| Read-only/Admin role control, persistent grants and revision-aware commands | Same wire commands and ownership rules | Peer-control test; actual receiver Admin settings |
| Live PCM/Opus, jitter and 2.5/5/10/20 ms frames | Pulse monitor/recording capture at 48 kHz, shared codec/packet format | Audio fixture; server-to-receiver PCM/Opus and frame changes |
| System/recording input and configurable mic destination | Default/explicit PulseAudio or PipeWire routes; no Windows-specific kernel tap | Real synthetic audio in both modes; output and source removal tests |
| Phone microphone return and PC microphone replacement | Native virtual source or selected playback endpoint; remembered PC source and recovery | Virtual mic round-trip; live receiver/PC mic handover |
| Virtual microphone for calls | AudioBridge virtual microphone, no kernel driver or VB-CABLE | Synthetic PulseAudio and PipeWire routing; default routes preserved |
| Noise removal, voice gate, low cut, makeup/limiting, latency and mic-check clips | Same shared ONNX DSP, model weights, settings and recording logic | Voice effects models, clipping/limits, VAD, alignment, capture, rerender and failure tests |
| Processor selection and GPU models | CUDA or external ROCm/MIGraphX provider instead of DirectML | CUDA-runtime build, CPU processing and unavailable-device recovery verified; real GPU inference pending |
| CPU/GPU usage and processing overload | Process CPU time and available DRM engine data, shared DSP timing/alerts | CPU telemetry regression, unavailable GPU state; real GPU telemetry pending |
| Desktop workspace, studio meters, routing/readiness, compact layout and settings | Shared Windows markup and JS adapted to GTK/WebKit and Linux routes | 19 webview binding names, 15 orchestration callbacks, six voice-command cases, two remote-control methods compared; same UI test and real WebKit launch |
| Play/pause, next/previous and media metadata | Session-bus MPRIS | Mock MPRIS player integration |
| Window/display video streaming, keep-in-view and raise | X11/XComposite/XShm capture + XRandR displays + static OpenH264 Baseline H.264 encoder, EWMH keep-on-top/monitor placement | `video_protocol`, `linux_window_stream` under Xvfb (H.264 Annex B, X11 capture, 2-viewer cap, window close) |
| Remote mouse control & virtual Xbox 360 controller | XTest cursor/button/scroll injection confined to watched target + `/dev/uinput` Xbox 360 gamepad (`0x045e:0x028e`), opt-in toggle | `input_protocol`, `linux_remote_input` under Xvfb (XTest bounds/clicks/scroll/silence, evdev pad translation, uinput notice) |
| Voice-priority network traffic | DSCP EF socket marking | Socket QoS state and normal transport; actual network prioritization depends on the router |
| Verified app updates and retained data | Official distro-specific asset, SHA-256, safe staging, bundle swap/rollback, private XDG data | Metadata/archive verification, swap and rollback fixtures, installed archive checks |

## Reproduce validation

See [README](README.md) for dependencies and commands. The
`linux/tests/parity_audit.py` contract compares the live Windows baseline
with Linux on every server CTest run. The regression suite must pass on all
three supported build distributions; real audio routing and the actual
server talking to the Flutter native receiver complement static/API tests.

The validation environments are Ubuntu 24.04 under WSL and Debian 12 / Arch
x64 distribution root filesystems using the Linux kernel. These are genuine
distro toolchains and userspace libraries with isolated synthetic audio and
virtual displays, not tests on three separate physical desktop computers.
The optional CUDA-enabled ONNX build exercises the no-device recovery path.
The shared Windows DSP and UI tests also ran under Windows to detect
regressions caused by portability changes.

### Worktree verification results

| Target | CTest | PulseAudio | Actual GTK server + native receiver | Installed bundle |
|---|---:|---|---|---|
| Ubuntu 24.04 x64 | 8/8 | Pass | Pass | Pass |
| Debian 12 x64 | 8/8 | Pass | Pass | Pass |
| Arch x64 | 8/8 | Pass | Pass | Pass |
| Ubuntu 24.04 CUDA runtime, without a usable GPU | 8/8 | CPU fallback verified | GPU inference not tested | CPU-mode launch |

Debian 12 additionally passed the PipeWire audio-route fixture. All three
CPU bundles passed executable linkage, installed GUI startup and safe archive
extraction checks. The CUDA bundle deliberately omits the self-update marker
so it cannot be replaced with a CPU release. At that original validation
point, publication and GitHub CI execution were still pending; both the
0.3.0 and 0.3.1 releases have since been published. The CI workflows run
the CPU server and client build/runtime checks on the three distro images.

## Remaining acceptance limits

- No real CUDA or AMD GPU was available to measure Linux model inference,
  GPU memory bindings, driver dependencies, utilization, or real-time
  performance. The normal bundle is CPU-only; accelerated variants require
  the provider-specific build and hardware.
- Physical microphone/headset unplug, Bluetooth profile changes, desktop
  display/session behavior and actual Wi-Fi loss/QoS require a real Linux
  desktop and network. Synthetic routing and encrypted loopback tests do not
  establish device compatibility or real-world latency.
- Linux media control requires an MPRIS-compatible application; Linux
  updater behavior is fixture-tested, not an actual published release
  installation. Package-managed/custom installs update manually.
- Linux window/display streaming uses X11/XComposite/XRandR (works on X11 and
  XWayland for X11 windows); in Wayland sessions displays and mouse control are
  refused, and native portal capture is not yet implemented. Virtual Xbox 360 controller injection requires read/write access
  to `/dev/uinput` (which is unavailable in unprivileged WSL/container tests and
  therefore verified at the protocol/mapping and graceful-notice layers).
- Android Telecom and Apple audio-session/route behavior are receiver-specific
  features, not Linux server features. The iOS and macOS client ports arrived
  in 0.3.1; they are independently documented and still require hardware tests.

The core streaming, microphone, CPU DSP, controls and GUI can be packaged and
used now. Do not label GPU hardware parity or full physical-device
certification complete until those checks are run.
