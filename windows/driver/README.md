# AudioBridge Virtual Speakers (`audiobridge_vad.sys`)

For the app-lifetime **AudioBridge Microphone** capture driver, service, build,
signing status, and validation steps, see [MICROPHONE.md](MICROPHONE.md).
The speaker/tap driver documented below is independent.

This experimental Windows 10/11 x64 **WaveRT virtual speaker driver** provides
a direct tap for PC playback capture. The [Windows server](../README.md) uses
WASAPI loopback for ordinary playback. The 0.4.1 ZIP includes neither driver.
For routing a microphone into a calling app, see the
[one-cable setup](../VOICE_EFFECTS.md#one-cable-setup).

## Capture behavior

1. Route the application's playback to **AudioBridge Virtual Speakers**.
   In **Audio I/O**, set **Capture** to **System audio** and select that
   endpoint under **Send PC audio**. The default device works only if it
   resolves to AudioBridge Virtual Speakers.
2. The server checks the endpoint name before opening `\\.\AudioBridgeTap`.
   It maps the shared ring buffer and registers a notification event. The
   driver copies rendered frames into the ring as 48 kHz stereo floats.
   If tap initialization fails, the server tries WASAPI loopback.
3. Check **Connection diagnostics** for **Kernel tap active** during streaming.
   In `audiobridge.log`, look for `[CAPTURE] Attached to Direct Kernel WaveRT Tap`
   and the reported frame count.

The WaveRT stream starts with a 128-frame quantum (2.67 ms at 48 kHz).
The buffer size and notification count determine the negotiated quantum,
with a 48-frame (1 ms) minimum. A silent companion `IAudioClient3` render
stream requests the minimum shared engine period when it is below the
default. Actual periods can vary. End-to-end latency requires measurement.

## Building and signing on Windows 11

From the repository root, use Visual Studio 2022 Build Tools or Community
and matching Windows SDK and WDK headers and libraries (10.0.26100.0).
The following build writes `audiobridge_vad.sys` and its INF under
`windows/driver/build/`.

```powershell
.\windows\driver\build_driver.ps1
```

Follow Microsoft's [driver signing guidance](https://learn.microsoft.com/en-us/windows-hardware/drivers/develop/signing-a-driver-for-public-release)
for distribution. Reserve `-TestSign` for a dedicated driver-development
system. The script creates or reuses a user certificate and attempts to
generate and sign the catalog and driver if the tools are present. It can
print success even when a tool is missing or fails. Verify the signatures
and catalog membership of the final package before installation.

The separate elevated `windows/driver/install_driver.ps1` uses WDK DevGen
when available to create the root device and PnPUtil to stage the package.
Staging alone may leave the endpoint absent. Verify it in Windows Sound
settings and check the capture log.

The 0.3.2 release reported no new live speaker-driver validation. The
[validation history](../../REVIEW.md) does not establish 0.4.1 driver
performance. Test kernel stability, routing, actual capture periods,
underruns and latency on the target system before relying on it.
