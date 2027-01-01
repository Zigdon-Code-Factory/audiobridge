import AppKit
import AVFoundation
import CoreAudio
import CoreMedia
import CoreVideo
import FlutterMacOS
import Foundation
import GameController
import VideoToolbox

// MARK: - VideoToolbox H.264 Decoder & FlutterTexture

private final class MacVideoTexture: NSObject, FlutterTexture {
  private struct EncodedFrame {
    let stream: UInt32
    let width: UInt16
    let height: UInt16
    let key: Bool
    let hostMs: Double
    let arrivedUs: Int64
    let data: Data
  }

  private let textureRegistry: FlutterTextureRegistry
  private let decodeQueue = DispatchQueue(label: "com.audiobridge.macos-video", qos: .userInteractive)

  private let queueLock = NSLock()
  private var pendingFrames: [EncodedFrame] = []
  private var draining = false
  private var needKey = false  // frames were dropped; the next ones build on them
  private var shownStream: UInt32 = 0  // the stream that already has a picture
  private var closed = false

  private let bufferLock = NSLock()
  private var latestBuffer: CVPixelBuffer?
  private var registeredId: Int64 = -1

  // Owned exclusively by decodeQueue.
  private var session: VTDecompressionSession?
  private var formatDesc: CMVideoFormatDescription?
  private var currentSps: Data?
  private var currentPps: Data?
  private var pendingSps: Data?
  private var pendingPps: Data?
  private var currentStream: UInt32 = 0

  init(textureRegistry: FlutterTextureRegistry) {
    self.textureRegistry = textureRegistry
    super.init()
  }

  func setTextureId(_ id: Int64) {
    bufferLock.lock()
    registeredId = id
    bufferLock.unlock()
  }

  func copyPixelBuffer() -> Unmanaged<CVPixelBuffer>? {
    bufferLock.lock()
    let buffer = latestBuffer
    bufferLock.unlock()
    guard let buffer = buffer else { return nil }
    return Unmanaged.passRetained(buffer)
  }

  func enqueueFrame(
    stream: UInt32, width: UInt16, height: UInt16, key: Bool,
    hostMs: Double, arrivedUs: Int64, bytes: UnsafePointer<UInt8>, length: Int
  ) {
    queueLock.lock()
    if closed {
      queueLock.unlock()
      return
    }
    if let last = pendingFrames.last,
      last.stream != stream || last.width != width || last.height != height
    {
      pendingFrames.removeAll(keepingCapacity: true)
    }
    if key {
      needKey = false
    } else if needKey {
      queueLock.unlock()
      return
    }
    // Creating the decoder takes longer than a few frames, so a new stream may queue more.
    if pendingFrames.count >= (shownStream == stream ? 6 : 24) {
      pendingFrames.removeAll(keepingCapacity: true)
      if !key {
        needKey = true
        queueLock.unlock()
        ab_video_decoder_error(stream)
        return
      }
    }
    let frame = EncodedFrame(
      stream: stream, width: width, height: height, key: key,
      hostMs: hostMs, arrivedUs: arrivedUs, data: Data(bytes: bytes, count: length))
    pendingFrames.append(frame)
    let shouldStart = !draining
    if shouldStart {
      draining = true
    }
    queueLock.unlock()

    if shouldStart {
      decodeQueue.async { [weak self] in
        self?.drainLoop()
      }
    }
  }

  func close() {
    queueLock.lock()
    let alreadyClosed = closed
    closed = true
    pendingFrames.removeAll()
    queueLock.unlock()
    if alreadyClosed { return }

    decodeQueue.sync {
      self.teardownDecoder()
    }

    bufferLock.lock()
    latestBuffer = nil
    let tid = registeredId
    registeredId = -1
    bufferLock.unlock()

    if tid >= 0 {
      textureRegistry.unregisterTexture(tid)
    }
  }

  private func drainLoop() {
    while true {
      queueLock.lock()
      if closed || pendingFrames.isEmpty {
        draining = false
        queueLock.unlock()
        return
      }
      let frame = pendingFrames.removeFirst()
      queueLock.unlock()

      decodeFrame(frame)
    }
  }

