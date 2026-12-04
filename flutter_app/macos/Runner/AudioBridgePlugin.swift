import AVFoundation
import CoreAudio
import FlutterMacOS
import Foundation

/// macOS side of the "com.audiobridge/audio" method channel (mirrors ios/Runner/AudioBridgePlugin.swift).
/// CoreAudio DefaultOutput (playback), HALOutput + AudioConverter (microphone) and the encrypted
/// DTLS/pairing connection live in native/audiobridge_macos.cpp.
final class AudioBridgePlugin: NSObject, FlutterPlugin {
  private static var shared: AudioBridgePlugin?

  private let channel: FlutterMethodChannel
  /// Serializes CoreAudio start/stop/rebuild operations so they never race or block the main thread.
  private let audioQueue = DispatchQueue(label: "com.audiobridge.macos-audio", qos: .userInitiated)
  /// Connect blocks for up to ~45 s while pairing; disconnect must be able to run meanwhile.
  private let networkQueue = DispatchQueue(
    label: "com.audiobridge.macos-network", qos: .userInitiated, attributes: .concurrent)

  // Owned by audioQueue.
  private var captureWanted = false
  private var micSource = "auto"

  private init(channel: FlutterMethodChannel) {
    self.channel = channel
    super.init()
  }

  static func register(with registrar: FlutterPluginRegistrar) {
    let channel = FlutterMethodChannel(
      name: "com.audiobridge/audio", binaryMessenger: registrar.messenger)
    let plugin = AudioBridgePlugin(channel: channel)
    shared = plugin
    registrar.addMethodCallDelegate(plugin, channel: channel)
    ab_set_event_handler { generation, method, data in
      guard let method = method else { return }
      let name = String(cString: method)
      let payload = data.map { String(cString: $0) } ?? ""
      DispatchQueue.main.async {
        guard generation == 0 || generation == ab_current_network_op() else { return }
        AudioBridgePlugin.shared?.channel.invokeMethod(name, arguments: payload)
      }
    }
    plugin.observeDefaultInputChanges()
    plugin.observeHeadsetMute()
  }

  func handle(_ call: FlutterMethodCall, result: @escaping FlutterResult) {
    switch call.method {
    case "requestPermissions":
      requestRecordPermission { _ in }
      result(nil)

    case "getAppDirectory":
      result(appDirectory())

    case "startAudio":
      audioQueue.async {
        let started = ab_player_start()
        DispatchQueue.main.async { result(started) }
      }

    case "stopAudio":
      audioQueue.async {
        ab_player_stop()
        DispatchQueue.main.async { result(nil) }
      }

    case "feedAudio":
      if let typed = call.arguments as? FlutterStandardTypedData {
        typed.data.withUnsafeBytes { raw in
          if let base = raw.bindMemory(to: UInt8.self).baseAddress {
            ab_player_feed(base, Int32(clamping: raw.count))
          }
        }
      }
      result(nil)

    case "getLatency":
      result(ab_get_audio_state().playing ? ab_player_latency_ms() : 0.0)

    case "getLatencyBreakdown":
      let playing = ab_get_audio_state().playing
      result([
        "jitterBufferMs": playing ? ab_player_latency_ms() : 0.0,
        "outputBufferMs": playing ? ab_player_output_latency_ms() : 0.0,
      ])

    case "startRecording":
      startRecording(arguments: call.arguments as? [String: Any] ?? [:], result: result)

    case "stopRecording":
      audioQueue.async {
        self.captureWanted = false
        self.setSystemInputMuted(false)
        ab_mic_stop()
        DispatchQueue.main.async { result(nil) }
      }

    case "setMicMuted":
      let muted = call.arguments as? Bool ?? false
      ab_mic_set_muted(muted)
      setSystemInputMuted(muted)
      result(nil)

    case "setMuted":
      ab_player_set_muted(call.arguments as? Bool ?? false)
      result(nil)

    case "setVolume":
      ab_player_set_volume(Float(call.arguments as? Double ?? 1.0))
      result(nil)

    case "updateServiceState":
      // Android updates its foreground-service notification here; macOS needs no notification.
      result(nil)

    case "connect":
      let args = call.arguments as? [String: Any] ?? [:]
      let ip = args["ip"] as? String ?? ""
      let port = args["port"] as? Int ?? 4012
      let deviceName = args["deviceName"] as? String ?? "AudioBridge Client"
      let deviceId = args["deviceId"] as? String ?? ""
      let psk = args["pskHex"] as? String ?? ""
      let gen = ab_begin_network_op()
      networkQueue.async {
        var reply = "error|Connection failed"
        if let raw = ab_connect_gen(ip, Int32(clamping: port), deviceName, deviceId, psk, gen) {
          reply = String(cString: raw)
          ab_free_string(raw)
        }
        DispatchQueue.main.async { result(reply) }
      }

    case "disconnect":
      let gen = ab_begin_network_op()
      networkQueue.async {
        ab_disconnect_gen(gen)
        DispatchQueue.main.async { result(nil) }
      }

    case "sendControl":
      ab_send_control(Int32(truncatingIfNeeded: call.arguments as? Int ?? 0))
      result(nil)

    case "sendDesktopControl":
      guard let args = call.arguments as? [String: Any],
        let request = args["request"] as? Int,
        let revision = args["revision"] as? Int,
        let command = args["command"] as? Int,
        let value = args["value"] as? Int
      else {
        result(FlutterError(code: "invalid_control", message: "Invalid desktop control request", details: nil))
        return
      }
      result(
        ab_send_desktop_control(
          Int32(truncatingIfNeeded: request), Int32(truncatingIfNeeded: revision),
          Int32(truncatingIfNeeded: command), Int32(truncatingIfNeeded: value)))

    case "sendKeepalive":
      ab_send_keepalive()
      result(nil)

    case "sendPing":
      ab_send_ping()
      result(nil)

    case "getRtt":
      result(ab_get_rtt())

    case "isConnected":
      result(ab_is_connected())

    case "isDtlsActive":
      result(ab_is_dtls_active())

    case "getAudioLevels":
      result(["output": Double(ab_player_output_peak()), "input": 0.0])

    case "getAudioState":
      let audio = ab_get_audio_state()
      var state = micStateMap()
      state["playing"] = audio.playing
      state["muted"] = audio.muted
      state["volume"] = Double(audio.volume)
      state["systemVolume"] = Double(ab_player_system_volume())
      result(state)

    default:
      result(FlutterMethodNotImplemented)
    }
  }

