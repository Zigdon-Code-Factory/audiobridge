import AVFoundation
import Flutter
import UIKit

/// iOS side of the "com.audiobridge/audio" method channel (Android: MainActivity.kt).
/// Owns AVAudioSession; playback, microphone and the encrypted connection run in the
/// native engine (native/audiobridge_ios.cpp), reached through native/audiobridge_ios.h.
final class AudioBridgePlugin: NSObject, FlutterPlugin {
  private static var shared: AudioBridgePlugin?

  /// Requested hardware I/O buffer (128 frames at 48 kHz). Raise it if playback crackles.
  private static let preferredIOBufferDuration: TimeInterval = 0.003

  private enum SessionError: Error {
    case noHandsetMic
    case noBluetoothMic
  }

  private let channel: FlutterMethodChannel
  /// Serializes AVAudioSession changes and RemoteIO rebuilds, which can block for a while.
  private let audioQueue = DispatchQueue(label: "com.audiobridge.audio-session", qos: .userInitiated)
  /// Connect blocks for up to ~45 s while pairing; disconnect must be able to run meanwhile.
  private let networkQueue = DispatchQueue(
    label: "com.audiobridge.network", qos: .userInitiated, attributes: .concurrent)

  // Owned by audioQueue.
  private var playbackWanted = false
  private var captureWanted = false
  private var micSource = "auto"
  private var recoveryGeneration = 0
  /// Route after the last session/unit rebuild; our own category changes also post route changes.
  private var appliedRoute = ""

  private init(channel: FlutterMethodChannel) {
    self.channel = channel
    super.init()
  }

  static func register(with registrar: FlutterPluginRegistrar) {
    let channel = FlutterMethodChannel(
      name: "com.audiobridge/audio", binaryMessenger: registrar.messenger())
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
    plugin.observeAudioSession()
    plugin.observeHeadsetMute()
  }

