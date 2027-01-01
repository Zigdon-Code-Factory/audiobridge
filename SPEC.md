# AudioBridge - Communication Specification v2.0

Current application release: **0.4.1**. The v2 pairing protocol and v1 binary
application packet version are independent of the app release version.

## Overview
Stream audio from a Windows/Linux/macOS server to up to eight Android, iOS,
macOS or Linux clients over a reachable local IPv4 network (Wi-Fi or Ethernet).
Each receiver has its own DTLS session for audio, video, input and control.
Playback latency depends on capture, buffering, the network and each receiver.
Receivers play independently. Windows and Linux can send PCM or Opus. The macOS
server sends 10 ms Opus frames from its input device.

## Architecture
```
[Server] Audio capture → PCM or Opus → DTLS over UDP → [Client] Jitter queue / decode → Native playback
[Server] Mic routing / optional DSP ← Opus decode ← DTLS over UDP ← [Client] Mono mic capture / Opus
```

## Discovery Protocol (UDP broadcast or unicast, plaintext)
1. Clients send `AB_DISCOVER` to UDP port 4011. All clients can probe saved
   IPv4 addresses. Android, Linux and macOS can broadcast. Linux also
   supports targeted discovery by IP. iOS and macOS let users add an
   address manually. iOS uses unicast only.
2. The server replies in plaintext with `AB_OFFER|<server_name>|<stream_port>|<mac_address>`.
3. The client connects to the advertised UDP port (default 4012).

## Connection Protocol (UDP, default port 4012)
Discovery, the connection request (including client name and ID), public pairing
material and accept/reject messages travel in plaintext. A rejection carries
`AB_REJECT|<reason>`. Application traffic requires DTLS.

1. Client generates a fresh X25519 key and sends `AB_CONNECT2|<name>|<id>|<commitment>|<pair-or-resume>`.
2. The commitment is SHA-256 of `AB_PAIR2_COMMIT|<name>|<id>|<client-public-key>`. Public keys are 32 bytes encoded as lowercase hex. Names and IDs are bounded to 128 bytes and cannot contain control characters or pipes.
3. For pairing, the server sends `AB_KEY2|<server-public-key>` before the client reveals `AB_KEY2|<client-public-key>`. The client locks the first server key. The server verifies the earlier commitment. Retries reuse the same transcript. New attempts use fresh keys.
4. Both derive an X25519 shared secret, rejecting invalid/all-zero results. HKDF-SHA-256 uses the hash of `AB_PAIR2|<name>|<id>|<client-public-key>|<server-public-key>` as salt and `AudioBridge v2 PSK and SAS` as info. The first 32 output bytes are the PSK. The next four bytes, interpreted big-endian modulo 1,000,000, produce the six-digit comparison code.
5. The code is displayed independently on both devices. The user must compare all six digits and approve on the PC before the server’s 35-second deadline, measured from the initial request. Approval is bound to that exchange, and denied/expired requests cannot save keys. The commitment prevents choosing an attacker key offline after learning the other side's code. The code itself is never sent across the network.
6. An approved pairing or known-peer reconnect receives `AB_ACCEPT2`, containing no secret. Both sides perform a DTLS 1.2 PSK handshake. The server binds the identity lookup to the expected client ID and that connection's key.
7. The client sends encrypted `AB_READY2` after completing its handshake. The server echoes the same nine bytes inside DTLS, then saves the pairing and starts streaming. The client retries READY if the acknowledgement is lost. The server acknowledges repeats. No audio floods a peer still completing its handshake.
8. Every application packet, including mic audio, metadata, controls, keepalive and disconnect, goes through this DTLS session. Peer IP and port must match, and only authenticated traffic refreshes the liveness timer.

