# AudioBridge Microphone

This Windows 11 x64 prototype uses a capture-only PortCls/WaveRT driver
and a service that creates the recording endpoint while the app is connected.
The [virtual speaker driver](README.md) is independent. The 0.4.1
[Windows server](../README.md) ZIP omits the driver and service. For calls
with the standard release, see the [VB-CABLE setup](../VOICE_EFFECTS.md#one-cable-setup).

## Status

In the original driver validation, the app, service, and unsigned kernel
driver compiled. The INF passed WDK InfVerif `/w`, and Inf2Cat produced the
unsigned catalog with no signability errors or warnings. Automated tests
exercise the actual pipe session handler with a fake driver, including
process termination and audio-buffer behavior.

On 2026-10-30, all four native CTest suites passed. The real-time IPC soak
passed for 180 seconds / 9,000 packets. The updated prefill/expiry queue
also passed its regression checks. PowerShell installer/build scripts passed
syntax checks. SYS and CAT signatures were confirmed as `NotSigned`.

**The [validation history](../../REVIEW.md) records no live Windows recording
endpoint test for this driver through 0.4.1.** The physical phone-mic tests
used VB-CABLE. Kernel-driver signing and the hardware checks below are
still required. The default unsigned build leaves boot settings, certificate
stores, installed drivers and services unchanged.

## Developer test setup (test-signed prototype)

Windows requires a signed kernel driver. Use a Microsoft-signed package for
normal installations. Reserve test signing for a dedicated, recoverable
development system. Run the examples from the repository root after checking
the [build prerequisites](#build).

1. Follow Microsoft's [test-signing guidance](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/the-testsigning-boot-configuration-option).
   The helper requires Secure Boot off. Back up your BitLocker recovery key
   before firmware or boot changes. The helper can suspend BitLocker for one
   reboot. Test mode can display a watermark and prevent some anti-cheat
   software from running.
2. On the prepared test system, run the following in elevated PowerShell
   and reboot.

   ```powershell
   ./windows/driver/enable_test_signing.ps1
   ```

3. Build the app, service and test package as a regular user. The script
   creates or reuses a signing certificate in `Cert:\CurrentUser\My` and
   exports its public certificate beside the driver.

   ```powershell
   cmake --build windows/build --config Release --target audiobridge audiobridge_mic_service
   ./windows/driver/build_microphone.ps1 -TestSign
   ```

4. In elevated PowerShell, install the package you just built. This imports
   the test certificate into the machine's Root and TrustedPublisher stores,
   verifies the catalog with `signtool /pa`, stages the driver and installs
   the service.

   ```powershell
   ./windows/driver/install_microphone.ps1 -TestSigned -ServicePath ./windows/build/Release/audiobridge_mic_service.exe
   ```

5. Launch `audiobridge-server.exe`. When **AudioBridge Microphone** is
   ready, select it under **Audio I/O → Microphone destination** and in
   the calling app. Check **Connection diagnostics** for Windows errors.

To revert the test setup, close AudioBridge, follow the [removal instructions](#removal),
run `./windows/driver/enable_test_signing.ps1 -Disable` as administrator,
reboot and restore the original Secure Boot and BitLocker settings.

## Behavior

1. AudioBridge opens a local pipe to `AudioBridgeMicService`. The client checks
   that the pipe server PID matches the installed, running service before sending
   microphone samples.
2. The service accepts one interactive local client. It creates the fixed
   `SWD\AudioBridge\Microphone` software device using hardware ID
   `AudioBridge\Microphone`. Windows binds the previously staged capture driver.
3. The service waits for PnP startup, then opens the exclusive SYSTEM-only
   `\\.\AudioBridgeMic` control handle. The app receives a success reply only
   after driver readiness. Other applications select **AudioBridge Microphone**
   as their recording input.
4. The app sends the active client or local PC microphone through the
   [voice processing pipeline](../VOICE_EFFECTS.md), then queues 48 kHz
   mono signed 16-bit PCM for the service.
   The service copies fixed, validated messages through buffered IOCTLs. There
   are no writable mappings of kernel memory into user processes.
5. The capture driver clocks its WaveRT buffer from QPC. It prefills 12 ms to
   absorb arrival jitter, outputs silence during starvation, and bounds queued
   audio to 40 ms. A partial unprimed tail expires after 100 ms. The application
   queue also holds up to 40 ms. Measure end-to-end latency separately.
6. Pipe EOF, invalid input, a failed driver write, three seconds without a
   message, or service shutdown closes the control handle and `HSWDEVICE`.
   The service also watches the app process while PnP startup is pending.
   Windows asynchronously removes the active endpoint. A disconnected device
   record and the staged driver remain installed. A stable instance ID retains
   settings across launches. Other apps may still need to reopen their input
   after the endpoint returns. Check each application.

The app prefers the native endpoint once ready when `native_mic=1` (default).
Selecting another **Microphone destination** changes that preference. If the
service or driver is absent at startup, the current receiving device remains
active. If the selected native route later fails, it stays silent while the
app retries. Check **Connection diagnostics** for the Windows error code.

## Build

From the repository root, configure the [Windows server](../README.md#build-from-source)
with the x64 Visual Studio generator before running either build example.
The `audiobridge_mic_service` target uses the static MSVC runtime.

```powershell
cmake --build windows/build --config Release --target audiobridge audiobridge_mic_service
./windows/driver/build_microphone.ps1
```

The driver script requires MSVC Build Tools 2022, Windows SDK 10.0.26100.0, and
matching WDK headers/libraries/tools. It accepts `-WdkRoot` and `-Version`.
It detects either the installed WDK or a project-local Microsoft WDK NuGet
package at `windows/build/wdk/package/c`. The latter avoids a machine-wide WDK
installation. The development build used
`Microsoft.Windows.WDK.x64` version `10.0.26100.1` from NuGet, which contains the
10.0.26100.0 kit. See Microsoft's
[WDK NuGet instructions](https://learn.microsoft.com/en-us/windows-hardware/drivers/install-the-wdk-using-nuget).

The script writes `windows/driver/build/microphone/audiobridge_mic.{sys,inf,cat}`.
The default catalog is **unsigned**. The compiler uses `/kernel /W4 /WX`, and
the driver links with the security-cookie entry point, NX, and integrity flags.

## Installation after signing

For normal Windows systems, obtain a Microsoft-signed kernel package through
the supported driver-signing workflow. See
[Microsoft's release signing documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/develop/signing-a-driver-for-public-release).
Use a dedicated driver-development VM for early kernel/Driver Verifier tests.
The production installer does not bypass kernel signing policy.

From the repository root, use elevated PowerShell after placing the signed
package in its output directory. Adjust `-ServicePath` for a different build
tree or generator.

```powershell
./windows/driver/install_microphone.ps1 -ServicePath ./windows/build/Release/audiobridge_mic_service.exe
```

The script verifies both SYS and INF against the catalog using `signtool /kp`,
stages the package, copies the service into a restricted Program Files directory,
and creates an automatic LocalSystem service. It never installs a permanent
root audio devnode and never removes VB-CABLE. The service sits idle without an
audio endpoint while AudioBridge is closed. Ordinary app launches do not need
elevation once setup is complete.

## Removal

Choose another **Microphone destination**, close AudioBridge and run
`./windows/driver/uninstall_microphone.ps1` in elevated PowerShell to remove
the service, stored device record and staged microphone driver packages.
For a test installation, add `-RemoveTestCertificate` to remove machine
trust for certificates named `AudioBridge Local Test Driver`. The speaker
driver test build can use the same certificate. The current user's personal
certificate remains in place.

Verify removal even if the script reports success. It can miss a failed
lookup or a failure from `sc.exe` or `pnputil.exe`. Run the following
read-only checks in an elevated PowerShell session. After a successful
removal, each query should return no matching entries. Resolve any query
errors before relying on that result.

```powershell
Get-Service | Where-Object Name -eq 'AudioBridgeMicService'
Get-PnpDevice | Where-Object InstanceId -eq 'SWD\AUDIOBRIDGE\MICROPHONE'
Get-WindowsDriver -Online | Where-Object OriginalFileName -like '*\audiobridge_mic.inf'
```

If you requested certificate removal, also check both machine trust stores.

```powershell
Get-ChildItem Cert:\LocalMachine\Root, Cert:\LocalMachine\TrustedPublisher |
    Where-Object Subject -eq 'CN=AudioBridge Local Test Driver'
```

## Validation

The IPC test belongs to the [standalone tests project](../../tests/README.md).
Configure it separately from the server. The filtered CTest command runs
only the target built here.

```powershell
cmake -S tests -B windows/build/security-tests-vs -G "Visual Studio 17 2022" -A x64
cmake --build windows/build/security-tests-vs --config Release --target microphone_test
ctest --test-dir windows/build/security-tests-vs -C Release -R '^microphone$' --output-on-failure
./windows/build/security-tests-vs/Release/microphone_test.exe --soak 180
```

The soak sends 9,000 messages at 50 packets/second (48 kHz, 960 samples each)
through the production session handler and checks cleanup. It uses a fake
driver backend, so it cannot verify PnP, audio quality, kernel correctness,
endpoint enumeration, or real driver removal.

Run the following checks before release on a signed or test-signed development system.

- Confirm that the microphone is absent before launching AudioBridge, appears
  after launch, and remains absent after closing or forcibly terminating it.
  Repeat rapid launch/exit, service stop/restart, startup cancellation, and
  sleep/resume. Check for leaked handles, timers, and devices.
- Open the endpoint in shared-mode WASAPI and a voice application. Feed known
  PCM/tone data and verify sample format, channels, level, timing, absence of
  repeated stale samples, silence on mute/disconnect, and overflow recovery.
- Run encrypted Pixel mic audio for at least three minutes, including bursty
  delivery, disconnect/reconnect, mic toggle, and application/device changes.
  Measure underruns and latency and listen for audio defects.
- Use Driver Verifier and the applicable Windows audio HLK tests. Exercise
  malformed formats, IOCTL lengths, multiple capture attempts, pending I/O,
  PnP surprise removal, and application crashes while the endpoint is open.
- Check that an unelevated interactive app can use the service, while remote,
  noninteractive, low-integrity, and competing pipe-server attempts are denied.

Device lifetime follows the documented
[SwDeviceClose contract](https://learn.microsoft.com/en-us/windows/win32/api/swdevice/nf-swdevice-swdeviceclose).
