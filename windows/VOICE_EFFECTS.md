# Microphone routing and voice effects (Windows and Linux)

The Windows and Linux servers can filter the returned client microphone after
Opus decoding, or process a local PC microphone instead, before delivering it
to the configured microphone destination. PC playback is a separate encrypted
network stream. These instructions cover Windows. On Linux use the built-in
virtual source and [Linux server routing guide](https://github.com/Zigdon-Code-Factory/audiobridge/blob/master/linux/README.md).
The macOS server lacks this processing pipeline.

The native C++ pipeline adapts the audio processing in
[Open Broadcast](https://github.com/Zigdon-Code-Factory/open-broadcast), reviewed at
commit `72af5bf60c8c66bbe0b6bc68b27660e01625a37c`. It uses the same streaming
DeepFilterNet3/Silero approach without running Open Broadcast or Python on the PC
at runtime. Open Broadcast's video effects are not part of this integration.

## One-cable setup

1. In **Audio I/O**, set **Capture** to **System audio**. Under **Send PC audio**,
   choose the playback device used by Windows, your game and your calling app
   (for example Voicemeeter Input).
2. Set **Microphone destination** to **CABLE Input (VB-Audio Virtual Cable)**.
   If it is missing, use **Setup guide** to find the official VB-CABLE download
   and relaunch AudioBridge after installation.
3. In Discord, Zoom or your game, choose **CABLE Output** as the microphone.
   Choose the playback device from step 1 for that app's speakers.
4. Leave **Use a PC microphone** off. Enable the first connected client's
   microphone and check the meter in AudioBridge, then the calling app.
   When that client disconnects, the next oldest connection takes over.
5. Listen through headphones connected to the client. Stop other processors
   such as Open Broadcast if they also write to CABLE Input.

One installed VB-CABLE is sufficient. Do not send other applications' playback to
CABLE Input, capture CABLE Input as PC-to-phone audio, or route the mic back into
its own Voicemeeter bus. Independent game/music/call mixes may use Voicemeeter's
existing virtual buses with the same cable.

## PC microphone passthrough

Under **Audio I/O**, select a **PC microphone** and turn on **Use a PC
microphone**. Its audio goes through the same cleanup settings to the
**Microphone destination** above it, so calling apps can keep using CABLE
Output. AudioBridge ignores client microphone audio while the PC microphone
runs. It filters out likely feedback sources by name, including AudioBridge
endpoints, Stereo Mix and the matching virtual cable adapter. If the PC
microphone disconnects, the eligible client's mic can supply audio while
the server retries. An [Admin client](DEVICE_PERMISSIONS.md) can turn on
passthrough even if you have never selected a microphone. The server can
then use the first eligible recording device. Passthrough can stay on
after the client disconnects and resume on restart. Turn off **Use a PC
microphone** when finished.

If Windows keeps lowering the microphone's input level (Sound settings →
Recording → Levels), turn off automatic gain in other software that holds the
microphone, such as vendor noise suppression or a calling app's "automatically
adjust microphone volume" option. AudioBridge never changes the Windows level.

**AudioBridge Microphone** requires the separate driver and service. The
standard release leaves Windows default devices unchanged. Use headphones
to avoid feeding speaker audio into the mic. Noise removal cannot cancel
acoustic echo.

## Controls

Open **Audio Processing** to adjust the active microphone. These effects
apply to the microphone destination. The **Send PC audio** stream uses its
own capture source.

- **Noise removal** offers nine 48 kHz streaming models, including one optional export.
  - **DeepFilterNet3** (default, CPU, 12.3 MB): 32 ms model delay, balanced quality and light CPU load (0% GPU).
  - **FastEnhancer-L** (CPU, 4.4 MB): stock 48 kHz streaming enhancement with 17 ms model delay (0% GPU).
  - **FastEnhancer-L v5 (Fine-tune)** uses the stock architecture fine-tuned for noisy calls. It has a 17 ms model delay. Choose CPU (4.8 MB) or a DirectML GPU (12.4 MB).
  - **GarbleRestoreNet v6 (Distilled)** uses a 10 ms model delay and an independent streaming network trained with FastEnhancer-L v5 as its teacher. The same 10.9 MB export runs on CPU and DirectML.
  - **OpenAL Tiny (Preview)** uses a 7.3 MB streaming checkpoint with 10 ms model delay. It was fine-tuned on 2,000 scenes rendered with OpenAL Soft. Select the integrated Radeon to offload the CPU, or use the CPU while gaming.
  - **FastEnhancer-L OpenAL (Fine-tune)** adds a 17 ms model delay. Use the 9800X3D CPU for moving room noise. A discrete DirectML GPU can offload the CPU. The integrated Radeon exceeded its 4.17 ms hop budget in testing.
  - **OpenAL Tiny (Refined)** uses a 7.7 MB checkpoint, adds a 10 ms model delay and supports CPU and DirectML. Its additional recurrent layer learns when to suppress moving sounds and when to preserve speech. Choose the integrated Radeon for offload or the CPU to keep both GPUs available.
  - **DPDFNet8 HR** (CPU, 14.2 MB): 50 ms model delay, heavier 8-block dual-path RNN model for tougher noise and reverb (0% GPU).
  - **Inworld Realtime** (Discrete GPU · DirectML FP16, 129.4 MB): 53 ms model delay, 58M-parameter FP16 streaming voice isolator with GPU state buffers. Requires the optional `inworld_realtime_fp16.onnx` export (included by packaging only if present).

  Measured p95 inference time per hop on a Ryzen 7 9800X3D (two CPU threads) and DirectML GPUs. The 0.2.9 measurements used 1,200 stateful calls per device after 160 warmup calls. Earlier models used 500 calls after 100 warmup calls.

  | Model | Hop budget | CPU | Integrated Radeon | RX 6900 XT |
  | --- | ---: | ---: | ---: | ---: |
  | FastEnhancer-L v5 | 4.17 ms | 2.14 ms | 4.64 ms | 0.99 ms |
  | GarbleRestoreNet v6 | 10 ms | 5.40 ms | 4.00 ms | 2.46 ms |
  | OpenAL Tiny (Preview) | 10 ms | 1.23 ms | 1.39 ms | 0.78 ms |
  | FastEnhancer-L OpenAL (Fine-tune) | 4.17 ms | 3.60 ms | 5.78 ms | 4.97 ms |
  | OpenAL Tiny (Refined) | 10 ms | 1.94 ms | 1.79 ms | 1.55 ms |

  These times cover inference on consecutive hops. In a separate one-minute paced run on the integrated Radeon, refined Tiny met 5,986 of 6,000 deadlines. Inference p95 was 4.09 ms, with one call above 10 ms. Deadline counts include Windows wake-up time. The earlier preview met 11,984 of 12,000 deadlines across two runs. Model delay is the network's fixed audio delay.

  On 80 held-out OpenAL scenes, mean speech SI-SDR was 15.18 dB for FastEnhancer-L OpenAL, 10.01 dB for refined Tiny and 9.53 dB for the preview. On the 16 rolling-chair scenes, refined Tiny gained 1.49 dB over the preview. Its output averaged 14.60 dB quieter during the pauses of 73 scenes with measurable microphone noise. On a separate 18-clip call check, the preview averaged 11.92 dB and the refined model averaged 11.15 dB.
  These historical Windows measurements predate 0.4.1. Linux uses CPU or available CUDA/ROCm/MIGraphX execution providers. See [Linux GPU setup](https://github.com/Zigdon-Code-Factory/audiobridge/blob/master/linux/README.md#gpu-acceleration).

  Expand **Model & rendering device** to switch models, inspect the comparison
  table or pick a specific DirectML GPU. **Auto GPU** selects the adapter with
  the most dedicated video memory. If the UI reports dropped audio, try a
  lighter model or another device. **Mic → post-processed** estimates source
  time plus model delay and processing time. The source estimate uses 10 ms
  for a PC mic or 12.5 ms plus half the available network round-trip time
  for a client mic. It excludes playback and calling-app latency.

  **Strength** limits attenuation to 6/10/15/20/30 dB or **Maximum**.
  Lower values retain more room sound. Dry audio is delayed to align with
  the active model before mixing.
- **Voice gate** uses Silero VAD. Expand **Fine-tune audio & gate** for
  **Speech threshold**, **Gate hold** (0.1–1.5 seconds) and **Reduce low rumble**
  (80 Hz high-pass). **Level after cleanup** adds up to 12 dB with a peak
  limiter when noise removal is active at nonzero strength.
- **Record sample** captures up to 10 seconds of the active client/PC mic into memory.
  Stop to generate aligned Original/Processed versions. The playback bar provides
  play/pause and seeking. Switching versions preserves position. Effect changes
  re-render the processed recording on a separate worker. Playback uses the PC's
  default output (and reaches the phone if that device is being streamed).
- Closing AudioBridge discards recordings. They are not saved or uploaded.

The Windows server saves settings in `audiobridge_settings.txt` beside the
executable. Linux uses its XDG server data directory.

If **Effects unavailable** appears, the server passes microphone audio through
unprocessed. Check `[VOICE]` entries in `audiobridge.log` beside the executable.
For an optional model or GPU failure, try a bundled CPU model such as
DeepFilterNet3. For missing files, restore the DLLs and `voice-models/` from
the same release, then relaunch the server.

## Build and verification

CMake fetches ONNX Runtime DirectML **1.24.4** and DirectML **1.15.4** for
Windows x64 with archive checksums. The standard-library-only `voice_models.py`
fetches pinned DeepFilterNet, FastEnhancer, DPDFNet and Silero models/notices
and verifies model bytes. The v5 and v6 checkpoints are copied from `models/`.
The OpenAL Tiny and FastEnhancer OpenAL checkpoints are embedded in the Windows
executable (bundled as model files on Linux). Python is only needed at build
time. Keep `onnxruntime.dll`, `onnxruntime_providers_shared.dll`, `DirectML.dll`
and the complete `voice-models/` beside `audiobridge-server.exe`.
Windows ARM and 32-bit builds are not supported by this runtime package.
Preserve the model notices and `licenses/onnxruntime/`, `licenses/directml/`
when distributing the build. The Windows ZIP collects the model notices in
`licenses/voice-models/`. The Linux CPU/CUDA runtime is ONNX Runtime 1.24.4.
Other supported providers require a compatible external build.

After configuring the Windows server from the repository root, run the
following commands. CMake registers `voice_ui` when it finds Node.js during
configuration.

```powershell
cmake --build windows/build --config Release --target audiobridge voice_effects_test
ctest --test-dir windows/build -C Release -R voice_ --output-on-failure
```

The real-model regression checks cover arbitrary phone packet sizes, bypass,
high-pass response, aligned strength mixing, VAD closure/reset, recording,
re-rendering, and missing-model passthrough. Inference is kept off the network
thread. The live input queue is bounded to 100 ms. Overflow drops stale samples
and resets model state. Ownership changes reset model history and finish an
active recording so unrelated phones are not combined. The UI reports effect
load/inference failures and retains unprocessed microphone return.
Output is delivered in at most 512-sample batches to stay within the native
microphone's packet limit. During output-device reconfiguration, the server
drops audio to keep the encrypted network callback responsive.

Verify phone-to-PC latency, subjective quality, Bluetooth routing and acoustic
echo separately with your phone and a call.

## Dependencies and model sources

- ONNX Runtime 1.24.4 (MIT): https://github.com/microsoft/onnxruntime/tree/v1.24.4
- DirectML 1.15.4: https://www.nuget.org/packages/Microsoft.AI.DirectML/1.15.4
- DeepFilterNet / torchDF streaming export (MIT/Apache-2.0):
  https://github.com/grazder/DeepFilterNet/tree/408414f2bdb9ed772580558d1c3ec26c5dc002d7
- FastEnhancer-L 48 kHz streaming export (MIT):
  https://github.com/aask1357/fastenhancer/releases/tag/onnx-48khz-v1
- DPDFNet8 HR 48 kHz streaming export (Apache-2.0):
  https://github.com/ceva-ip/DPDFNet / https://huggingface.co/Ceva-IP/DPDFNet
- Silero VAD v6.2.3 (MIT): https://github.com/snakers4/silero-vad/tree/v6.2.3

The pinned model URLs and SHA-256 values are recorded in `voice_models.py`.