  private func decodeFrame(_ frame: EncodedFrame) {
    if frame.stream != currentStream {
      teardownDecoder()
      currentStream = frame.stream
      bufferLock.lock()
      latestBuffer = nil  // Never show the last window as the new one.
      bufferLock.unlock()
    }

    let units = MacVideoTexture.extractAnnexBNalUnits(from: frame.data)
    if units.isEmpty {
      ab_video_decoder_error(frame.stream)
      return
    }

    var vclRanges: [Range<Int>] = []
    vclRanges.reserveCapacity(units.count)

    frame.data.withUnsafeBytes { raw in
      guard let ptr = raw.bindMemory(to: UInt8.self).baseAddress else { return }
      for range in units {
        let nalType = ptr[range.lowerBound] & 0x1F
        switch nalType {
        case 7:
          var end = range.upperBound
          while end > range.lowerBound && ptr[end - 1] == 0 { end -= 1 }
          if end > range.lowerBound {
            pendingSps = frame.data.subdata(in: range.lowerBound..<end)
          }
        case 8:
          var end = range.upperBound
          while end > range.lowerBound && ptr[end - 1] == 0 { end -= 1 }
          if end > range.lowerBound {
            pendingPps = frame.data.subdata(in: range.lowerBound..<end)
          }
        case 6, 9, 12:
          // SEI, AUD, and filler NALUs do not need to be passed to the decoder.
          break
        default:
          vclRanges.append(range)
        }
      }
    }

    if let sps = pendingSps, let pps = pendingPps,
      session == nil || sps != currentSps || pps != currentPps
    {
      if !configureDecoder(sps: sps, pps: pps) {
        teardownDecoder()
        ab_video_decoder_error(frame.stream)
        return
      }
    }

    guard let session = session, let formatDesc = formatDesc else {
      ab_video_decoder_error(frame.stream)
      return
    }

    if vclRanges.isEmpty {
      return
    }

    var totalLength = 0
    for range in vclRanges {
      totalLength += 4 + range.count
    }

    var blockBuffer: CMBlockBuffer?
    var status = CMBlockBufferCreateWithMemoryBlock(
      allocator: kCFAllocatorDefault,
      memoryBlock: nil,
      blockLength: totalLength,
      blockAllocator: kCFAllocatorDefault,
      customBlockSource: nil,
      offsetToData: 0,
      dataLength: totalLength,
      flags: 0,
      blockBufferOut: &blockBuffer)
    guard status == kCMBlockBufferNoErr, let blockBuffer = blockBuffer else {
      teardownDecoder()
      ab_video_decoder_error(frame.stream)
      return
    }

    status = CMBlockBufferAssureBlockMemory(blockBuffer)
    guard status == kCMBlockBufferNoErr else {
      teardownDecoder()
      ab_video_decoder_error(frame.stream)
      return
    }

    var dataPointer: UnsafeMutablePointer<Int8>?
    var lengthAtOffset = 0
    status = CMBlockBufferGetDataPointer(
      blockBuffer, atOffset: 0, lengthAtOffsetOut: &lengthAtOffset,
      totalLengthOut: nil, dataPointerOut: &dataPointer)
    guard status == kCMBlockBufferNoErr, let dst = dataPointer, lengthAtOffset >= totalLength else {
      teardownDecoder()
      ab_video_decoder_error(frame.stream)
      return
    }

    frame.data.withUnsafeBytes { raw in
      guard let srcBase = raw.baseAddress else { return }
      var offset = 0
      for range in vclRanges {
        var bigEndianLength = UInt32(range.count).bigEndian
        memcpy(dst.advanced(by: offset), &bigEndianLength, 4)
        offset += 4
        memcpy(dst.advanced(by: offset), srcBase.advanced(by: range.lowerBound), range.count)
        offset += range.count
      }
    }

    var sampleSize = totalLength
    var timing = CMSampleTimingInfo(
      duration: .invalid,
      presentationTimeStamp: CMTime(value: frame.arrivedUs, timescale: 1_000_000),
      decodeTimeStamp: .invalid)
    var sampleBuffer: CMSampleBuffer?
    status = CMSampleBufferCreateReady(
      allocator: kCFAllocatorDefault,
      dataBuffer: blockBuffer,
      formatDescription: formatDesc,
      sampleCount: 1,
      sampleTimingEntryCount: 1,
      sampleTimingArray: &timing,
      sampleSizeEntryCount: 1,
      sampleSizeArray: &sampleSize,
      sampleBufferOut: &sampleBuffer)
    guard status == noErr, let sampleBuffer = sampleBuffer else {
      teardownDecoder()
      ab_video_decoder_error(frame.stream)
      return
    }

    var infoFlagsOut = VTDecodeInfoFlags()
    var decodeStatus: OSStatus = noErr
    var decodedBuffer: CVPixelBuffer?
    let submitStatus = VTDecompressionSessionDecodeFrame(
      session,
      sampleBuffer: sampleBuffer,
      flags: [],
      infoFlagsOut: &infoFlagsOut
    ) { cbStatus, _, imageBuffer, _, _ in
      decodeStatus = cbStatus
      decodedBuffer = imageBuffer
    }

    if submitStatus != noErr || decodeStatus != noErr {
      NSLog("[AudioBridge] VideoToolbox decode failed: submit=\(submitStatus) decode=\(decodeStatus)")
      teardownDecoder()
      ab_video_decoder_error(frame.stream)
      return
    }

    guard let pixelBuffer = decodedBuffer else { return }

    queueLock.lock()
    let isClosed = closed
    shownStream = frame.stream
    queueLock.unlock()
    if isClosed { return }

    bufferLock.lock()
    latestBuffer = pixelBuffer
    let tid = registeredId
    bufferLock.unlock()

    let decodeMs = max(0.0, Double(ab_steady_time_us() - frame.arrivedUs) / 1000.0)
    ab_video_record_decoded(decodeMs, frame.hostMs)

    if tid >= 0 {
      DispatchQueue.main.async { [weak self] in
        guard let self = self else { return }
        self.bufferLock.lock()
        let currentId = self.registeredId
        self.bufferLock.unlock()
        guard currentId == tid, tid >= 0 else { return }
        self.textureRegistry.textureFrameAvailable(tid)
      }
    }
  }

