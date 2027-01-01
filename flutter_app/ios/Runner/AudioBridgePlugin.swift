import AVFoundation
import CoreMedia
import CoreVideo
import Flutter
import GameController
import QuartzCore
import UIKit
import VideoToolbox

/// iOS side of the "com.audiobridge/audio" method channel (Android: MainActivity.kt).
/// Owns AVAudioSession; playback, microphone and the encrypted connection run in the
/// native engine (native/audiobridge_ios.cpp), reached through native/audiobridge_ios.h.
final class AudioBridgePlugin: NSObject, FlutterPlugin {
  private static var shared: AudioBridgePlugin?
  private static let videoTextureLock = NSLock()
  private static var currentVideoTexture: IosVideoTexture?

  private static func activeVideoTexture() -> IosVideoTexture? {
    videoTextureLock.lock()
    defer { videoTextureLock.unlock() }
    return currentVideoTexture
  }

  private static func setActiveVideoTexture(_ texture: IosVideoTexture?) {
    videoTextureLock.lock()
    currentVideoTexture = texture
    videoTextureLock.unlock()
  }

  /// Requested hardware I/O buffer (128 frames at 48 kHz). Raise it if playback crackles.
  private static let preferredIOBufferDuration: TimeInterval = 0.003

  private enum SessionError: Error {
    case noHandsetMic
    case noBluetoothMic
  }

  private let channel: FlutterMethodChannel
  private let textureRegistry: FlutterTextureRegistry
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

  // Video viewing & remote control (main thread).
  private var videoTexture: IosVideoTexture?
  private var inputTickTimer: Timer?
  private var displayLink: CADisplayLink?
  private lazy var gamepad: IosGamepadInput = {
    IosGamepadInput(
      onState: { connected, buttons, lt, rt, lx, ly, rx, ry in
        ab_video_gamepad(connected, buttons, lt, rt, lx, ly, rx, ry)
      },
      onDevice: { [weak self] name in
        DispatchQueue.main.async {
          self?.channel.invokeMethod("onGamepad", arguments: name)
        }
      }
    )
  }()

  private init(channel: FlutterMethodChannel, textureRegistry: FlutterTextureRegistry) {
    self.channel = channel
    self.textureRegistry = textureRegistry
    super.init()
  }