  func handle(_ call: FlutterMethodCall, result: @escaping FlutterResult) {
    switch call.method {
    case "requestPermissions":
      // Ask up front, like Android: a prompt during connect would outlast Dart's mic timeout.
      requestRecordPermission { _ in }
      result(nil)

    case "getAppDirectory":
      result(appDirectory())

    case "startAudio":
      audioQueue.async {
        self.recoveryGeneration += 1
        self.playbackWanted = true
        let started = (try? self.applyAudio()) ?? false
        if !started {
          self.playbackWanted = false
          _ = try? self.applyAudio()
        }
        DispatchQueue.main.async { result(started) }
      }

    case "stopAudio":
      audioQueue.async {
        self.recoveryGeneration += 1
        self.playbackWanted = false
        _ = try? self.applyAudio()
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
      let session = AVAudioSession.sharedInstance()
      result([
        "jitterBufferMs": playing ? ab_player_latency_ms() : 0.0,
        "outputBufferMs": playing ? (session.outputLatency + session.ioBufferDuration) * 1000.0 : 0.0,
      ])

    case "startRecording":
      startRecording(arguments: call.arguments as? [String: Any] ?? [:], result: result)

    case "stopRecording":
      audioQueue.async {
        self.recoveryGeneration += 1
        self.captureWanted = false
        ab_mic_set_muted(false)
        self.setSystemInputMuted(false)
        _ = try? self.applyAudio()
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
      // Android updates its foreground-service notification here. iOS keeps the app
      // running in the background through the "audio" background mode instead.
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
      state["systemVolume"] = Double(AVAudioSession.sharedInstance().outputVolume)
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
            message: "Microphone access is off for AudioBridge. Turn it on in Settings > Privacy & Security > Microphone.",
            details: nil))
        return
      }
      self.audioQueue.async {
        self.recoveryGeneration += 1
        self.micSource = source
        ab_mic_set_muted(muted)
        self.setSystemInputMuted(muted)
        self.captureWanted = true
        var started = false
        var failure: Error?
        do {
          started = try self.applyAudio()
        } catch {
          failure = error
        }
        if !started {
          // Keep PC audio playing without the microphone.
          self.captureWanted = false
          ab_mic_set_muted(false)
          self.setSystemInputMuted(false)
          _ = try? self.applyAudio()
        }
        DispatchQueue.main.async {
          if started {
            result(true)
          } else if let error = failure as? SessionError, error == .noHandsetMic {
            result(FlutterError(code: "NO_HANDSET_MIC", message: "iOS could not find the built-in microphone.", details: nil))
          } else if let error = failure as? SessionError, error == .noBluetoothMic {
            result(FlutterError(code: "NO_BLUETOOTH_MIC", message: "iOS could not find a Bluetooth microphone.", details: nil))
          } else if source == "phone" {
            result(FlutterError(code: "HANDSET_MIC_FAILED", message: "iOS could not open the built-in microphone.", details: nil))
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

  /// Keeps the system mute state (AirPods press, Control Center) in step with the app's soft mute.
  private func setSystemInputMuted(_ muted: Bool) {
    if #available(iOS 17.0, *) {
      try? AVAudioApplication.shared.setInputMuted(muted)
    }
  }

  /// iOS 17+: pressing the AirPods stem while the mic is live toggles mute, like the
  /// Android headset double-tap. On iOS, AVAudioApplication posts
  /// inputMuteStateChangeNotification (setInputMuteStateChangeHandler is macOS-only).
  private func observeHeadsetMute() {
    guard #available(iOS 17.0, *) else { return }
    NotificationCenter.default.addObserver(
      self, selector: #selector(handleInputMuteStateChange(_:)),
      name: AVAudioApplication.inputMuteStateChangeNotification,
      object: nil)
  }

  @available(iOS 17.0, *)
  @objc private func handleInputMuteStateChange(_ notification: Notification) {
    guard let muted = (notification.userInfo?[AVAudioApplication.muteStateKey] as? NSNumber)?.boolValue
    else { return }
    ab_mic_set_muted(muted)
    sendMicState()
  }

  private func requestRecordPermission(_ completion: @escaping (Bool) -> Void) {
    if #available(iOS 17.0, *) {
      AVAudioApplication.requestRecordPermission { granted in
        DispatchQueue.main.async { completion(granted) }
      }
    } else {
      AVAudioSession.sharedInstance().requestRecordPermission { granted in
        DispatchQueue.main.async { completion(granted) }
      }
    }
  }

  // MARK: - Audio session

  /// Brings AVAudioSession and the RemoteIO unit to the wanted state. audioQueue only.
  /// Returns false if the I/O unit could not start; throws if the session could not be set up.
  private func applyAudio() throws -> Bool {
    ab_audio_halt()  // The session must not change under a running I/O unit.
    let session = AVAudioSession.sharedInstance()
    defer { appliedRoute = routeSignature(session) }
    guard playbackWanted || captureWanted else {
      _ = ab_audio_apply(false, false)
      try? session.setActive(false, options: .notifyOthersOnDeactivation)
      return true
    }
    try configureSession(session)
    return ab_audio_apply(playbackWanted, captureWanted)
  }

  private func routeSignature(_ session: AVAudioSession) -> String {
    let route = session.currentRoute
    let ports = route.inputs.map { "in:\($0.portType.rawValue):\($0.uid)" }
      + route.outputs.map { "out:\($0.portType.rawValue):\($0.uid)" }
    return ports.sorted().joined(separator: "|")
  }

  private func configureSession(_ session: AVAudioSession) throws {
    var useBluetoothMic = false
    if captureWanted {
      // Same rule as Android: "auto" uses the headset mic when a Bluetooth headset is
      // connected. The hands-free (HFP) link that carries it is lower quality than A2DP.
      useBluetoothMic = micSource == "bluetooth" || (micSource == "auto" && bluetoothAudioConnected(session))
      var options: AVAudioSession.CategoryOptions = [.defaultToSpeaker, .allowBluetoothA2DP]
      if useBluetoothMic { options.insert(.allowBluetooth) }
      try session.setCategory(.playAndRecord, mode: .default, options: options)
    } else {
      try session.setCategory(.playback, mode: .default, options: [])
    }
    try? session.setPreferredSampleRate(48_000)
    try? session.setPreferredIOBufferDuration(Self.preferredIOBufferDuration)
    try session.setActive(true)

    guard captureWanted else { return }
    let inputs = session.availableInputs ?? []
    if micSource == "phone" {
      guard let builtIn = inputs.first(where: { $0.portType == .builtInMic }) else {
        throw SessionError.noHandsetMic
      }
      try session.setPreferredInput(builtIn)
    } else if micSource == "bluetooth" {
      guard let headset = inputs.first(where: { $0.portType == .bluetoothHFP }) else {
        throw SessionError.noBluetoothMic
      }
      try session.setPreferredInput(headset)
    } else {
      // nil restores the system default (e.g. a wired headset mic) when no Bluetooth mic is used.
      let headset = useBluetoothMic ? inputs.first(where: { $0.portType == .bluetoothHFP }) : nil
      try? session.setPreferredInput(headset)
    }
  }

  private func bluetoothAudioConnected(_ session: AVAudioSession) -> Bool {
    let bluetooth: [AVAudioSession.Port] = [.bluetoothA2DP, .bluetoothHFP, .bluetoothLE]
    return session.currentRoute.outputs.contains { bluetooth.contains($0.portType) }
  }

  private func observeAudioSession() {
    let center = NotificationCenter.default
    let session = AVAudioSession.sharedInstance()
    center.addObserver(
      self, selector: #selector(handleInterruption(_:)),
      name: AVAudioSession.interruptionNotification, object: session)
    center.addObserver(
      self, selector: #selector(handleRouteChange(_:)),
      name: AVAudioSession.routeChangeNotification, object: session)
    center.addObserver(
      self, selector: #selector(handleMediaServicesReset(_:)),
      name: AVAudioSession.mediaServicesWereResetNotification, object: session)
  }

  @objc private func handleInterruption(_ notification: Notification) {
    guard let raw = notification.userInfo?[AVAudioSessionInterruptionTypeKey] as? UInt,
      let type = AVAudioSession.InterruptionType(rawValue: raw)
    else { return }
    // iOS stops the I/O unit during a phone call, Siri, an alarm, etc.
    if type == .began {
      // Ignore stale interruption-began notices delivered when resuming from app suspension.
      if #available(iOS 14.5, *),
        let wasSuspended = notification.userInfo?[AVAudioSessionInterruptionWasSuspendedKey] as? Bool,
        wasSuspended {
        return
      }
      audioQueue.async {
        self.recoveryGeneration += 1
        ab_audio_halt()
        self.sendMicState()
      }
    } else if type == .ended {
      recoverAudio(after: 0.2)
    }
  }

  @objc private func handleRouteChange(_ notification: Notification) {
    guard let raw = notification.userInfo?[AVAudioSessionRouteChangeReasonKey] as? UInt,
      let reason = AVAudioSession.RouteChangeReason(rawValue: raw)
    else { return }
    // Headphones/AirPods connected or removed: rebuild so "auto" can switch microphones.
    if reason == .newDeviceAvailable || reason == .oldDeviceUnavailable {
      recoverAudio(after: 0.4, onlyIfRouteChanged: true)
    }
  }

  @objc private func handleMediaServicesReset(_ notification: Notification) {
    recoverAudio(after: 0.5)
  }

  /// Rebuilds the session and I/O unit after the system changed them, retrying for a while
  /// like the Android recorder's reopen loop. Any newer app request supersedes it.
  private func recoverAudio(
    after delay: TimeInterval,
    attempt: Int = 0,
    onlyIfRouteChanged: Bool = false,
    generation fixedGeneration: Int? = nil
  ) {
    audioQueue.async {
      let generation: Int
      if let fixed = fixedGeneration {
        guard fixed == self.recoveryGeneration else { return }
        generation = fixed
      } else {
        self.recoveryGeneration += 1
        generation = self.recoveryGeneration
      }
      self.audioQueue.asyncAfter(deadline: .now() + delay) {
        guard generation == self.recoveryGeneration, self.playbackWanted || self.captureWanted else { return }
        if onlyIfRouteChanged && self.routeSignature(AVAudioSession.sharedInstance()) == self.appliedRoute {
          return
        }
        if (try? self.applyAudio()) == true {
          self.sendMicState()
          return
        }
        NSLog("[AudioBridge] Audio recovery attempt \(attempt + 1) failed")
        if attempt < 10 {
          // Keep PC audio playing while the microphone route recovers; keep mic_requested
          // and mic_muted intact so Dart still displays waiting/cancellable mic state.
          if self.captureWanted { _ = ab_audio_suspend_capture(self.playbackWanted) }
          self.recoverAudio(after: 1.0, attempt: attempt + 1, generation: generation)
        } else if self.captureWanted {
          self.captureWanted = false
          ab_mic_set_muted(false)
          self.setSystemInputMuted(false)
          _ = try? self.applyAudio()
        }
        self.sendMicState()
      }
    }
  }

  // MARK: - Storage

  /// Replaces the Android-only /data/data/<package>/files path used by the Dart side.
  private func appDirectory() -> String? {
    let manager = FileManager.default
    guard let base = manager.urls(for: .applicationSupportDirectory, in: .userDomainMask).first else {
      return nil
    }
    var directory = base.appendingPathComponent("AudioBridge", isDirectory: true)
    try? manager.createDirectory(at: directory, withIntermediateDirectories: true)
    // Keep stored DTLS pairing keys out of iCloud / iTunes backups.
    var values = URLResourceValues()
    values.isExcludedFromBackup = true
    try? directory.setResourceValues(values)
    return directory.path
  }
}
