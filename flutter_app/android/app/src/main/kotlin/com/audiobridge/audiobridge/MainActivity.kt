package com.audiobridge.audiobridge

import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.database.ContentObserver
import android.media.AudioDeviceInfo
import android.media.AudioManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.content.pm.PackageManager
import android.util.Log
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.WindowManager
import androidx.core.content.ContextCompat
import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodChannel
import io.flutter.view.TextureRegistry
import kotlin.math.pow

class MainActivity : FlutterActivity() {
    private val CHANNEL = "com.audiobridge/audio"
    private var nativeStarted = false
    private var bluetoothScoActive = false
    private var communicationListener: AudioManager.OnCommunicationDeviceChangedListener? = null
    private val mainHandler = Handler(Looper.getMainLooper())
    private var btReselectRunnable: Runnable? = null
    private val recordingSeq = java.util.concurrent.atomic.AtomicInteger(0)
    private var volumeReceiverRegistered = false
    private var appUpdater: AppUpdater? = null
    private var instanceChannel: MethodChannel? = null
    // The Flutter texture showing a PC window while the viewer is open.
    private var videoTexture: TextureRegistry.SurfaceProducer? = null
    private var videoWidth = 0
    private var videoHeight = 0
    private val gamepad by lazy {
        GamepadInput(this,
            onState = { on, b, lt, rt, lx, ly, rx, ry -> nativeGamepad(on, b, lt, rt, lx, ly, rx, ry) },
            onDevice = { name -> instanceChannel?.invokeMethod("onGamepad", name) })
    }
    private val inputTick = object : Runnable {
        override fun run() {
            nativeInputTick()
            mainHandler.postDelayed(this, 25)
        }
    }