  static func register(with registrar: FlutterPluginRegistrar) {
    let channel = FlutterMethodChannel(
      name: "com.audiobridge/audio", binaryMessenger: registrar.messenger())
    let plugin = AudioBridgePlugin(channel: channel, textureRegistry: registrar.textures())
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
    ab_set_video_frame_handler { stream, width, height, key, hostMs, arrivedUs, data, length in
      guard let data = data, length > 0 else { return }
      guard let texture = AudioBridgePlugin.activeVideoTexture() else { return }
      let payload = Data(bytes: data, count: length)
      texture.enqueueFrame(
        stream: stream, width: width, height: height, key: key,
        hostMs: hostMs, arrivedUs: arrivedUs, data: payload)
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
        if ab_current_network_op() == gen {
          ab_stop_video()
        }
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

    case "videoMaxFps":
      result(UIScreen.main.maximumFramesPerSecond)

    case "videoOpen":
      result(openVideoTexture())

    case "videoClose":
      closeVideoTexture()
      result(nil)

    case "videoSurface":
      // VideoToolbox sizes its decoded CVPixelBuffers automatically from SPS/PPS.
      result(nil)

    case "videoRequest":
      let args = call.arguments as? [String: Any] ?? [:]
      let op = (args["op"] as? NSNumber)?.int32Value ?? -1
      let quality = (args["quality"] as? NSNumber)?.int32Value ?? 0
      let fps = (args["fps"] as? NSNumber)?.int32Value ?? 0
      let keep = (args["keep"] as? NSNumber)?.int32Value ?? 0
      let kind = (args["kind"] as? NSNumber)?.int32Value ?? 0
      let source = (args["source"] as? NSNumber)?.uint32Value ?? 0
      let stream = (args["stream"] as? NSNumber)?.uint32Value ?? 0
      result(ab_send_video_request(op, quality, fps, keep, kind, source, stream))

    case "videoFps":
      let args = call.arguments as? [String: Any] ?? [:]
      let fps = (args["fps"] as? NSNumber)?.intValue ?? 0
      setVideoFps(fps)
      result(nil)

    case "videoStats":
      let stats = ab_get_video_stats()
      result([
        "rendered": Int64(clamping: stats.rendered),
        "bytes": Int64(clamping: stats.bytes),
        "recoveries": Int(stats.recoveries),
        "hostMs": stats.host_ms,
        "decodeMs": stats.decode_ms,
        "idleMs": stats.idle_ms,
        "rttMs": stats.rtt_ms,
      ])

    case "videoInput":
      let args = call.arguments as? [String: Any] ?? [:]
      let on = (args["on"] as? Bool) == true && videoTexture != nil
      setVideoInput(on)
      result(nil)

    case "videoMouse":
      let args = call.arguments as? [String: Any] ?? [:]
      let kind = (args["kind"] as? NSNumber)?.int32Value ?? -1
      let a = (args["a"] as? NSNumber)?.int32Value ?? 0
      let b = (args["b"] as? NSNumber)?.int32Value ?? 0
      ab_video_mouse(kind, a, b)
      result(nil)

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

  // MARK: - Video & remote control

  private func openVideoTexture() -> Int64 {
    closeVideoTexture()
    let texture = IosVideoTexture(textureRegistry: textureRegistry)
    let textureId = texture.register()
    videoTexture = texture
    Self.setActiveVideoTexture(texture)
    gamepad.watch(true)
    UIApplication.shared.isIdleTimerDisabled = true
    return textureId
  }

  private func closeVideoTexture() {
    let texture = videoTexture
    videoTexture = nil
    Self.setActiveVideoTexture(nil)
    setVideoInput(false)
    gamepad.watch(false)
    setVideoFps(0)
    ab_stop_video()
    texture?.close()
    UIApplication.shared.isIdleTimerDisabled = false
  }

  private func setVideoInput(_ on: Bool) {
    inputTickTimer?.invalidate()
    inputTickTimer = nil
    if on {
      ab_input_tick()
      inputTickTimer = Timer.scheduledTimer(withTimeInterval: 0.030, repeats: true) { _ in
        ab_input_tick()
      }
    }
    gamepad.setForwarding(on)
  }

  /// ProMotion displays drop to 60 Hz without touch activity; a lightweight display link
  /// keeps the screen at up to 120 Hz while watching high-fps video.
  private func setVideoFps(_ fps: Int) {
    displayLink?.invalidate()
    displayLink = nil
    guard fps > 60 else { return }
    if #available(iOS 15.0, *) {
      let target = Float(min(fps, UIScreen.main.maximumFramesPerSecond))
      let link = CADisplayLink(target: self, selector: #selector(videoDisplayTick))
      link.preferredFrameRateRange = CAFrameRateRange(
        minimum: min(60.0, target),
        maximum: target,
        preferred: target
      )
      link.add(to: .main, forMode: .common)
      displayLink = link
    }
  }

  @objc private func videoDisplayTick() {}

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

// MARK: - VideoToolbox H.264 FlutterTexture

/// Decodes H.264 Annex B access units using VideoToolbox into IOSurface-backed BGRA
/// CVPixelBuffers exposed to Flutter through FlutterTexture.
private final class IosVideoTexture: NSObject, FlutterTexture {
  private struct PendingFrame {
    let stream: UInt32
    let width: UInt16
    let height: UInt16
    let key: Bool
    let hostMs: Double
    let arrivedUs: Int64
    let data: Data
  }

  private let textureRegistry: FlutterTextureRegistry
  private let decodeQueue = DispatchQueue(
    label: "com.audiobridge.video-decode", qos: .userInteractive)

  // Shared between decode/output callbacks and Flutter's copyPixelBuffer().
  private let bufferLock = NSLock()
  private var latestPixelBuffer: CVPixelBuffer?
  private var textureId: Int64 = -1
  private var closed = false
  private var activeStream: UInt32 = 0

  // Pending frame queue between the C++ receive thread and decodeQueue.
  private let queueLock = NSLock()
  private var pendingFrames: [PendingFrame] = []
  private var drainScheduled = false
  private var needKey = false  // frames were dropped; the next ones build on them
  private var shownStream: UInt32 = 0  // the stream that already has a picture

  // Owned exclusively by decodeQueue.
  private var decompressionSession: VTDecompressionSession?
  private var formatDescription: CMFormatDescription?
  private var lastSps: Data?
  private var lastPps: Data?
  private var currentDecodeStream: UInt32 = 0
  private var waitingForKeyframe = true

  init(textureRegistry: FlutterTextureRegistry) {
    self.textureRegistry = textureRegistry
    super.init()
  }

  func register() -> Int64 {
    let id = textureRegistry.register(self)
    bufferLock.lock()
    textureId = id
    bufferLock.unlock()
    return id
  }

  func copyPixelBuffer() -> Unmanaged<CVPixelBuffer>? {
    bufferLock.lock()
    defer { bufferLock.unlock() }
    guard let buffer = latestPixelBuffer else { return nil }
    return Unmanaged.passRetained(buffer)
  }

  func close() {
    bufferLock.lock()
    if closed {
      bufferLock.unlock()
      return
    }
    closed = true
    let tid = textureId
    textureId = -1
    latestPixelBuffer = nil
    bufferLock.unlock()

    queueLock.lock()
    pendingFrames.removeAll()
    queueLock.unlock()

    if tid >= 0 {
      textureRegistry.unregisterTexture(tid)
    }

    decodeQueue.async { [weak self] in
      self?.resetSessionLocked()
    }
  }

  func enqueueFrame(
    stream: UInt32, width: UInt16, height: UInt16, key: Bool,
    hostMs: Double, arrivedUs: Int64, data: Data
  ) {
    bufferLock.lock()
    let isClosed = closed
    bufferLock.unlock()
    if isClosed { return }

    queueLock.lock()
    if key {
      // A fresh keyframe supersedes any queued frames waiting to decode.
      pendingFrames.removeAll(keepingCapacity: true)
      needKey = false
    } else if needKey {
      queueLock.unlock()
      return
    } else if pendingFrames.count >= (shownStream == stream ? 5 : 24) {
      // Decoder fell behind; drop backlog and ask the PC for a fresh keyframe. Creating the
      // decoder takes longer than a few frames, so a new stream may queue more.
      pendingFrames.removeAll(keepingCapacity: true)
      needKey = true
      queueLock.unlock()
      ab_video_decoder_error(stream)
      return
    }
    pendingFrames.append(
      PendingFrame(
        stream: stream, width: width, height: height, key: key,
        hostMs: hostMs, arrivedUs: arrivedUs, data: data))
    let shouldSchedule = !drainScheduled
    drainScheduled = true
    queueLock.unlock()

    if shouldSchedule {
      decodeQueue.async { [weak self] in
        self?.drainPendingFrames()
      }
    }
  }

  private func drainPendingFrames() {
    while true {
      queueLock.lock()
      if pendingFrames.isEmpty {
        drainScheduled = false
        queueLock.unlock()
        return
      }
      let frame = pendingFrames.removeFirst()
      queueLock.unlock()

      bufferLock.lock()
      let isClosed = closed
      bufferLock.unlock()
      if isClosed {
        resetSessionLocked()
        return
      }

      decodeFrameLocked(frame)
    }
  }

  private func decodeFrameLocked(_ frame: PendingFrame, again: Bool = false) {
    if frame.stream != currentDecodeStream {
      currentDecodeStream = frame.stream
      waitingForKeyframe = true
      bufferLock.lock()
      activeStream = frame.stream
      latestPixelBuffer = nil  // Never show the last window as the new one.
      bufferLock.unlock()
    }
    if waitingForKeyframe && !frame.key {
      ab_video_decoder_error(frame.stream)
      return
    }

    var newSps: Data?
    var newPps: Data?
    var vclRanges: [Range<Int>] = []

    frame.data.withUnsafeBytes { raw in
      let bytes = raw.bindMemory(to: UInt8.self)
      let ranges = Self.findNalRanges(in: bytes)
      for range in ranges {
        guard !range.isEmpty else { continue }
        let nalType = bytes[range.lowerBound] & 0x1F
        switch nalType {
        case 7:
          newSps = Data(bytes[range])
        case 8:
          newPps = Data(bytes[range])
        case 1...5:
          vclRanges.append(range)
        default:
          break
        }
      }
    }

    let effectiveSps = newSps ?? lastSps
    let effectivePps = newPps ?? lastPps

    if let sps = effectiveSps, let pps = effectivePps {
      if sps != lastSps || pps != lastPps || decompressionSession == nil || formatDescription == nil {
        if !configureDecoderLocked(sps: sps, pps: pps) {
          waitingForKeyframe = true
          ab_video_decoder_error(frame.stream)
          return
        }
      }
    }

    guard let session = decompressionSession, let formatDesc = formatDescription else {
      waitingForKeyframe = true
      ab_video_decoder_error(frame.stream)
      return
    }

    guard !vclRanges.isEmpty else { return }

    let totalBytes = vclRanges.reduce(0) { $0 + 4 + $1.count }
    var blockBuffer: CMBlockBuffer?
    let blockStatus = CMBlockBufferCreateWithMemoryBlock(
      allocator: kCFAllocatorDefault,
      memoryBlock: nil,
      blockLength: totalBytes,
      blockAllocator: kCFAllocatorDefault,
      customBlockSource: nil,
      offsetToData: 0,
      dataLength: totalBytes,
      flags: 0,
      blockBufferOut: &blockBuffer
    )
    guard blockStatus == kCMBlockBufferNoErr, let block = blockBuffer,
          CMBlockBufferAssureBlockMemory(block) == kCMBlockBufferNoErr
    else {
      handleDecodeFailure(stream: frame.stream)
      return
    }

    var destPtr: UnsafeMutablePointer<Int8>?
    var lengthAtOffset = 0
    guard CMBlockBufferGetDataPointer(
      block, atOffset: 0, lengthAtOffsetOut: &lengthAtOffset,
      totalLengthOut: nil, dataPointerOut: &destPtr
    ) == kCMBlockBufferNoErr, let dest = destPtr, lengthAtOffset >= totalBytes else {
      handleDecodeFailure(stream: frame.stream)
      return
    }

    var offset = 0
    frame.data.withUnsafeBytes { raw in
      guard let src = raw.bindMemory(to: UInt8.self).baseAddress else { return }
      for range in vclRanges {
        var bigLen = UInt32(range.count).bigEndian
        withUnsafeBytes(of: &bigLen) { lenBytes in
          memcpy(dest + offset, lenBytes.baseAddress!, 4)
        }
        offset += 4
        memcpy(dest + offset, src + range.lowerBound, range.count)
        offset += range.count
      }
    }

    var sampleBuffer: CMSampleBuffer?
    var sampleSize = totalBytes
    var timing = CMSampleTimingInfo(
      duration: .invalid,
      presentationTimeStamp: CMTime(value: frame.arrivedUs, timescale: 1_000_000),
      decodeTimeStamp: .invalid
    )
    let sampleStatus = CMSampleBufferCreateReady(
      allocator: kCFAllocatorDefault,
      dataBuffer: block,
      formatDescription: formatDesc,
      sampleCount: 1,
      sampleTimingEntryCount: 1,
      sampleTimingArray: &timing,
      sampleSizeEntryCount: 1,
      sampleSizeArray: &sampleSize,
      sampleBufferOut: &sampleBuffer
    )
    guard sampleStatus == noErr, let sample = sampleBuffer else {
      handleDecodeFailure(stream: frame.stream)
      return
    }

    if let attachments = CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: true)
      as? [NSMutableDictionary],
      let first = attachments.first
    {
      first[kCMSampleAttachmentKey_DisplayImmediately] = true
    }

    let stream = frame.stream
    let hostMs = frame.hostMs
    let arrivedUs = frame.arrivedUs
    var infoFlags = VTDecodeInfoFlags()
    let decodeFlags: VTDecodeFrameFlags = [._EnableAsynchronousDecompression]
    let decodeStatus = VTDecompressionSessionDecodeFrame(
      session,
      sampleBuffer: sample,
      flags: decodeFlags,
      infoFlagsOut: &infoFlags
    ) { [weak self] status, _, imageBuffer, _, _ in
      guard let self = self else { return }
      guard status == noErr, let pixelBuffer = imageBuffer else {
        self.handleDecodeFailure(stream: stream)
        return
      }
      self.deliverFrame(pixelBuffer: pixelBuffer, stream: stream, hostMs: hostMs, arrivedUs: arrivedUs)
    }
    if decodeStatus == kVTInvalidSessionErr && frame.key && !again {
      // The system takes the decoder away in the background. This frame can start a new one.
      resetSessionLocked()
      decodeFrameLocked(frame, again: true)
    } else if decodeStatus != noErr {
      handleDecodeFailure(stream: stream)
    } else {
      waitingForKeyframe = false
    }
  }

  private func configureDecoderLocked(sps: Data, pps: Data) -> Bool {
    let newDesc: CMFormatDescription? = sps.withUnsafeBytes { spsRaw in
      pps.withUnsafeBytes { ppsRaw in
        guard let spsPtr = spsRaw.bindMemory(to: UInt8.self).baseAddress,
              let ppsPtr = ppsRaw.bindMemory(to: UInt8.self).baseAddress
        else { return nil }
        let pointers: [UnsafePointer<UInt8>] = [spsPtr, ppsPtr]
        let sizes: [Int] = [sps.count, pps.count]
        var desc: CMFormatDescription?
        let status = CMVideoFormatDescriptionCreateFromH264ParameterSets(
          allocator: kCFAllocatorDefault,
          parameterSetCount: 2,
          parameterSetPointers: pointers,
          parameterSetSizes: sizes,
          nalUnitHeaderLength: 4,
          formatDescriptionOut: &desc
        )
        return status == noErr ? desc : nil
      }
    }
    guard let desc = newDesc else {
      NSLog("[AudioBridge] Failed to create H.264 format description from SPS/PPS")
      return false
    }

    if let existing = decompressionSession,
       VTDecompressionSessionCanAcceptFormatDescription(existing, formatDescription: desc)
    {
      formatDescription = desc
      lastSps = sps
      lastPps = pps
      return true
    }

    resetSessionLocked()

    let destinationAttrs: [CFString: Any] = [
      kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_32BGRA,
      kCVPixelBufferIOSurfacePropertiesKey: [:] as [CFString: Any],
    ]
    var session: VTDecompressionSession?
    let status = VTDecompressionSessionCreate(
      allocator: kCFAllocatorDefault,
      formatDescription: desc,
      decoderSpecification: nil,
      imageBufferAttributes: destinationAttrs as CFDictionary,
      outputCallback: nil,
      decompressionSessionOut: &session
    )
    guard status == noErr, let created = session else {
      NSLog("[AudioBridge] VTDecompressionSessionCreate failed: %d", Int(status))
      return false
    }
    VTSessionSetProperty(created, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue)
    decompressionSession = created
    formatDescription = desc
    lastSps = sps
    lastPps = pps
    return true
  }

  private func resetSessionLocked() {
    if let session = decompressionSession {
      VTDecompressionSessionInvalidate(session)
      decompressionSession = nil
    }
    formatDescription = nil
    lastSps = nil
    lastPps = nil
    waitingForKeyframe = true
  }

  private func handleDecodeFailure(stream: UInt32) {
    ab_video_decoder_error(stream)
    decodeQueue.async { [weak self] in
      guard let self = self else { return }
      if self.currentDecodeStream == stream {
        self.resetSessionLocked()
      }
    }
  }

  private func deliverFrame(
    pixelBuffer: CVPixelBuffer, stream: UInt32, hostMs: Double, arrivedUs: Int64
  ) {
    let tid: Int64
    bufferLock.lock()
    if closed || (activeStream != 0 && stream != activeStream) {
      bufferLock.unlock()
      return
    }
    latestPixelBuffer = pixelBuffer
    tid = textureId
    bufferLock.unlock()

    queueLock.lock()
    shownStream = stream
    queueLock.unlock()

    let decodeMs = max(0.0, Double(ab_monotonic_us() - arrivedUs) / 1000.0)
    ab_video_record_decoded(decodeMs, hostMs)

    if tid >= 0 {
      DispatchQueue.main.async { [weak self] in
        guard let self = self else { return }
        self.bufferLock.lock()
        let stillOpen = !self.closed && self.textureId == tid
        self.bufferLock.unlock()
        if stillOpen {
          self.textureRegistry.textureFrameAvailable(tid)
        }
      }
    }
  }

  private static func findNalRanges(in bytes: UnsafeBufferPointer<UInt8>) -> [Range<Int>] {
    var ranges: [Range<Int>] = []
    let count = bytes.count
    var i = 0
    var naluStart = -1

    while i < count {
      var scLen = 0
      if bytes[i] == 0 {
        if i + 3 < count && bytes[i + 1] == 0 && bytes[i + 2] == 0 && bytes[i + 3] == 1 {
          scLen = 4
        } else if i + 2 < count && bytes[i + 1] == 0 && bytes[i + 2] == 1 {
          scLen = 3
        }
      }

      if scLen > 0 {
        if naluStart >= 0 && i > naluStart {
          ranges.append(naluStart..<i)
        }
        i += scLen
        naluStart = i
      } else {
        i += 1
      }
    }
    if naluStart >= 0 && naluStart < count {
      ranges.append(naluStart..<count)
    }
    return ranges
  }
}

// MARK: - Game Controller Forwarding

/// Turns a game controller connected to this iPhone/iPad into XINPUT_GAMEPAD state
/// matching Android's GamepadInput.kt.
private final class IosGamepadInput: NSObject {
  typealias StateHandler = (
    _ connected: Bool, _ buttons: UInt16, _ leftTrigger: UInt8, _ rightTrigger: UInt8,
    _ leftX: Int16, _ leftY: Int16, _ rightX: Int16, _ rightY: Int16
  ) -> Void

  private let onState: StateHandler
  private let onDevice: (String?) -> Void

  private var watching = false
  private var forwarding = false
  private var selected: GCController?
  private var observedControllers: [GCController] = []
  private var sendScheduled = false
  private var lastSend: TimeInterval = 0

  init(onState: @escaping StateHandler, onDevice: @escaping (String?) -> Void) {
    self.onState = onState
    self.onDevice = onDevice
    super.init()
  }

  deinit {
    watch(false)
  }

  func watch(_ on: Bool) {
    if on == watching { return }
    watching = on
    let center = NotificationCenter.default
    if on {
      center.addObserver(
        self, selector: #selector(controllerDidConnect(_:)),
        name: .GCControllerDidConnect, object: nil)
      center.addObserver(
        self, selector: #selector(controllerDidDisconnect(_:)),
        name: .GCControllerDidDisconnect, object: nil)
      for controller in GCController.controllers() {
        attach(controller)
      }
      select(findController())
    } else {
      center.removeObserver(self, name: .GCControllerDidConnect, object: nil)
      center.removeObserver(self, name: .GCControllerDidDisconnect, object: nil)
      for controller in observedControllers {
        controller.extendedGamepad?.valueChangedHandler = nil
      }
      observedControllers.removeAll()
      select(nil)
    }
  }

  func setForwarding(_ on: Bool) {
    if on == forwarding { return }
    forwarding = on
    reserveButtons(of: selected?.extendedGamepad, on)
    if forwarding, let pad = selected?.extendedGamepad {
      sendState(for: pad)
    } else {
      sendCentered(connected: false)
    }
  }

  @objc private func controllerDidConnect(_ notification: Notification) {
    DispatchQueue.main.async {
      guard self.watching else { return }
      if let controller = notification.object as? GCController {
        self.attach(controller)
        if self.selected == nil && controller.extendedGamepad != nil {
          self.select(controller)
        }
      } else if self.selected == nil {
        self.select(self.findController())
      }
    }
  }

  @objc private func controllerDidDisconnect(_ notification: Notification) {
    DispatchQueue.main.async {
      guard self.watching else { return }
      if let controller = notification.object as? GCController {
        controller.extendedGamepad?.valueChangedHandler = nil
        self.observedControllers.removeAll { $0 === controller }
        if self.selected === controller {
          self.select(self.findController())
        }
      } else if let current = self.selected, !GCController.controllers().contains(where: { $0 === current }) {
        self.select(self.findController())
      }
    }
  }

  private func findController() -> GCController? {
    if #available(iOS 14.0, *),
       let current = GCController.current,
       current.extendedGamepad != nil
    {
      return current
    }
    return GCController.controllers().first { $0.extendedGamepad != nil }
  }

  private func attach(_ controller: GCController) {
    guard let pad = controller.extendedGamepad else { return }
    if !observedControllers.contains(where: { $0 === controller }) {
      observedControllers.append(controller)
    }
    controller.handlerQueue = .main
    pad.valueChangedHandler = { [weak self, weak controller] _, _ in
      guard let self = self, let controller = controller, self.watching, self.forwarding else { return }
      if self.selected !== controller {
        self.select(controller)
      }
      self.sendSoon()
    }
  }

  private func select(_ next: GCController?) {
    if next === selected { return }
    reserveButtons(of: selected?.extendedGamepad, false)
    selected = next
    reserveButtons(of: next?.extendedGamepad, forwarding)
    if forwarding, let pad = next?.extendedGamepad {
      sendState(for: pad)
    } else {
      sendCentered(connected: false)
    }
    onDevice(next.map(displayName(for:)))
  }

  /// The system's own shortcuts on these buttons, such as recording the screen, would otherwise
  /// delay them or take them away from the PC.
  private func reserveButtons(of pad: GCExtendedGamepad?, _ on: Bool) {
    guard #available(iOS 14.0, *), let pad = pad else { return }
    for button in [pad.buttonMenu, pad.buttonOptions, pad.buttonHome] {
      button?.preferredSystemGestureState = on ? .disabled : .enabled
    }
  }

  /// Fast controllers report up to 1000 changes a second, more than the PC accepts. Together
  /// they make one packet every few milliseconds, always with the newest state.
  private func sendSoon() {
    if sendScheduled { return }
    let wait = 0.005 - (ProcessInfo.processInfo.systemUptime - lastSend)
    if wait <= 0 { return sendNow() }
    sendScheduled = true
    DispatchQueue.main.asyncAfter(deadline: .now() + wait) { [weak self] in
      guard let self = self else { return }
      self.sendScheduled = false
      self.sendNow()
    }
  }

  private func sendNow() {
    guard forwarding, let pad = selected?.extendedGamepad else { return }
    lastSend = ProcessInfo.processInfo.systemUptime
    sendState(for: pad)
  }

  private func displayName(for controller: GCController) -> String {
    if let vendor = controller.vendorName, !vendor.isEmpty {
      return vendor
    }
    return "Controller"
  }

  private func sendCentered(connected: Bool) {
    onState(connected, 0, 0, 0, 0, 0, 0, 0)
  }

  private func sendState(for pad: GCExtendedGamepad) {
    var buttons: UInt16 = 0
    if pad.dpad.up.isPressed { buttons |= 0x0001 }
    if pad.dpad.down.isPressed { buttons |= 0x0002 }
    if pad.dpad.left.isPressed { buttons |= 0x0004 }
    if pad.dpad.right.isPressed { buttons |= 0x0008 }
    if pad.buttonMenu.isPressed { buttons |= 0x0010 }
    if pad.buttonOptions?.isPressed == true { buttons |= 0x0020 }
    if pad.leftThumbstickButton?.isPressed == true { buttons |= 0x0040 }
    if pad.rightThumbstickButton?.isPressed == true { buttons |= 0x0080 }
    if pad.leftShoulder.isPressed { buttons |= 0x0100 }
    if pad.rightShoulder.isPressed { buttons |= 0x0200 }
    if #available(iOS 14.0, *), pad.buttonHome?.isPressed == true { buttons |= 0x0400 }
    if pad.buttonA.isPressed { buttons |= 0x1000 }
    if pad.buttonB.isPressed { buttons |= 0x2000 }
    if pad.buttonX.isPressed { buttons |= 0x4000 }
    if pad.buttonY.isPressed { buttons |= 0x8000 }

    let lt = Self.scaleTrigger(pad.leftTrigger.value)
    let rt = Self.scaleTrigger(pad.rightTrigger.value)
    // GCController thumbstick +Y is up, matching XINPUT_GAMEPAD.
    let lx = Self.scaleStick(pad.leftThumbstick.xAxis.value)
    let ly = Self.scaleStick(pad.leftThumbstick.yAxis.value)
    let rx = Self.scaleStick(pad.rightThumbstick.xAxis.value)
    let ry = Self.scaleStick(pad.rightThumbstick.yAxis.value)

    onState(forwarding && selected != nil, buttons, lt, rt, lx, ly, rx, ry)
  }

  private static func scaleTrigger(_ value: Float) -> UInt8 {
    let clamped = max(0.0, min(1.0, value))
    return UInt8((clamped * 255.0).rounded())
  }

  private static func scaleStick(_ value: Float) -> Int16 {
    let clamped = max(-1.0, min(1.0, value))
    let scaled = (clamped * 32767.0).rounded()
    return Int16(max(-32767.0, min(32767.0, scaled)))
  }
}
