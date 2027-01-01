# Per-device desktop controls (Windows and Linux)

On the Windows or Linux server, open **Devices & access** and use the role
selector beside each paired device in **Devices**. Android, iOS, macOS and
Linux clients use the same permissions. New pairings start **Read only**.
Existing Admin grants survive upgrades. Older four-field records and missing,
unrecognized or differently cased roles default to Read only.

- **Read only** allows listening, local volume and mute, pausing that client's
  stream, requesting media metadata, viewing the settings snapshot and
  disconnecting. The oldest connected client owns microphone return, even
  with this role. Ownership passes to the next oldest when it disconnects.
- **Admin** also allows PC media playback commands, changes to the shared
  capture source, microphone destination, codec, packet duration, playback
  buffer and selected [voice cleanup](VOICE_EFFECTS.md) controls. These changes
  affect other clients. Selecting a recording device as the capture source can
  stream a PC microphone to all listeners.
- In **PC settings → PC microphone passthrough**, an Admin can switch the
  selected PC microphone on or off, including turning it off after a device
  disconnect. Without a saved selection the server can use the first
  eligible recording device. Passthrough can remain active after the Admin
  disconnects and resume on server restart. While running, it replaces
  the client mic at the microphone destination. Model, rendering
  device, gain and sample recording are also desktop settings.