  private func configureDecoder(sps: Data, pps: Data) -> Bool {
    teardownSession()

    var newFormatDesc: CMVideoFormatDescription?
    let fmtStatus: OSStatus = sps.withUnsafeBytes { spsRaw in
      pps.withUnsafeBytes { ppsRaw in
        guard let spsPtr = spsRaw.bindMemory(to: UInt8.self).baseAddress,
          let ppsPtr = ppsRaw.bindMemory(to: UInt8.self).baseAddress
        else {
          return OSStatus(-1)
        }
        let pointers: [UnsafePointer<UInt8>] = [spsPtr, ppsPtr]
        let sizes: [Int] = [sps.count, pps.count]
        return pointers.withUnsafeBufferPointer { ptrBuf in
          sizes.withUnsafeBufferPointer { sizeBuf in
            CMVideoFormatDescriptionCreateFromH264ParameterSets(
              allocator: kCFAllocatorDefault,
              parameterSetCount: 2,
              parameterSetPointers: ptrBuf.baseAddress!,
              parameterSetSizes: sizeBuf.baseAddress!,
              nalUnitHeaderLength: 4,
              formatDescriptionOut: &newFormatDesc)
          }
        }
      }
    }
    guard fmtStatus == noErr, let formatDesc = newFormatDesc else {
      NSLog("[AudioBridge] Failed to create H.264 CMVideoFormatDescription: \(fmtStatus)")
      return false
    }

    let pixelBufferAttributes: [CFString: Any] = [
      kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_32BGRA,
      kCVPixelBufferIOSurfacePropertiesKey: [:] as CFDictionary,
      kCVPixelBufferMetalCompatibilityKey: true,
    ]
    let decoderSpec: [CFString: Any] = [
      kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: true,
    ]

    var newSession: VTDecompressionSession?
    let sessionStatus = VTDecompressionSessionCreate(
      allocator: kCFAllocatorDefault,
      formatDescription: formatDesc,
      decoderSpecification: decoderSpec as CFDictionary,
      imageBufferAttributes: pixelBufferAttributes as CFDictionary,
      outputCallback: nil,
      decompressionSessionOut: &newSession)
    guard sessionStatus == noErr, let session = newSession else {
      NSLog("[AudioBridge] Failed to create VTDecompressionSession: \(sessionStatus)")
      return false
    }

    VTSessionSetProperty(session, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue)

    self.formatDesc = formatDesc
    self.session = session
    self.currentSps = sps
    self.currentPps = pps
    return true
  }

