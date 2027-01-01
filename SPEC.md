# AudioBridge - Communication Specification v2.0

Current application release: **0.4.0**. The v2 pairing protocol and v1 binary
application packet version are independent of the app release version.

## Overview
Stream audio from a Windows/Linux/macOS server to up to eight Android, iOS,
macOS or Linux clients over a reachable local IPv4 network (Wi-Fi or Ethernet).
All application audio and control traffic is encrypted via independent DTLS
sessions. Playback latency depends on capture, buffering, the network and
each receiver; receivers are not synchronized speakers. Windows/Linux can send
PCM or Opus; the macOS server currently sends 10 ms Opus from its input device.

## Architecture
```
[Server] Audio capture → PCM or Opus → DTLS over UDP → [Client] Jitter queue / decode → Native playback
[Server] Mic routing / optional DSP ← Opus decode ← DTLS over UDP ← [Client] Mono mic capture / Opus
```

## Discovery Protocol (UDP broadcast or unicast, plaintext)
- **Port:** 4011 (discovery), 4012 (audio stream)
- Discovery is unencrypted — it only reveals server name and MAC on the local network.
- **Flow:**
  1. Clients send `AB_DISCOVER` to UDP port 4011. Android/Linux/macOS can broadcast; Apple clients and Linux also support explicit IPv4 probes. iOS uses added or recently used server addresses instead of broadcast.
  2. Server responds with `AB_OFFER|<server_name>|<stream_port>|<mac_address>` to sender
  3. Client proceeds to Connection Protocol on port 4012

## Connection Protocol (UDP, port 4012)
Only discovery, public pairing material, and accept/reject messages are plaintext. There is no plaintext application mode. Both apps must be updated; previously exposed keys require fresh pairing.

1. Client generates a fresh X25519 key and sends `AB_CONNECT2|<name>|<id>|<commitment>|<pair-or-resume>`.
2. The commitment is SHA-256 of `AB_PAIR2_COMMIT|<name>|<id>|<client-public-key>`. Public keys are 32 bytes encoded as lowercase hex. Names and IDs are bounded to 128 bytes and cannot contain control characters or pipes.
3. For pairing, the server sends `AB_KEY2|<server-public-key>` before the client reveals `AB_KEY2|<client-public-key>`. The client locks the first server key; the server verifies the earlier commitment. Retries reuse the same transcript. New attempts use fresh keys.
4. Both derive an X25519 shared secret, rejecting invalid/all-zero results. HKDF-SHA-256 uses the hash of `AB_PAIR2|<name>|<id>|<client-public-key>|<server-public-key>` as salt and `AudioBridge v2 PSK and SAS` as info. The first 32 output bytes are the PSK; the next four bytes, interpreted big-endian modulo 1,000,000, produce the six-digit comparison code.
5. The code is displayed independently on both devices. The user must compare all six digits and approve on the PC within 30 seconds. Approval is bound to that exchange, and denied/expired requests cannot save keys. The commitment prevents choosing an attacker key offline after learning the other side's code. The code itself is never sent across the network.
6. An approved pairing or known-peer reconnect receives `AB_ACCEPT2`, containing no secret. Both sides perform a DTLS 1.2 PSK handshake. The server binds the identity lookup to the expected client ID and that connection's key.
7. The client sends encrypted `AB_READY2` after completing its handshake. The server acknowledges it inside DTLS, then saves the pairing and starts streaming. The client retries READY if the acknowledgement is lost; the server acknowledges repeats. No audio floods a peer still completing its handshake.
8. Every application packet, including mic audio, metadata, controls, keepalive and disconnect, goes through this DTLS session. Peer IP and port must match, and only authenticated traffic refreshes the liveness timer.