The [macOS server](https://github.com/Zigdon-Code-Factory/audiobridge/blob/master/mac/README.md)
also supports roles and snapshots. Admin allows media commands, eligible
video sharing and optional mouse control. Mac audio settings remain local
(`settingsEditable: false`), and virtual controller output is unavailable.

## Video sharing and remote input

**Video sharing** defaults to **on** on supported servers. Every Admin can
see the list of shareable window titles, watch a listed window or display
and request that a window be restored or raised. Each server allows
two simultaneous viewers. On the client, choose **Watch a PC window**.
**Keep in view** can change the window's position or stacking order on the PC.

**Devices → Allow remote control** defaults to **off**. Turning it on permits
all Admin viewers to use the real pointer in their watched window or display.
It also permits a connected gamepad to appear as a virtual Xbox 360 controller
on Windows (ViGEmBus installed separately) or Linux (write access to
`/dev/uinput`). Games on the PC can receive that controller system-wide.
Windows can block clicks on elevated windows or covered areas. Linux display
capture requires X11. See the [Linux guide](https://github.com/Zigdon-Code-Factory/audiobridge/blob/master/linux/README.md)
for XWayland and input limitations.

**Grant Admin only to trusted devices.** There is no protocol command to edit
pairings, roles or the two switches. A viewer with mouse access to the desktop
or AudioBridge window can click the permission controls themselves. Turn off
**Allow remote control** to keep viewing available without mouse or controller
input. Turn off **Video sharing** to stop active video, block listing and capture,
and suspend input. The server saves the switches separately. Check both after
a save error or before sharing again. Audio and Admin audio controls remain
available with both switches off.

## Saved permissions

The fifth field of `approved_peers.txt` is exactly `admin` or `reader`.
A record has the form `clientId|clientName|lastConnected|v2:key|role`.
Keep this file private. Grants follow the authenticated ID and stored key.
Replacing a key resets its role to Read only. Removing a pairing removes its
grant. Pairings expire after 30 days without a connection. Windows and Linux
use a temporary file and atomic replacement. A failed
write restores the previous in-memory role and reports failure to the desktop
selector. Other processes running as the desktop user can access this file.
Windows stores it beside the executable and Linux uses
`${XDG_DATA_HOME:-$HOME/.local/share}/audiobridge-server/`.

## Application and authorization

An active authenticated DTLS session is required. Legacy one-byte PC media
commands and settings requests pass through the same role check and bounded
main-thread queue. The server checks the role, key, session and permission
generation again before applying the change. A downgrade invalidates queued
writes even after a regrant. A write already executing finishes before a
subsequent downgrade. Revoking a pairing also disconnects the peer. A failed
removal write restores the pairing and role, though the session may already
have ended. The UI checks the saved peer list before confirming removal.
Role changes push an encrypted snapshot as soon as one is available.

The GUI tick applies audio changes with the DTLS mutex released so a capture
thread can finish its final send. On Windows, a COM MTA worker returns the
media-session result to the GUI task. Linux uses MPRIS through the session
D-Bus. Failed device selections roll back. The server reports voice cleanup
availability separately from saved preferences and blocks remote edits when
effects are unavailable.

## Wire protocol v1

Servers without control snapshots leave current clients' PC editing and
media controls disabled. Older clients ignore unknown packet types and
can continue streaming. Legacy PC media commands still require Admin.
Linux has supported the owner permission UI and remote audio controls
since 0.3.0. Video and input support arrived in 0.4.0.

Client-to-server **0x0b** has 16 payload bytes encoding four little-endian
32-bit fields (`requestId`, `settingsRevision`, `command`, `signedValue`).
Maximum accepted rate is ten control requests per second per session, with a
32-request global pending queue. The server drops excess requests and
returns a busy rejection when the queue is full. Clients allow one pending
change at a time and time out unconfirmed requests without automatic retries.

| Command | Value |
| --- | --- |
| 0 | 0: request a fresh snapshot (also allowed for readers) |
| 1 | Jitter target, 0–150 ms |
| 2 | Frame duration: 2 (=2.5 ms), 5, 10 or 20 |
| 3 | Codec: 0 Opus, 1 raw PCM |
| 4 | Capture: 0 recording device, 1 system loopback |
| 5, 6 | Input/output index, 0 default, 1–8 enumerated choices |
| 7, 9, 12 | Noise suppression, gate, low cut: 0/1 |
| 8 | Noise attenuation limit, 0–99 dB or 100 for Maximum |
| 10 | Gate threshold: 10–90 |
| 11 | Gate hold: 100–1500 ms |
| 13 | Enable selected local PC mic: 0 off, 1 on |
| 16 | PC media: 0x10 play/pause, 0x11 next, 0x12 previous |

Settings writes require the latest nonzero revision, including device-list
generation. Stale requests fail with a refresh instruction. The server maps
legacy media commands to command 16 with request and revision zero. Current
clients include the revision for media actions too.

Remote selection offers the default and the first eight devices in each list.
The desktop retains its complete list. Both roles receive bounded device
labels, including the current selection outside the first eight choices
and the selected PC mic name even when passthrough is off. There are no
separate endpoint ID fields. On Linux a missing description can cause a
PulseAudio device's internal name to appear as its label.

Server-to-client **0x0b** carries a JSON snapshot with `version`, `admin` and
`settings`. Settings include the revision, audio preferences, device labels,
current selections, capture and effect availability, microphone status and
the `windowVideo` and `windowInput` flags. These flags report server capability
and switch state. The client still needs Admin. The snapshot omits the peer
list, keys, pairing codes, logs and window titles.

Server-to-client **0x0c** reports the application result, for example
`{"request":1,"ok":true,"message":"Applied"}`. Clients keep confirmed settings
until a successful result and matching snapshot arrive. Media actions use
the media result. Permission snapshots expire after three seconds without
an update. Clients disable PC writes until status recovers. The native desktop
loop refreshes snapshots about every 500 ms even while minimized.

**0x0d** carries 16-byte video requests and server JSON replies, including
source lists, stream status and input notices. **0x0e** carries H.264
fragments. **0x0f** carries 52-byte mouse and controller updates tied to
a stream. The server checks Admin for video requests, outgoing video and
incoming input. Input also requires the enabled switches and a matching
viewing session. Video requests and input have separate per-session limits
of 20 and 600 packets per second respectively.

## Validation boundaries

Automated native tests use loopback, isolated test pairings and fake application
callbacks. Flutter/UI tests use fixtures. Linux also has synthetic audio and
MPRIS integration tests. They do not establish audible quality,
driver functionality, physical microphone routing, actual PC media behavior,
Android background-service UX or performance with real phones.