  private func teardownSession() {
    if let session = session {
      VTDecompressionSessionInvalidate(session)
      self.session = nil
    }
    formatDesc = nil
    currentSps = nil
    currentPps = nil
  }

  private func teardownDecoder() {
    teardownSession()
    pendingSps = nil
    pendingPps = nil
  }

  private static func extractAnnexBNalUnits(from data: Data) -> [Range<Int>] {
    var units: [Range<Int>] = []
    data.withUnsafeBytes { raw in
      guard let ptr = raw.bindMemory(to: UInt8.self).baseAddress else { return }
      let count = raw.count
      var i = 0
      var naluStart: Int?

      while i < count {
        var scLen = 0
        if i + 2 < count && ptr[i] == 0 && ptr[i + 1] == 0 {
          if ptr[i + 2] == 1 {
            scLen = 3
          } else if i + 3 < count && ptr[i + 2] == 0 && ptr[i + 3] == 1 {
            scLen = 4
          }
        }
        if scLen > 0 {
          if let start = naluStart, i > start {
            units.append(start..<i)
          }
          i += scLen
          naluStart = i
        } else {
          i += 1
        }
      }
      if let start = naluStart, count > start {
        units.append(start..<count)
      }
    }
    return units
  }
}

// MARK: - GameController Input (maps GCExtendedGamepad to XINPUT_GAMEPAD)

private final class MacGamepadInput {
  private let onDevice: (String?) -> Void
  private var watching = false
  private var forwarding = false
  private weak var controller: GCController?
  private var sendScheduled = false
  private var lastSend: TimeInterval = 0
  private var observers: [NSObjectProtocol] = []

  init(onDevice: @escaping (String?) -> Void) {
    self.onDevice = onDevice
  }

  func watch(_ on: Bool) {
    guard on != watching else { return }
    watching = on
    if on {
      let center = NotificationCenter.default
      let connectObserver = center.addObserver(
        forName: .GCControllerDidConnect, object: nil, queue: .main
      ) { [weak self] note in
        guard let self = self else { return }
        if let added = note.object as? GCController { self.attach(added) }
        if self.controller == nil { self.select(self.findController()) }
      }
      let disconnectObserver = center.addObserver(
        forName: .GCControllerDidDisconnect, object: nil, queue: .main
      ) { [weak self] note in
        guard let self = self else { return }
        if let removed = note.object as? GCController, removed === self.controller {
          self.select(self.findController())
        }
      }
      observers = [connectObserver, disconnectObserver]
      for controller in GCController.controllers() { attach(controller) }
      select(findController())
    } else {
      for observer in observers {
        NotificationCenter.default.removeObserver(observer)
      }
      observers.removeAll()
      for controller in GCController.controllers() {
        controller.extendedGamepad?.valueChangedHandler = nil
      }
      select(nil)
    }
  }

  func setForwarding(_ on: Bool) {
    guard on != forwarding else { return }
    forwarding = on
    reserveButtons(of: controller?.extendedGamepad, on)
    sendCurrentState()
  }

  private func findController() -> GCController? {
    return GCController.controllers().first { $0.extendedGamepad != nil }
  }