### Stored keys and reconnects
- Persisted keys are `v2:<64 hex digits>`. Unversioned legacy keys are ignored because earlier builds sent them in plaintext.
- Server records include `clientId|clientName|lastConnected(unix)|v2:psk_hex`; Windows/Linux append a role (`admin` or `reader`). Client storage remains app-private server history. See [Peer Persistence](#peer-persistence).
- Known peers prove possession using DTLS; a UUID or matching IP alone grants no access. A wrong/missing key never triggers an unencrypted fallback.
- A new unauthenticated connection cannot evict a live authenticated client. Reconnect after an abrupt loss may need to wait for the five-second timeout.
- Legacy `AB_CONNECT` requests are rejected. Plaintext disconnects and binary application packets are discarded.

## Audio Stream Protocol (DTLS over UDP)

### Multiple receivers
- Up to eight active or pending connections share one capture/encoder. Pairing or handshaking does not suspend existing streams. Only one new pairing approval is shown at a time; saved-key reconnects can proceed independently.
- Each endpoint has its own DTLS state, audio sequence counter, pause state, heartbeat, RTT and timeout. Disconnecting, revoking or losing one receiver does not stop the others.
- On Windows/Linux servers, capture source, codec, frame quantum and jitter target are common desktop settings. App volume and mute are local to each client; pause/resume affects that receiver. Only authorized Admin receivers can control the shared PC player.
- The first connected client owns microphone return. Other clients receive playback but their mic packets are ignored. When the owner disconnects, the next oldest connection becomes eligible and the server resets the microphone decoder. The client reports eligibility rather than mixing unrelated microphone streams. Active local PC microphone passthrough on Windows/Linux replaces that audio.
- Android applies its system media volume through AAudio. The playback callback applies only the independent app-volume gain, avoiding double attenuation.

### Packet Format (binary, little-endian)
Packets are encrypted inside DTLS records. The inner (plaintext) format:
```
Offset  Size   Field
0       1      Version (0x01)
1       1      Type (see packet types below)
2       4      Sequence number (uint32, wrapping)
6       8      Timestamp (microseconds since stream start, uint64)
14      2      Payload length (uint16)
16      N      Payload (Opus audio data, control command, or JSON)
```

**Total header: 16 bytes** (unchanged from v1)

### Packet Types
| Type | Value | Direction | Description |
|------|-------|-----------|-------------|
| Audio | 0x01 | Server→Client | Opus-encoded speaker audio |
| Keepalive | 0x02 | Bidirectional | Heartbeat (no payload) |
| Control | 0x03 | Client→Server | Single-byte command |
| Mic Audio | 0x04 | Client→Server | Opus-encoded microphone audio |
| Media Info | 0x05 | Server→Client | JSON now-playing metadata |
| Ping | 0x06 | Bidirectional | RTT measurement (timestamp in header) |
| Pong | 0x07 | Bidirectional | RTT response (echoed timestamp) |
| Settings | 0x08 | Server→Client | Jitter, frame quantum, codec and QoS |
| PCM Audio | 0x09 | Server→Client | Raw 16-bit stereo PCM |
| Session Info | 0x0a | Server→Client | Two bytes: mic eligibility (0/1), active receiver count |
| Desktop Control / State | 0x0b | Bidirectional | Settings request to server; permission/settings snapshot to client |
| Desktop Result | 0x0c | Server→Client | Application acknowledgement JSON |
| Video Control | 0x0d | Bidirectional | 16-byte window list/start/stop/keyframe/raise request; window list and stream state JSON to client |
| Video Fragment | 0x0e | Server→Client | One fragment of an H.264 picture, with XOR parity |
| Input | 0x0f | Client→Server | 52-byte mouse and controller state for the watched window |

Session Info is encrypted and sent on membership changes and heartbeats. Older clients may ignore it; the server still enforces microphone ownership. Audio sequence numbers advance independently per receiver only for audio packets sent to it.

Desktop state and result packets are supported by Windows and Linux servers for
full audio/DSP/device settings; macOS servers also publish Admin/Read-only
status and `windowVideo`/`windowInput` capabilities via the desktop state
snapshot. See [Device permissions](windows/DEVICE_PERMISSIONS.md) for the
control schema, capability negotiation, role checks and acknowledgement
semantics.

### Window video (types 0x0d and 0x0e)
Windows, Linux, and macOS servers list their windows and displays, capture the
chosen source, encode H.264, and send it over the same DTLS session as audio:
- **Servers:** Windows uses Windows.Graphics.Capture with hardware H.264; Linux
  uses X11 (XComposite/XRandR/XFixes) with OpenH264; macOS uses
  ScreenCaptureKit (requires Screen Recording permission) with hardware
  VideoToolbox H.264.
- **Clients:** Android decodes with MediaCodec; iOS and macOS decode with
  VideoToolbox; Linux decodes with OpenH264.

A server announces support as `windowVideo` in its settings snapshot. Every
request and every fragment requires **Admin**; revoking it stops the picture. At
most two clients watch at once. `common/video_protocol.h` defines the exact
layout.

- Each picture is split into fragments with parity, so one lost fragment per
  group is rebuilt without a retransmission. After an unrepairable loss the
  client asks for a keyframe and the server lowers its bitrate for a while.
- A start request may name a frame rate from 10 to 120; 0 means the quality's usual
  rate. The bitrate grows by half when the rate doubles.
- A start request may ask the server to keep the window on top, where it is or on a
  given monitor (using Win32 positioning on Windows, EWMH/X11 hints on Linux,
  and Accessibility/window APIs on macOS). The server restores its place and
  order when the viewer leaves.
- Pictures are shown as soon as they are decoded. There is no video jitter
  buffer and no lip-sync adjustment against audio.
- Stream numbers only increase, so late or repeated requests cannot undo a
  newer choice.
- Video shares the audio socket and therefore its voice-priority Wi-Fi marking.
  Fragments are paced so large pictures do not hold audio back.

### Remote input (type 0x0f)
`common/input_protocol.h` defines the layout. A server acts on it only while its
**Allow remote control** setting is on, the client is Admin, and the packet
names the stream that client is watching. The setting is announced as
`windowInput`.

- **Server backends:** Windows injects mouse input via `SendInput` and virtual
  Xbox 360 gamepads via ViGEmBus; Linux injects mouse input via X11 XTest and
  virtual gamepads via `/dev/uinput`; macOS injects mouse input via CoreGraphics
  (requires Accessibility permission) and does not emulate virtual game
  controllers.
- **Client inputs:** Android, iOS, macOS, and Linux clients all support touchpad
  gestures; desktop clients (macOS and Linux) additionally forward physical
  mouse wheel / trackpad scroll events and right/middle mouse buttons. USB and
  Bluetooth game controllers are forwarded via Android InputDevice, Apple's
  GameController framework (iOS/macOS), and Linux `/dev/input/event*`.
- Every packet is complete: running totals of movement and scrolling, the last eight
  button changes, and the controller's state. A lost packet is made up for by the next.
  New input is repeated for 300 ms; held buttons and a connected controller every 100 ms.
- After 600 ms without a packet the server releases mouse buttons and centers the
  controller; after 6 s it unplugs it. Switching the setting off does all of this at once.
- A server that joins a stream late takes its totals as the starting point and repeats
  nothing from before.
- The pointer is confined to the watched window or display. Before a click or scroll, the
  server checks that the point belongs to that window, raises it if not, and otherwise
  drops the input and says why in a `{"type":"input"}` message on 0x0d.
- There is no keyboard input, and no controller vibration.

### Audio Parameters
- **Codec:** Opus or raw signed 16-bit PCM
- **Sample rate:** 48000 Hz
- **Channels:** 2 (stereo server→client), 1 (mono client→server mic)
- **Capture frame size:** Windows/Linux: 120/240/480/960 sample frames (2.5/5/10/20 ms); default 120. macOS server: 480 frames (10 ms). PCM is split into packets of at most 240 stereo frames, keeping each DTLS datagram below the LAN MTU even with a 20 ms capture quantum.
- **Bitrate:** 128 kbps target for stereo Opus; raw PCM is 1,536 kbps before protocol overhead.
- **Application mode:** OPUS_APPLICATION_RESTRICTED_LOWDELAY

The Windows/Linux settings packet (0x08) communicates the jitter target,
frame duration, exact sample count, PCM/Opus flag and voice-QoS status. The
client also accepts older settings payloads. The 2.5 ms frame setting is
represented as `2` in the duration field. Microphone return is always mono
Opus; the shared Android/iOS/macOS engine uses 5, 10 or 20 ms mic frames,
falling back to 10 ms for a 2.5 ms server frame setting.

### Keepalive
- Server sends keepalive (type 0x02, no payload) to each receiver every 500ms, including paused receivers
- Client sends keepalive every 1000ms
- Disconnect after 5 seconds without authenticated application packets

### Control Messages (type 0x03)
Payload is a single byte command:
- `0x01` = pause
- `0x02` = resume
- `0x03` = disconnect
- `0x10` = media play/pause
- `0x11` = media next track
- `0x12` = media previous track
- `0x13` = request media info

Legacy PC media actions still require Admin permission on a server that
supports desktop controls. Current clients disable remote edits/media actions
when a server does not advertise a fresh permission snapshot.

## Security (DTLS)

### Threat Model
The transport protects audio and application data on shared LAN/Wi-Fi networks against:
- **Passive eavesdropping:** prevents anyone on the LAN from capturing audio
- **Packet injection:** DTLS integrity checks reject forged packets
- **Replay attacks:** DTLS sequence numbers and anti-replay window

DTLS does **not** protect against:
- Incorrect approval of mismatching pairing codes (an active first-pair attacker has roughly a one-in-a-million chance per comparison attempt)
- Traffic analysis, discovery spoofing, or denial of service
- Later compromise of a stored PSK: the selected PSK-only DTLS suite does not provide forward secrecy for reconnections
- An attacker with access to the peer storage files on either device

### Implementation
- **Library:** mbedTLS 3.x (fetched via CMake, Apache 2.0 license)
- **Protocol:** DTLS 1.2 with PSK cipher suites
- **Cipher suite:** TLS_PSK_WITH_AES_128_GCM_SHA256
- **PSK length:** 32 bytes (256-bit), derived via X25519 and HKDF-SHA-256; ephemeral keys use mbedTLS entropy/CTR-DRBG
- **DTLS handshake timeout:** 250-2000 ms retransmission backoff within a 10-second connection deadline
- **Connection timeout:** 10 seconds for handshake to complete, then normal 5s keepalive timeout

### Performance impact
Encryption introduces no codec lookahead. Actual CPU cost, network latency and underruns must be measured on the target hardware; no microsecond latency guarantee is assumed. Mic packets enter a bounded queue for worker-thread DTLS sends rather than blocking the native audio callback. DTLS state is serialized with receive and teardown.

Each AES-GCM DTLS 1.2 application record adds 37 bytes: a 13-byte record header, an 8-byte explicit nonce and a 16-byte authentication tag. A 480-byte PCM payload plus the 16-byte app header therefore occupies 533 UDP payload bytes (561 bytes including IPv4/UDP headers).

## Latency and jitter buffering

The goal is low-latency LAN playback, not a guaranteed sub-50 ms result.
The receiver's latency display combines network RTT/2, estimated server
capture, queued audio and native output buffering. It does not directly
measure acoustic end-to-end delay. Voice-cleanup model delay affects mic
return separately. Actual device periods, Wi-Fi jitter and hardware routes
can differ substantially.

- Windows/Linux servers allow a 0–150 ms jitter target (10 ms by default).
- Android, iOS and macOS share a sample-counted playback/jitter engine in
  `common/client_*`. It reorders queued decoded frames, drops duplicates,
  trims accumulated backlog, preserves partial packets across output
  callbacks, and re-primes after underruns. Empty output fades toward silence.
- Linux has its own native sample-counted reorder/decoding queue and audio
  service buffering. It uses the same on-wire settings.
- Higher jitter targets trade latency for tolerance of delivery bursts. They
  are queue targets, not hard limits on total latency or guarantees of no drops.

## Volume Control
- Capture level depends on the selected desktop source and audio service.
- Clients have independent volume (0–100%) and mute in addition to system
  volume. Android does not apply system volume a second time in its callback.

## Error Handling
- Out-of-order packets: play if within jitter buffer window, drop if too old
- Packet loss or an empty receive queue: platform playback logic handles gaps
  with bounded buffering and silence/fade recovery; audio is not retransmitted.
- No retransmission (UDP, latency-critical)
- DTLS handshake failure: log error, disconnect, client can retry

## Peer Persistence
- **Windows/macOS file:** `approved_peers.txt` beside the server executable.
- **Linux file:** `approved_peers.txt` under `${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-server/`.
- **Windows/Linux format:** `clientId|clientName|lastConnected(unix)|v2:psk_hex|role`; macOS uses the four-field form. Missing/invalid roles default to read only on role-aware servers.
- **Expiry:** 30-day sliding window from last connection
- **Legacy format** (no PSK): `clientId|clientName|lastConnected(unix)` — triggers re-pairing for DTLS

Receiver identity and history are stored separately in app-private data; Linux
uses `audiobridge-client` under XDG data and Apple clients use their Application
Support directory. Keep these files private and out of distributions.

## File Structure

### Windows Server (`windows/`)
- C++ GUI app (webview-based)
- Dependencies: WASAPI, libopus, mbedTLS, WebView2, ONNX Runtime/DirectML
- Build: CMake

### Linux Server (`linux/`)
- C++ GUI app (webview-based)
- Dependencies: PulseAudio/PipeWire, libopus, mbedTLS, GTK/WebKitGTK, ONNX Runtime, MPRIS, X11 (XComposite/XRandR/XFixes/XTest), OpenH264, `/dev/uinput`
- Build: CMake

### macOS Server (`mac/`)
- C++ GUI app (webview-based)
- Dependencies: CoreAudio, libopus, mbedTLS, webview, ScreenCaptureKit, VideoToolbox, CoreGraphics
- Build: CMake

### Flutter Client (`flutter_app/`)
- Dart UI/discovery/history plus native method-channel integrations; no Dart
  FFI audio engine is required.
- Android: Kotlin/JNI + Oboe + MediaCodec; iOS: Swift + RemoteIO/AVAudioSession
  + VideoToolbox + GameController; macOS: Swift + CoreAudio/AudioConverter +
  VideoToolbox + GameController. All three use `common/client_*` for the native
  encrypted connection and playback/mic pipeline.
- Linux: GTK runner + native PulseAudio/PipeWire engine + OpenH264 +
  `/dev/input/event*`, common pairing/DTLS.
- Native dependencies: Opus 1.5.2 and mbedTLS 3.6.2; Oboe 1.9.0 on Android;
  OpenH264 on Linux.