    private val volumeReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            syncSystemVolume()
        }
    }

    private val volumeObserver = object : ContentObserver(Handler(Looper.getMainLooper())) {
        override fun onChange(selfChange: Boolean) {
            super.onChange(selfChange)
            syncSystemVolume()
        }
    }

    companion object {
        @Volatile
        var methodChannel: MethodChannel? = null
        @Volatile
        private var activeInstance: MainActivity? = null
        private const val TAG = "AudioBridge"

        init {
            System.loadLibrary("native_audio")
        }
    }

    // Existing native methods
    private external fun nativeRegisterActivity()
    private external fun nativeUnregisterActivity()
    private external fun nativeStartAudio(): Boolean
    private external fun nativeStopAudio()
    private external fun nativeFeedAudio(data: ByteArray)
    private external fun nativeGetLatency(): Double
    private external fun nativePrepareRecording(inputDeviceId: Int, muted: Boolean): Long
    private external fun nativeStartRecording(token: Long, serverIp: String, port: Int): Boolean
    private external fun nativeStopRecording(token: Long = 0)
    private external fun nativeSetMuted(muted: Boolean)
    private external fun nativeSetVolume(volume: Float)
    private external fun nativeSetSystemVolume(volume: Float)
    private external fun nativeSetVoiceCommunication(enabled: Boolean)
    private external fun nativeGetLatencyBreakdown(): DoubleArray
    private external fun nativeGetAudioState(): DoubleArray
    private external fun nativeGetOutputPeakLevel(): Float
    private external fun nativeGetInputPeakLevel(): Float

    // New ConnectionManager native methods
    private external fun nativeBeginNetworkOp(): Long
    private external fun nativeCurrentNetworkOp(): Long
    private external fun nativeConnect(serverIp: String, serverPort: Int,
                                       deviceName: String, deviceId: String,
                                       pskHex: String): String
    private external fun nativeConnectGen(serverIp: String, serverPort: Int,
                                          deviceName: String, deviceId: String,
                                          pskHex: String, generation: Long): String
    private external fun nativeDisconnect()
    private external fun nativeDisconnectGen(generation: Long)
    private external fun nativeSendControl(cmd: Int)
    private external fun nativeSendDesktopControl(request: Int, revision: Int, command: Int, value: Int): Boolean
    private external fun nativeSendVideoRequest(op: Int, quality: Int, fps: Int, keep: Int, kind: Int, source: Long, stream: Long): Boolean
    private external fun nativeStopVideo()
    private external fun nativeMouse(kind: Int, a: Int, b: Int)
    private external fun nativeGamepad(connected: Boolean, buttons: Int, leftTrigger: Int, rightTrigger: Int,
                                       leftX: Int, leftY: Int, rightX: Int, rightY: Int)
    private external fun nativeInputTick()
    private external fun nativeVideoStats(): DoubleArray
    private external fun nativeSetVideoSurface(surface: Surface?, width: Int, height: Int)
    private external fun nativeSendKeepalive()
    private external fun nativeSendPing()
    private external fun nativeGetRtt(): Double
    private external fun nativeIsConnected(): Boolean
    private external fun nativeIsDtlsActive(): Boolean

    // Called from native recv/connect threads via JNI to notify Dart of events
    @Suppress("unused")
    fun onNativeEvent(generation: Long, method: String, data: String) {
        runOnUiThread {
            if (generation != 0L && generation != nativeCurrentNetworkOp()) return@runOnUiThread
            try {
                // The native callback can have pinned the previous activity
                // just before a replacement registered. Use the current channel.
                methodChannel?.invokeMethod(method, data)
            } catch (e: Exception) {
                Log.w(TAG, "Failed to invoke Dart method '$method': ${e.message}")
            }
        }
    }

    private fun isBluetoothHeadsetConnected(): Boolean {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                if (ContextCompat.checkSelfPermission(this, android.Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) {
                    return false
                }
            }
            val bluetoothManager = getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
            val adapter = bluetoothManager?.adapter ?: return false
            // Check if any headset or hands-free device is connected
            return adapter.getProfileConnectionState(BluetoothProfile.HEADSET) == BluetoothProfile.STATE_CONNECTED
        } catch (e: Exception) {
            Log.w(TAG, "Error checking Bluetooth headset: ${e.message}")
            return false
        }
    }

    private fun isBluetoothVoice(device: AudioDeviceInfo?) = device != null &&
        (device.type == AudioDeviceInfo.TYPE_BLUETOOTH_SCO ||
            (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && device.type == AudioDeviceInfo.TYPE_BLE_HEADSET))

    /** Finds a connected Bluetooth voice device on Android 12+, or null if none is available. */
    private fun findBluetoothVoiceDevice(audioManager: AudioManager): AudioDeviceInfo? {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return null
        return audioManager.availableCommunicationDevices.firstOrNull { isBluetoothVoice(it) }
    }

    private fun isPhoneCallActive(audioManager: AudioManager): Boolean {
        val mode = audioManager.mode
        return mode == AudioManager.MODE_IN_CALL ||
            mode == AudioManager.MODE_RINGTONE ||
            (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && mode == AudioManager.MODE_CALL_SCREENING)
    }

    private fun startBluetoothSco() {
        if (bluetoothScoActive) return
        try {
            val audioManager = getSystemService(Context.AUDIO_SERVICE) as AudioManager
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                val device = findBluetoothVoiceDevice(audioManager)
                if (device == null) {
                    Log.i(TAG, "No Bluetooth voice device available; keeping current audio route")
                    return
                }
                audioManager.mode = AudioManager.MODE_IN_COMMUNICATION
                if (!audioManager.setCommunicationDevice(device)) {
                    audioManager.mode = AudioManager.MODE_NORMAL
                    Log.w(TAG, "Failed to select Bluetooth voice device")
                    return
                }
                // Android 12+: keep the headset mic selected if another app or a route change moves it.
                if (communicationListener == null) {
                    val listener = AudioManager.OnCommunicationDeviceChangedListener { changed ->
                        if (!bluetoothScoActive || isBluetoothVoice(changed)) return@OnCommunicationDeviceChangedListener
                        btReselectRunnable?.let { mainHandler.removeCallbacks(it) }
                        val reselect = Runnable {
                            btReselectRunnable = null
                            if (!bluetoothScoActive || isPhoneCallActive(audioManager)) return@Runnable
                            if (!isBluetoothVoice(audioManager.communicationDevice)) {
                                val btDevice = findBluetoothVoiceDevice(audioManager) ?: return@Runnable
                                audioManager.mode = AudioManager.MODE_IN_COMMUNICATION
                                if (audioManager.setCommunicationDevice(btDevice)) {
                                    Log.i(TAG, "Bluetooth mic re-selected")
                                }
                            }
                        }
                        btReselectRunnable = reselect
                        mainHandler.postDelayed(reselect, 1000)
                    }
                    audioManager.addOnCommunicationDeviceChangedListener(ContextCompat.getMainExecutor(this), listener)
                    communicationListener = listener
                }
            } else {
                audioManager.mode = AudioManager.MODE_IN_COMMUNICATION
                @Suppress("DEPRECATION")
                audioManager.startBluetoothSco()
                @Suppress("DEPRECATION")
                audioManager.isBluetoothScoOn = true
            }
            bluetoothScoActive = true
            Log.i(TAG, "Bluetooth voice route started - using BT mic")
        } catch (e: Exception) {
            Log.w(TAG, "Failed to start Bluetooth SCO: ${e.message}")
        }
    }

    private fun stopBluetoothSco() {
        btReselectRunnable?.let { mainHandler.removeCallbacks(it) }
        btReselectRunnable = null
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            AudioCallService.endCall()
        }
        if (!bluetoothScoActive && communicationListener == null) return
        try {
            val audioManager = getSystemService(Context.AUDIO_SERVICE) as AudioManager
            bluetoothScoActive = false
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                communicationListener?.let { audioManager.removeOnCommunicationDeviceChangedListener(it) }
                communicationListener = null
                audioManager.clearCommunicationDevice()
            } else {
                @Suppress("DEPRECATION")
                audioManager.isBluetoothScoOn = false
                @Suppress("DEPRECATION")
                audioManager.stopBluetoothSco()
            }
            audioManager.mode = AudioManager.MODE_NORMAL
            Log.i(TAG, "Bluetooth voice route stopped")
        } catch (e: Exception) {
            Log.w(TAG, "Failed to stop Bluetooth SCO: ${e.message}")
        }
    }

    private fun syncSystemVolume() {
        try {
            val audioManager = getSystemService(Context.AUDIO_SERVICE) as AudioManager
            val maxVol = audioManager.getStreamMaxVolume(AudioManager.STREAM_MUSIC)
            val minVol = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                audioManager.getStreamMinVolume(AudioManager.STREAM_MUSIC)
            } else 0
            val curVol = audioManager.getStreamVolume(AudioManager.STREAM_MUSIC)
            val isMuted = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                audioManager.isStreamMute(AudioManager.STREAM_MUSIC)
            } else (curVol <= 0)

            val gain: Float = when {
                isMuted || curVol <= minVol -> 0.0f
                curVol >= maxVol -> 1.0f
                else -> {
                    var computed: Float? = null
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                        try {
                            var devType = AudioDeviceInfo.TYPE_BUILTIN_SPEAKER
                            for (dev in audioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS)) {
                                when (dev.type) {
                                    AudioDeviceInfo.TYPE_WIRED_HEADPHONES,
                                    AudioDeviceInfo.TYPE_WIRED_HEADSET,
                                    AudioDeviceInfo.TYPE_USB_HEADSET,
                                    AudioDeviceInfo.TYPE_USB_DEVICE,
                                    AudioDeviceInfo.TYPE_BLUETOOTH_A2DP,
                                    AudioDeviceInfo.TYPE_BLE_HEADSET -> {
                                        devType = dev.type
                                        break
                                    }
                                }
                            }
                            val db = audioManager.getStreamVolumeDb(AudioManager.STREAM_MUSIC, curVol, devType)
                            computed = if (db <= -90f) 0.0f else 10.0.pow((db / 20.0)).toFloat().coerceIn(0.0f, 1.0f)
                        } catch (_: Exception) {}
                    }
                    if (computed != null) {
                        computed
                    } else {
                        val span = (maxVol - minVol).coerceAtLeast(1)
                        val norm = (curVol - minVol).toDouble() / span.toDouble()
                        10.0.pow((-48.0 * (1.0 - norm)) / 20.0).toFloat().coerceIn(0.0f, 1.0f)
                    }
                }
            }
            nativeSetSystemVolume(gain)
        } catch (e: Exception) {
            Log.w(TAG, "Failed to sync system volume: ${e.message}")
        }
    }

    private fun registerVolumeTracking() {
        if (volumeReceiverRegistered) return
        try {
            val filter = IntentFilter("android.media.VOLUME_CHANGED_ACTION")
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(volumeReceiver, filter, Context.RECEIVER_EXPORTED)
            } else {
                registerReceiver(volumeReceiver, filter)
            }
            contentResolver.registerContentObserver(Settings.System.CONTENT_URI, true, volumeObserver)
            volumeReceiverRegistered = true
        } catch (e: Exception) {
            Log.w(TAG, "Failed to register volume tracking: ${e.message}")
        }
    }

    private fun unregisterVolumeTracking() {
        if (!volumeReceiverRegistered) return
        try { unregisterReceiver(volumeReceiver) } catch (_: Exception) {}
        try { contentResolver.unregisterContentObserver(volumeObserver) } catch (_: Exception) {}
        volumeReceiverRegistered = false
    }

    /** The fastest refresh of the screen at its current resolution. */
    @Suppress("DEPRECATION")
    private fun fastestDisplayMode() = windowManager.defaultDisplay.let { screen ->
        screen.supportedModes.filter {
            it.physicalWidth == screen.mode.physicalWidth && it.physicalHeight == screen.mode.physicalHeight
        }.maxByOrNull { it.refreshRate }
    }

    /** Phones drop to 60 Hz when nothing is touched, which would discard faster video. */
    private fun setVideoFps(fps: Int) {
        val mode = if (fps > 60) fastestDisplayMode()?.modeId ?: 0 else 0
        if (window.attributes.preferredDisplayModeId != mode)
            window.attributes = window.attributes.apply { preferredDisplayModeId = mode }
    }

    private fun openVideoTexture(engine: FlutterEngine): Long {
        closeVideoTexture()
        val texture = engine.renderer.createSurfaceProducer()
        texture.setCallback(object : TextureRegistry.SurfaceProducer.Callback {
            // Android may take the surface away while the app is in the background.
            override fun onSurfaceCleanup() = nativeSetVideoSurface(null, 0, 0)
            override fun onSurfaceAvailable() {
                if (videoTexture === texture && videoWidth > 0) {
                    nativeSetVideoSurface(texture.surface, videoWidth, videoHeight)
                }
            }
        })
        videoTexture = texture
        gamepad.watch(true)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        return texture.id()
    }

    /** The game controller belongs to the PC only while a PC window is watched and may be controlled. */
    private fun setVideoInput(on: Boolean) {
        mainHandler.removeCallbacks(inputTick)
        if (on) mainHandler.post(inputTick)
        gamepad.setForwarding(on)
    }

    override fun dispatchKeyEvent(event: KeyEvent) = gamepad.key(event) || super.dispatchKeyEvent(event)
    override fun dispatchGenericMotionEvent(event: MotionEvent) =
        gamepad.motion(event) || super.dispatchGenericMotionEvent(event)

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!hasFocus) gamepad.release()
    }

    private fun closeVideoTexture() {
        val texture = videoTexture ?: return
        videoTexture = null
        setVideoInput(false)
        gamepad.watch(false)
        setVideoFps(0)
        videoWidth = 0
        videoHeight = 0
        nativeStopVideo()
        nativeSetVideoSurface(null, 0, 0) // Returns after the decoder has let go of it.
        texture.release()
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
    }

    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)
        appUpdater = AppUpdater(this, MethodChannel(flutterEngine.dartExecutor.binaryMessenger, "com.audiobridge/updates"))
        registerVolumeTracking()
        syncSystemVolume()

        val channel = MethodChannel(flutterEngine.dartExecutor.binaryMessenger, CHANNEL)
        instanceChannel = channel
        methodChannel = channel
        activeInstance = this
        nativeRegisterActivity()

        channel.setMethodCallHandler { call, result ->
            when (call.method) {
                "requestPermissions" -> {
                    val perms = mutableListOf<String>()
                    if (ContextCompat.checkSelfPermission(this@MainActivity, android.Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
                        perms.add(android.Manifest.permission.RECORD_AUDIO)
                    }
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                        if (ContextCompat.checkSelfPermission(this@MainActivity, android.Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                            perms.add(android.Manifest.permission.POST_NOTIFICATIONS)
                        }
                    }
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                        if (ContextCompat.checkSelfPermission(this@MainActivity, android.Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) {
                            perms.add(android.Manifest.permission.BLUETOOTH_CONNECT)
                        }
                    }
                    if (perms.isNotEmpty()) {
                        requestPermissions(perms.toTypedArray(), 100)
                    }
                    result.success(null)
                }
                "startAudio" -> {
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                        if (ContextCompat.checkSelfPermission(this@MainActivity, android.Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                            requestPermissions(arrayOf(android.Manifest.permission.POST_NOTIFICATIONS), 101)
                        }
                    }

                    val serverName = call.argument<String>("serverName") ?: "AudioBridge"
                    val serviceIntent = Intent(this@MainActivity, AudioForegroundService::class.java).apply {
                        putExtra("serverName", serverName)
                    }
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                        startForegroundService(serviceIntent)
                    } else {
                        startService(serviceIntent)
                    }

                    syncSystemVolume()
                    if (!nativeStarted) {
                        nativeStarted = nativeStartAudio()
                    }
                    syncSystemVolume()
                    result.success(nativeStarted)
                }
                "stopAudio" -> {
                    recordingSeq.incrementAndGet()
                    val serviceIntent = Intent(this@MainActivity, AudioForegroundService::class.java)
                    stopService(serviceIntent)

                    if (nativeStarted) {
                        nativeStopAudio()
                        nativeStarted = false
                    }
                    stopBluetoothSco()
                    nativeSetVoiceCommunication(false)
                    result.success(null)
                }
                "feedAudio" -> {
                    val data = call.arguments as? ByteArray
                    if (data != null && nativeStarted) {
                        nativeFeedAudio(data)
                    }
                    result.success(null)
                }
                "getLatency" -> {
                    result.success(if (nativeStarted) nativeGetLatency() else 0.0)
                }
                "getLatencyBreakdown" -> {
                    if (nativeStarted) {
                        val breakdown = nativeGetLatencyBreakdown()
                        result.success(mapOf(
                            "jitterBufferMs" to breakdown[0],
                            "outputBufferMs" to breakdown[1]
                        ))
                    } else {
                        result.success(mapOf(
                            "jitterBufferMs" to 0.0,
                            "outputBufferMs" to 0.0
                        ))
                    }
                }
                "startRecording" -> {
                    if (ContextCompat.checkSelfPermission(this@MainActivity, android.Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
                        requestPermissions(arrayOf(android.Manifest.permission.RECORD_AUDIO), 102)
                        result.error("PERMISSION_DENIED", "Microphone permission not granted", null)
                    } else {
                        // Request BLUETOOTH_CONNECT if needed (Android 12+)
                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                            if (ContextCompat.checkSelfPermission(this@MainActivity, android.Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) {
                                requestPermissions(arrayOf(android.Manifest.permission.BLUETOOTH_CONNECT), 103)
                            }
                        }

                        val args = call.arguments as? Map<String, Any>
                        val micSource = args?.get("micSource") as? String ?: "auto"
                        val ip = args?.get("ip") as? String ?: ""
                        val port = args?.get("port") as? Int ?: 0
                        val seq = recordingSeq.incrementAndGet()

                        // Manage Bluetooth SCO without tearing down an already-active BT route.
                        val wantBt = when (micSource) {
                            "auto" -> isBluetoothHeadsetConnected()
                            "bluetooth" -> true
                            else -> false
                        }
                        if (wantBt) {
                            startBluetoothSco()
                        } else {
                            stopBluetoothSco()
                        }
                        val btActive = wantBt && bluetoothScoActive
                        val waitForBtRoute = btActive && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                        val inputId = if (micSource == "phone") {
                            val manager = getSystemService(AudioManager::class.java)
                            val handset = manager.getDevices(AudioManager.GET_DEVICES_INPUTS)
                                .firstOrNull { it.type == AudioDeviceInfo.TYPE_BUILTIN_MIC }
                            if (handset == null) {
                                result.error("NO_HANDSET_MIC", "Android could not find a built-in microphone.", null)
                                return@setMethodCallHandler
                            }
                            handset.id
                        } else 0
                        val muted = (args?.get("muted") == true) xor AudioForegroundService.pendingStartMuted()
                        val token = nativePrepareRecording(inputId, muted)
                        AudioForegroundService.refreshMic()

                        Thread {
                            if (waitForBtRoute) {
                                val audioManager = getSystemService(Context.AUDIO_SERVICE) as AudioManager
                                val deadline = android.os.SystemClock.elapsedRealtime() + 1200L
                                while (recordingSeq.get() == seq &&
                                    !isBluetoothVoice(audioManager.communicationDevice) &&
                                    android.os.SystemClock.elapsedRealtime() < deadline) {
                                    try { Thread.sleep(50) } catch (_: InterruptedException) { break }
                                }
                                if (recordingSeq.get() == seq && isBluetoothVoice(audioManager.communicationDevice)) {
                                    try { Thread.sleep(150) } catch (_: InterruptedException) {}
                                }
                            }

                            if (recordingSeq.get() != seq) {
                                nativeStopRecording(token)
                                runOnUiThread { result.success(false) }
                                return@Thread
                            }

                            if (btActive) {
                                // Switch playback to USAGE_VOICE_COMMUNICATION before placing
                                // the self-managed Telecom call so Android's call-muting logic
                                // never silences AudioBridge playback during BT mic sessions.
                                nativeSetVoiceCommunication(true)
                                if (recordingSeq.get() != seq) {
                                    nativeStopRecording(token)
                                    runOnUiThread { result.success(false) }
                                    return@Thread
                                }
                            } else {
                                nativeSetVoiceCommunication(false)
                            }

                            val started = nativeStartRecording(token, ip, port)
                            if (recordingSeq.get() != seq) {
                                nativeStopRecording(token)
                                runOnUiThread { result.success(false) }
                                return@Thread
                            }
                            if (!started && btActive) {
                                nativeSetVoiceCommunication(false)
                            }

                            runOnUiThread {
                                if (recordingSeq.get() != seq) {
                                    nativeStopRecording(token)
                                    result.success(false)
                                    return@runOnUiThread
                                }
                                if (started) {
                                    if (btActive && bluetoothScoActive && Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                                        AudioCallService.startCall(this@MainActivity)
                                    }
                                    // Claim background microphone access while the app is still in front.
                                    try {
                                        startService(Intent(this@MainActivity, AudioForegroundService::class.java)
                                            .setAction(AudioForegroundService.ACTION_ENABLE_MIC))
                                    } catch (e: Exception) {
                                        Log.w(TAG, "Could not enable background microphone: ${e.message}")
                                    }
                                } else {
                                    stopBluetoothSco()
                                }
                                AudioForegroundService.refreshMic()
                                if (!started && micSource == "phone") {
                                    result.error("HANDSET_MIC_FAILED", "Android could not open the built-in microphone.", null)
                                } else result.success(started)
                            }
                        }.start()
                    }
                }
                "stopRecording" -> {
                    val seq = recordingSeq.incrementAndGet()
                    nativeStopRecording()
                    AudioForegroundService.refreshMic()
                    stopBluetoothSco()
                    Thread {
                        if (recordingSeq.get() == seq) {
                            nativeSetVoiceCommunication(false)
                        }
                        runOnUiThread { result.success(null) }
                    }.start()
                }
                "setMicMuted" -> {
                    NativeMic.setMuted(call.arguments as? Boolean ?: false)
                    AudioForegroundService.refreshMic()
                    result.success(null)
                }
                "setMuted" -> {
                    val muted = call.arguments as? Boolean ?: false
                    nativeSetMuted(muted)
                    result.success(null)
                }
                "setVolume" -> {
                    val volume = (call.arguments as? Double)?.toFloat() ?: 1.0f
                    nativeSetVolume(volume)
                    result.success(null)
                }
                "updateServiceState" -> {
                    val args = call.arguments as? Map<String, Any>
                    if (args != null) {
                        val updateIntent = Intent(this@MainActivity, AudioForegroundService::class.java).apply {
                            action = AudioForegroundService.ACTION_UPDATE_STATE
                            putExtra("paused", args["paused"] as? Boolean ?: false)
                            putExtra("mediaPlaying", args["mediaPlaying"] as? Boolean ?: false)
                            putExtra("serverName", args["serverName"] as? String ?: "AudioBridge")
                        }
                        startService(updateIntent)
                    }
                    result.success(null)
                }
                // New ConnectionManager methods
                "connect" -> {
                    val args = call.arguments as? Map<String, Any>
                    val ip = args?.get("ip") as? String ?: ""
                    val port = args?.get("port") as? Int ?: 4012
                    val devName = args?.get("deviceName") as? String ?: "AudioBridge Client"
                    val devId = args?.get("deviceId") as? String ?: ""
                    val psk = args?.get("pskHex") as? String ?: ""

                    // Reserve the lifecycle token synchronously on the UI thread so a
                    // subsequent disconnect always cancels this attempt regardless of thread scheduling.
                    val generation = nativeBeginNetworkOp()
                    Thread {
                        val connectResult = nativeConnectGen(ip, port, devName, devId, psk, generation)
                        runOnUiThread {
                            result.success(connectResult)
                        }
                    }.start()
                }
                "disconnect" -> {
                    val generation = nativeBeginNetworkOp()
                    nativeDisconnectGen(generation)
                    result.success(null)
                }
                "sendControl" -> {
                    val cmd = call.arguments as? Int ?: 0
                    nativeSendControl(cmd)
                    result.success(null)
                }
                "sendDesktopControl" -> {
                    val args = call.arguments as? Map<*, *>
                    val request = args?.get("request") as? Int
                    val revision = args?.get("revision") as? Int
                    val command = args?.get("command") as? Int
                    val value = args?.get("value") as? Int
                    if (request == null || revision == null || command == null || value == null) {
                        result.error("invalid_control", "Invalid desktop control request", null)
                    } else {
                        result.success(nativeSendDesktopControl(request, revision, command, value))
                    }
                }
                "videoOpen" -> result.success(openVideoTexture(flutterEngine))
                "videoClose" -> {
                    closeVideoTexture()
                    result.success(null)
                }
                "videoSurface" -> {
                    val texture = videoTexture
                    val width = call.argument<Int>("width") ?: 0
                    val height = call.argument<Int>("height") ?: 0
                    if (texture == null || width <= 0 || height <= 0) {
                        result.success(false)
                    } else {
                        videoWidth = width
                        videoHeight = height
                        // Detach first: resizing replaces the surface the decoder draws on.
                        nativeSetVideoSurface(null, 0, 0)
                        texture.setSize(width, height)
                        nativeSetVideoSurface(texture.surface, width, height)
                        result.success(true)
                    }
                }
                "videoMaxFps" -> result.success(fastestDisplayMode()?.refreshRate?.toInt() ?: 60)
                "videoFps" -> {
                    setVideoFps(call.argument<Int>("fps") ?: 0)
                    result.success(null)
                }
                "videoInput" -> {
                    setVideoInput(videoTexture != null && call.argument<Boolean>("on") == true)
                    result.success(null)
                }
                "videoMouse" -> {
                    nativeMouse(call.argument<Int>("kind") ?: -1, call.argument<Int>("a") ?: 0, call.argument<Int>("b") ?: 0)
                    result.success(null)
                }
                "videoStats" -> {
                    val stats = nativeVideoStats()
                    result.success(mapOf(
                        "rendered" to stats[0].toLong(),
                        "bytes" to stats[1].toLong(),
                        "recoveries" to stats[2].toInt(),
                        "hostMs" to stats[3],
                        "decodeMs" to stats[4],
                        "idleMs" to stats[5],
                        "rttMs" to stats[6]
                    ))
                }
                "videoRequest" -> result.success(nativeSendVideoRequest(
                    call.argument<Int>("op") ?: -1,
                    call.argument<Int>("quality") ?: 0,
                    call.argument<Int>("fps") ?: 0,
                    call.argument<Int>("keep") ?: 0,
                    call.argument<Int>("kind") ?: 0,
                    call.argument<Number>("source")?.toLong() ?: 0L,
                    call.argument<Number>("stream")?.toLong() ?: 0L))
                "moveToBackground" -> {
                    result.success(moveTaskToBack(true))
                }
                "sendKeepalive" -> {
                    nativeSendKeepalive()
                    result.success(null)
                }
                "sendPing" -> {
                    nativeSendPing()
                    result.success(null)
                }
                "getRtt" -> {
                    result.success(nativeGetRtt())
                }
                "isConnected" -> {
                    result.success(nativeIsConnected())
                }
                "isDtlsActive" -> {
                    result.success(nativeIsDtlsActive())
                }
                "getAudioLevels" -> {
                    result.success(mapOf(
                        "output" to nativeGetOutputPeakLevel().toDouble(),
                        "input" to nativeGetInputPeakLevel().toDouble()
                    ))
                }
                "getAudioState" -> {
                    val state = nativeGetAudioState()
                    result.success(mapOf(
                        "playing" to (state[0] != 0.0),
                        "muted" to (state[1] != 0.0),
                        "volume" to state[2],
                        "systemVolume" to state[3]
                    ) + NativeMic.state().toMap())
                }
                else -> result.notImplemented()
            }
        }
    }

    override fun onDestroy() {
        closeVideoTexture()
        nativeUnregisterActivity()
        recordingSeq.incrementAndGet()
        appUpdater?.close()
        val isActive = activeInstance === this || activeInstance == null
        if (isActive) {
            stopBluetoothSco()
            nativeSetVoiceCommunication(false)
            activeInstance = null
        } else {
            btReselectRunnable?.let { mainHandler.removeCallbacks(it) }
            btReselectRunnable = null
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && communicationListener != null) {
                try {
                    val audioManager = getSystemService(Context.AUDIO_SERVICE) as AudioManager
                    communicationListener?.let { audioManager.removeOnCommunicationDeviceChangedListener(it) }
                } catch (_: Exception) {}
                communicationListener = null
            }
            bluetoothScoActive = false
        }
        unregisterVolumeTracking()
        if (methodChannel === instanceChannel) {
            methodChannel = null
            AudioForegroundService.refreshMic(replay = true)
        }
        instanceChannel = null
        super.onDestroy()
    }

    override fun onResume() {
        super.onResume()
        if (instanceChannel != null) {
            methodChannel = instanceChannel
            activeInstance = this
            nativeRegisterActivity()
            AudioForegroundService.refreshMic(replay = true)
        }
        appUpdater?.onResume()
    }

}