### Stored keys and reconnects
- Persisted keys are `v2:<64 hex digits>`. Unversioned legacy keys are ignored because earlier builds sent them in plaintext.
- For `resume` the server looks up the ID in its [peer store](#peer-persistence).
  A valid saved key skips the key exchange and comparison. Both peers must
  still authenticate with DTLS. If the server lacks a valid key, it starts
  pairing. A `pair` request always starts pairing.
- A new unauthenticated connection cannot evict a live authenticated client. Reconnect after an abrupt loss may need to wait for the five-second timeout.
- Legacy `AB_CONNECT` requests are rejected. Plaintext disconnects and binary application packets are discarded.

## Audio Stream Protocol (DTLS over UDP)

### Multiple receivers
- Up to eight active or pending connections share one capture/encoder. Pairing or handshaking does not suspend existing streams. Only one new pairing approval is shown at a time. Saved-key reconnects can proceed independently.
- Each endpoint has its own DTLS state, audio sequence counter, pause state, heartbeat, RTT and timeout. Disconnecting, revoking or losing one receiver does not stop the others.
- On Windows/Linux servers, capture source, codec, frame quantum and jitter target are common desktop settings. App volume and mute are local to each client. Pause/resume affects that receiver. Only authorized Admin receivers can control the shared PC player.
- The first connected client owns microphone return. The server ignores mic packets from other receivers. When the owner disconnects, the oldest remaining connection becomes eligible and the server resets the microphone decoder. Active local PC microphone passthrough on Windows/Linux replaces that audio.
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
16      N      Type-specific payload
```

**Total header: 16 bytes** (unchanged from v1)

### Packet Types
| Type | Value | Direction | Description |
|------|-------|-----------|-------------|
| Audio | 0x01 | Server→Client | Opus-encoded speaker audio |
| Keepalive | 0x02 | Bidirectional | Heartbeat (no payload) |
| Control | 0x03 | Bidirectional | Single-byte command, including server disconnect on revocation |
| Mic Audio | 0x04 | Client→Server | Opus-encoded microphone audio |
| Media Info | 0x05 | Server→Client | JSON now-playing metadata |
| Ping | 0x06 | Bidirectional | RTT measurement (timestamp in header) |
| Pong | 0x07 | Bidirectional | RTT response (echoed timestamp) |
| Settings | 0x08 | Server→Client | Jitter, frame quantum, codec and QoS |
| PCM Audio | 0x09 | Server→Client | Raw 16-bit stereo PCM |
| Session Info | 0x0a | Server→Client | Two bytes for mic eligibility (0/1), active receiver count |
| Desktop Control / State | 0x0b | Bidirectional | 16-byte request to server, permission/settings JSON to client |
| Desktop Result | 0x0c | Server→Client | Application acknowledgement JSON |
| Video Control | 0x0d | Bidirectional | 16-byte request to server, list pages, stream state or input feedback JSON to client |
| Video Fragment | 0x0e | Server→Client | H.264 data or XOR parity fragment |
| Input | 0x0f | Client→Server | 52-byte mouse and controller state for the active viewing session |

The server sends Session Info on membership changes and heartbeats. It enforces
mic ownership even for clients that ignore this message. Each receiver has
one audio sequence counter shared across Opus and PCM. Other server packets use
sequence zero. Pong echoes the sender's ping timestamp.

### Desktop permissions and control (types 0x0b and 0x0c)
All three servers match the client ID and authenticated key to a saved role.
Only the desktop owner can grant **Admin**. **Read only** allows playback,
per-receiver pause/resume, metadata requests and mic return for the mic owner.

- A 0x0b request starts with three little-endian uint32 fields for the
  request ID, settings revision and command. A signed int32 value follows.
  Command 0 with value 0 requests a refresh. Other commands require Admin.
- The server sends 0x0b JSON with `version: 1`, `admin` and a `settings` object
  containing a positive `revision`. Flutter ignores older revisions and disables
  PC settings writes and media controls after three seconds without a fresh snapshot.
- Windows and Linux accept settings changes (commands 1–13) with the current
  revision. macOS advertises `settingsEditable: false`. All three support
  Admin media actions (command 16). The server rechecks the session and
  permissions before applying a queued write.
- The 0x0c JSON result contains `request`, `ok` and `message`. Flutter confirms a
  settings change after both a successful result and a matching snapshot at or
  above the requested revision. A successful result confirms a media action.
- Per session, the server drops requests beyond 10 desktop controls, 20 video
  requests or 600 input packets in each respective one-second window.

See [Device permissions](windows/DEVICE_PERMISSIONS.md) for command values.

### Window video (types 0x0d and 0x0e)
Windows, Linux, and macOS servers list their windows and displays, capture the
chosen source, encode H.264 and send it over the audio DTLS session.

- Windows uses Windows.Graphics.Capture and Media Foundation H.264 with
  hardware encoding preferred and a software fallback. Linux uses X11
  (XComposite/XRandR/XFixes) and OpenH264. macOS uses ScreenCaptureKit
  (requires Screen Recording permission) and VideoToolbox.
- Android decodes with MediaCodec, iOS and macOS with VideoToolbox, and Linux
  with OpenH264.

**Video sharing** defaults to on. `windowVideo` is true when the server supports
capture and sharing is enabled. Only Admin clients can list or watch sources.
Turning sharing off stops active streams and hides the list. The server checks
Admin again for each outgoing fragment. Up to two clients can watch at once.

The 16-byte request in [video_protocol.h](common/video_protocol.h) uses these
payload offsets.

| Offset | Field |
| --- | --- |
| 0 | Operation (0 list, 1 start, 2 stop, 3 keyframe, 4 raise) |
| 1 | Quality (0 Data saver, 1 Smooth 720p, 2 Sharp 1080p) |
| 2 | Source kind (0 window, 1 monitor) |
| 3 | Frame rate (0 for the profile default or 10–120 fps) |
| 4–7 | Source ID from the list |
| 8–11 | Client-selected stream ID |
| 12 | Window placement (0 unchanged, 1 on top, 2–17 on top on monitor 0–15) |
| 13–15 | Reserved, sent as zero |

A 0x0e payload starts with a 30-byte fragment header followed by up to 1,150
bytes of Annex B data or parity. The header carries the stream and frame IDs,
frame size, fragment index, data and parity counts, encoded and source
dimensions, keyframe flag, a reserved byte and capture-to-send age in tenths
of a millisecond (0 if unknown). A frame can contain up to 4 MiB of data.

- The sender interleaves data across one XOR parity group per ten data
  fragments, rounded up. Each group can recover one missing data fragment
  when its parity arrives. Unrecoverable loss can trigger a keyframe request
  and temporary bitrate reduction.
- A start request may ask the server to keep the window on top, where it is or on a
  given monitor (using Win32 positioning on Windows, EWMH/X11 hints on Linux,
  and Accessibility/window APIs on macOS). When viewing ends, Windows and
  Linux release the temporary topmost state. Servers try to restore a moved
  window's placement. The original stacking order can change.
- Pictures are shown as soon as they are decoded. There is no video jitter
  buffer and no lip-sync adjustment against audio.
- Stream numbers only increase, so late or repeated requests cannot undo a
  newer choice.
- Video shares any voice-priority marking on the audio socket.
  Fragments are paced so large pictures do not hold audio back.

### Remote input (type 0x0f)
**Allow remote control** defaults to off. The server sets `windowInput` to true
only when this setting and `windowVideo` are both enabled. It accepts input
only from an Admin watching the specified stream.

The [52-byte payload](common/input_protocol.h) starts with a nonzero stream ID
and packet sequence (two uint32s), then cumulative X/Y movement in pixels and
X/Y scrolling in units of 120 per notch (four int32s). A uint32 button change
count precedes eight one-byte changes, a controller-present flag in bit 0 of
the next byte, three reserved bytes and a 12-byte XInput-style gamepad state.

- **Server backends:** Windows injects mouse input via `SendInput` and virtual
  Xbox 360 gamepads via ViGEmBus. Linux injects mouse input via X11 XTest and
  virtual gamepads via `/dev/uinput`. macOS injects mouse input via CoreGraphics
  (requires Accessibility permission) and does not emulate virtual game
  controllers.
- **Client inputs:** Android, iOS, macOS, and Linux clients all support touchpad
  gestures. Desktop clients (macOS and Linux) additionally forward physical
  mouse wheel / trackpad scroll events and right/middle mouse buttons. USB and
  Bluetooth game controllers are forwarded via Android InputDevice, Apple's
  GameController framework (iOS/macOS), and Linux `/dev/input/event*`.
- Each packet repeats the latest eight button changes and current controller
  state. The sender repeats new input about every 30 ms for 300 ms, then
  repeats held buttons or a connected controller every 100 ms.
- After 600 ms of silence the server releases mouse buttons. Windows and Linux
  also center the virtual controller and unplug it after 6 seconds. Disabling
  remote control releases input immediately.
- A server that joins a stream late takes its totals as the starting point and repeats
  nothing from before.
- The server bounds remote pointer movement to the watched window or display.
  In window mode it checks the target before a click or scroll and may raise
  the window. If targeting fails, it drops the event. Blocked clicks can
  produce a `{"type":"input"}` notice on 0x0d. Blocked scrolls are silent.
- There is no keyboard input, and no controller vibration.

### Audio Parameters
- **Codec:** Opus or raw signed 16-bit PCM
- **Sample rate:** 48000 Hz
- **Channels:** 2 (stereo server→client), 1 (mono client→server mic)
- **Capture frame size:** Windows/Linux: 120/240/480/960 sample frames (2.5/5/10/20 ms), default 120. The macOS server uses 480 frames (10 ms). PCM is split into packets of at most 240 stereo frames, keeping each DTLS datagram below the LAN MTU even with a 20 ms capture quantum.
- **Bitrate:** 128 kbps target for stereo Opus. Raw PCM is 1,536 kbps before protocol overhead.
- **Application mode:** OPUS_APPLICATION_RESTRICTED_LOWDELAY

All servers send eight bytes in Settings (0x08). Three little-endian uint16s
give jitter target in ms, frame duration in ms (2 means 2.5 ms) and exact
sample frame count. Byte 6 selects Opus (0) or PCM (1). Byte 7 indicates active
voice QoS (1). The shared client also accepts older two- and four-byte payloads.
Mic return uses mono Opus with 5, 10 or 20 ms frames. A 2.5 ms playback setting
selects 10 ms mic frames.

### Keepalive
- The server sends a keepalive (type 0x02, no payload) every 500 ms to each receiver, including paused receivers. During audio gaps, the desktop can send additional keepalives.
- The client sends a keepalive every second.
- Each side times out after five seconds without authenticated application traffic.

### Control Messages (type 0x03)
The client sends one command byte per packet.
- `0x01` = pause
- `0x02` = resume
- `0x03` = disconnect (the server also sends this when revoking an active peer)
- `0x10` = media play/pause
- `0x11` = media next track
- `0x12` = media previous track
- `0x13` = request media info

The server maps legacy media actions 0x10–0x12 to desktop command 16 and
checks Admin permission. Requesting metadata with 0x13 is open to both roles.

### Disconnect diagnostics
Windows, Linux and macOS servers log `[NET] Peer <name> (<IPv4>:<port>)` with
one of these reasons for the corresponding active-session events.

| Log text | Trigger |
| --- | --- |
| `sent CTRL_DISCONNECT` | The client sent an authenticated disconnect command. |
| `timed out (no packet for 5s)` | No valid application packet arrived for over five seconds. |
| `revoked` | The desktop requested revocation and ended the active session. Saving the pairing change can still fail. |
| `dropped after 5 DTLS send errors` | Five sends failed without an intervening success. Video fragment failures do not count. |

These messages are local diagnostics. The disconnect command carries no reason
field. On Android, Back on the main screen while connected moves the task to
the background and keeps the session open.

## Security (DTLS)

### Threat Model
DTLS protects application traffic on shared LAN and Wi-Fi networks.
- **Passive eavesdropping:** encryption keeps captured application payloads confidential
- **Packet injection:** DTLS integrity checks reject forged packets
- **Replay attacks:** DTLS sequence numbers and anti-replay window

The following risks remain.
- Incorrect approval of mismatching pairing codes (an active first-pair attacker has roughly a one-in-a-million chance per comparison attempt)
- Traffic analysis, discovery spoofing, or denial of service
- Later compromise of a stored PSK: the selected PSK-only DTLS suite does not provide forward secrecy for reconnections
- An attacker with access to the peer storage files on either device

### Implementation
- **Library:** mbedTLS 3.x (fetched via CMake, Apache 2.0 license)
- **Protocol:** DTLS 1.2 with PSK cipher suites
- **Cipher suite:** TLS_PSK_WITH_AES_128_GCM_SHA256
- **PSK length:** 32 bytes (256-bit), derived via X25519 and HKDF-SHA-256. Ephemeral keys use mbedTLS entropy/CTR-DRBG
- **DTLS handshake timeout:** 250–2000 ms retransmission backoff within a 10-second deadline for the handshake and encrypted READY exchange

### Performance impact
Encryption introduces no codec lookahead. Actual CPU cost, network latency and underruns must be measured on the target hardware. Mic packets enter a bounded queue for worker-thread DTLS sends. DTLS state is serialized with receive and teardown.

Each AES-GCM DTLS 1.2 application record adds 37 bytes: a 13-byte record header, an 8-byte explicit nonce and a 16-byte authentication tag. A 480-byte PCM payload plus the 16-byte app header therefore occupies 533 UDP payload bytes (561 bytes including IPv4/UDP headers).

## Latency and jitter buffering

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
  apply only to the queue. Total playback latency can be higher.

## Volume Control
- Capture level depends on the selected desktop source and audio service.
- Clients have independent volume (0–100%) and mute in addition to system
  volume. Android does not apply system volume a second time in its callback.

## Error Handling
- Out-of-order packets: play if within jitter buffer window, drop if too old
- Packet loss or an empty receive queue: platform playback logic handles gaps
  with bounded buffering and silence/fade recovery. Audio packets are never retransmitted.
- DTLS handshake failure: log error, disconnect, client can retry

## Peer Persistence
- **Windows/macOS file:** `approved_peers.txt` beside the server executable.
- **Linux file:** `approved_peers.txt` under `${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-server/`.
- **All servers** store `clientId|clientName|lastConnected(unix)|v2:psk_hex|role`. Only the exact role `admin` grants Admin. New pairings, key changes, four-field records and invalid roles default to `reader`.
- **Expiry:** 30-day sliding window from last connection
- **Legacy format** (no PSK): `clientId|clientName|lastConnected(unix)` — triggers re-pairing for DTLS

Receiver identity and history are stored separately in app-private data. Linux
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
- Dart UI/discovery/history plus native method-channel integrations.
- Android uses Kotlin/JNI, Oboe and MediaCodec. iOS uses RemoteIO and
  AVAudioSession, while macOS uses CoreAudio and AudioConverter. Both Apple
  clients use Swift, VideoToolbox and GameController. All three use
  `common/client_*` for the native
  encrypted connection and playback/mic pipeline.
- Linux: GTK runner + native PulseAudio/PipeWire engine + OpenH264 +
  `/dev/input/event*`, common pairing/DTLS.
- Native dependencies: Opus 1.5.2 and mbedTLS 3.6.2, Oboe 1.9.0 on Android,
  and OpenH264 on Linux.