  // MARK: - Microphone

  private func startRecording(arguments: [String: Any], result: @escaping FlutterResult) {
    let source = arguments["micSource"] as? String ?? "auto"
    let muted = arguments["muted"] as? Bool ?? false
    requestRecordPermission { granted in
      guard granted else {
        result(
          FlutterError(
            code: "PERMISSION_DENIED",
            message: "Microphone access is off for AudioBridge. Turn it on in System Settings > Privacy & Security > Microphone.",
            details: nil))
        return
      }
      self.audioQueue.async {
        self.micSource = source
        ab_mic_set_muted(muted)
        self.setSystemInputMuted(muted)
        let rc = ab_mic_start(source)
        self.captureWanted = (rc == 0)
        if rc != 0 {
          self.setSystemInputMuted(false)
        }
        DispatchQueue.main.async {
          if rc == 0 {
            result(true)
          } else if rc == 1 {
            result(FlutterError(code: "NO_HANDSET_MIC", message: "macOS could not find the built-in microphone.", details: nil))
          } else if rc == 3 {
            result(FlutterError(code: "NO_BLUETOOTH_MIC", message: "macOS could not find a Bluetooth microphone.", details: nil))
          } else if source == "phone" {
            result(FlutterError(code: "HANDSET_MIC_FAILED", message: "macOS could not open the built-in microphone.", details: nil))
          } else {
            result(false)
          }
        }
      }
    }
  }

  private func micStateMap() -> [String: Any] {
    let audio = ab_get_audio_state()
    return [
      "micRequested": audio.mic_requested,
      "recording": audio.mic_capturing,
      "micMuted": audio.mic_muted,
    ]
  }

  private func sendMicState() {
    DispatchQueue.main.async {
      self.channel.invokeMethod("onMicState", arguments: self.micStateMap())
    }
  }

  private func requestRecordPermission(_ completion: @escaping (Bool) -> Void) {
    switch AVCaptureDevice.authorizationStatus(for: .audio) {
    case .authorized:
      DispatchQueue.main.async { completion(true) }
    case .notDetermined:
      AVCaptureDevice.requestAccess(for: .audio) { granted in
        DispatchQueue.main.async { completion(granted) }
      }
    default:
      DispatchQueue.main.async { completion(false) }
    }
  }

  private func setSystemInputMuted(_ muted: Bool) {
    if #available(macOS 14.0, *) {
      try? AVAudioApplication.shared.setInputMuted(muted)
    }
  }

  /// macOS 14+: keep app soft mute synced with AirPods stem press / system input mute.
  private func observeHeadsetMute() {
    guard #available(macOS 14.0, *) else { return }
    do {
      try AVAudioApplication.shared.setInputMuteStateChangeHandler { muted in
        ab_mic_set_muted(muted)
        AudioBridgePlugin.shared?.sendMicState()
        return true
      }
    } catch {
      NSLog("[AudioBridge] macOS input mute handler unavailable: \(error)")
    }
  }

  /// Rebuild microphone capture when macOS switches the default input device in "auto" mode.
  private func observeDefaultInputChanges() {
    var address = AudioObjectPropertyAddress(
      mSelector: kAudioHardwarePropertyDefaultInputDevice,
      mScope: kAudioObjectPropertyScopeGlobal,
      mElement: kAudioObjectPropertyElementMain)
    AudioObjectAddPropertyListenerBlock(
      AudioObjectID(kAudioObjectSystemObject), &address, audioQueue
    ) { [weak self] _, _ in
      guard let self = self, self.captureWanted, self.micSource == "auto" else { return }
      let rc = ab_mic_start("auto")
      if rc != 0 {
        self.captureWanted = false
        self.setSystemInputMuted(false)
      }
      self.sendMicState()
    }
  }

  // MARK: - Storage

  private func appDirectory() -> String? {
    let manager = FileManager.default
    guard let base = manager.urls(for: .applicationSupportDirectory, in: .userDomainMask).first else {
      return nil
    }
    let directory = base.appendingPathComponent("AudioBridge", isDirectory: true)
    try? manager.createDirectory(at: directory, withIntermediateDirectories: true)
    return directory.path
  }
}