  /// With several controllers connected, the one last used counts.
  private func attach(_ added: GCController) {
    added.handlerQueue = .main
    added.extendedGamepad?.valueChangedHandler = { [weak self, weak added] _, _ in
      guard let self = self, let added = added, self.watching, self.forwarding else { return }
      self.select(added)
      self.sendSoon()
    }
  }

  /// The system's own shortcuts on these buttons, such as recording the screen, would otherwise
  /// delay them or take them away from the PC.
  private func reserveButtons(of pad: GCExtendedGamepad?, _ on: Bool) {
    guard #available(macOS 11.0, *), let pad = pad else { return }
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
    guard forwarding, let pad = controller?.extendedGamepad else { return }
    lastSend = ProcessInfo.processInfo.systemUptime
    handlePadChanged(pad)
  }

  private func select(_ next: GCController?) {
    guard next !== controller else { return }
    reserveButtons(of: controller?.extendedGamepad, false)
    controller = next
    reserveButtons(of: next?.extendedGamepad, forwarding)
    sendCurrentState()
    let name = next.map { $0.vendorName ?? "Controller" }
    DispatchQueue.main.async {
      self.onDevice(name)
    }
  }

  private func sendCurrentState() {
    if forwarding, let pad = controller?.extendedGamepad {
      handlePadChanged(pad)
    } else {
      ab_video_gamepad(false, 0, 0, 0, 0, 0, 0, 0)
    }
  }

  private func handlePadChanged(_ pad: GCExtendedGamepad) {
    guard forwarding else { return }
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
    if pad.buttonHome?.isPressed == true { buttons |= 0x0400 }
    if pad.buttonA.isPressed { buttons |= 0x1000 }
    if pad.buttonB.isPressed { buttons |= 0x2000 }
    if pad.buttonX.isPressed { buttons |= 0x4000 }
    if pad.buttonY.isPressed { buttons |= 0x8000 }

    let lt = MacGamepadInput.triggerToUInt8(pad.leftTrigger.value)
    let rt = MacGamepadInput.triggerToUInt8(pad.rightTrigger.value)
    // GCController thumbstick +Y is UP, matching XINPUT_GAMEPAD.
    let lx = MacGamepadInput.axisToInt16(pad.leftThumbstick.xAxis.value)
    let ly = MacGamepadInput.axisToInt16(pad.leftThumbstick.yAxis.value)
    let rx = MacGamepadInput.axisToInt16(pad.rightThumbstick.xAxis.value)
    let ry = MacGamepadInput.axisToInt16(pad.rightThumbstick.yAxis.value)

    ab_video_gamepad(true, buttons, lt, rt, lx, ly, rx, ry)
  }

  private static func triggerToUInt8(_ value: Float) -> UInt8 {
    let clamped = max(0.0, min(1.0, value))
    return UInt8(clamping: Int((clamped * 255.0).rounded()))
  }

  private static func axisToInt16(_ value: Float) -> Int16 {
    let clamped = max(-1.0, min(1.0, value))
    return Int16(clamping: Int((clamped * 32767.0).rounded()))
  }
}

/// macOS side of the "com.audiobridge/audio" method channel (mirrors ios/Runner/AudioBridgePlugin.swift).
/// CoreAudio DefaultOutput (playback), HALOutput + AudioConverter (microphone) and the encrypted
/// DTLS/pairing connection live in native/audiobridge_macos.cpp.
final class AudioBridgePlugin: NSObject, FlutterPlugin {
  private static var shared: AudioBridgePlugin?
  private static let videoLock = NSLock()
  private static var activeVideoTexture: MacVideoTexture?

  private let channel: FlutterMethodChannel
  private let textureRegistry: FlutterTextureRegistry
  /// Serializes CoreAudio start/stop/rebuild operations so they never race or block the main thread.
  private let audioQueue = DispatchQueue(label: "com.audiobridge.macos-audio", qos: .userInitiated)
  /// Connect blocks for up to ~45 s while pairing; disconnect must be able to run meanwhile.
  private let networkQueue = DispatchQueue(
    label: "com.audiobridge.macos-network", qos: .userInitiated, attributes: .concurrent)

  // Owned by audioQueue.
  private var captureWanted = false
  private var micSource = "auto"

  // Owned by the main thread.
  private var videoTexture: MacVideoTexture?
  private var inputTickTimer: Timer?
  private var watching: NSObjectProtocol?
  private lazy var gamepad = MacGamepadInput { [weak self] name in
    self?.channel.invokeMethod("onGamepad", arguments: name)
  }

  private init(channel: FlutterMethodChannel, textureRegistry: FlutterTextureRegistry) {
    self.channel = channel
    self.textureRegistry = textureRegistry
    super.init()
  }

  static func register(with registrar: FlutterPluginRegistrar) {
    let channel = FlutterMethodChannel(
      name: "com.audiobridge/audio", binaryMessenger: registrar.messenger)
    let plugin = AudioBridgePlugin(channel: channel, textureRegistry: registrar.textures)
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
      closeVideoTexture()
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

    case "videoMaxFps":
      let maxFps = NSScreen.main?.maximumFramesPerSecond ?? 60
      result(maxFps > 0 ? maxFps : 60)

    case "videoOpen":
      result(openVideoTexture())

    case "videoClose":
      closeVideoTexture()
      result(nil)

    case "videoSurface":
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
      result(nil)

    case "videoStats":
      let s = ab_get_video_stats()
      result([
        "rendered": Int64(s.rendered),
        "bytes": Int64(s.bytes),
        "recoveries": Int(s.recoveries),
        "hostMs": s.host_ms,
        "decodeMs": s.decode_ms,
        "idleMs": s.idle_ms,
        "rttMs": s.rtt_ms,
      ])

    case "videoInput":
      let args = call.arguments as? [String: Any] ?? [:]
      let on = (args["on"] as? Bool) ?? false
      setVideoInput(videoTexture != nil && on)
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
      state["systemVolume"] = Double(ab_player_system_volume())
      result(state)

    default:
      result(FlutterMethodNotImplemented)
    }
  }

  // MARK: - Window Video & Remote Input

  private func openVideoTexture() -> Int64 {
    closeVideoTexture()
    let texture = MacVideoTexture(textureRegistry: textureRegistry)
    let tid = textureRegistry.register(texture)
    texture.setTextureId(tid)
    videoTexture = texture
    AudioBridgePlugin.videoLock.lock()
    AudioBridgePlugin.activeVideoTexture = texture
    AudioBridgePlugin.videoLock.unlock()
    ab_set_video_frame_handler { stream, width, height, key, hostMs, arrivedUs, data, length in
      guard let data = data, length > 0 else { return }
      AudioBridgePlugin.videoLock.lock()
      let target = AudioBridgePlugin.activeVideoTexture
      AudioBridgePlugin.videoLock.unlock()
      target?.enqueueFrame(
        stream: stream, width: width, height: height, key: key,
        hostMs: hostMs, arrivedUs: arrivedUs, bytes: data, length: length)
    }
    gamepad.watch(true)
    watching = ProcessInfo.processInfo.beginActivity(
      options: [.userInitiated, .idleDisplaySleepDisabled], reason: "Watching a PC window")
    return tid
  }

  private func setVideoInput(_ on: Bool) {
    inputTickTimer?.invalidate()
    inputTickTimer = nil
    if on {
      let timer = Timer(timeInterval: 0.03, repeats: true) { _ in
        ab_input_tick()
      }
      RunLoop.main.add(timer, forMode: .common)
      inputTickTimer = timer
    }
    gamepad.setForwarding(on)
  }

  private func closeVideoTexture() {
    if let activity = watching { ProcessInfo.processInfo.endActivity(activity) }
    watching = nil
    setVideoInput(false)
    gamepad.watch(false)
    ab_set_video_frame_handler(nil)
    AudioBridgePlugin.videoLock.lock()
    AudioBridgePlugin.activeVideoTexture = nil
    AudioBridgePlugin.videoLock.unlock()
    ab_stop_video()
    if let texture = videoTexture {
      videoTexture = nil
      texture.close()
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
