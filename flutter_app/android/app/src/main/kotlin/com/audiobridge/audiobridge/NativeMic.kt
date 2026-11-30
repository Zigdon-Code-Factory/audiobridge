package com.audiobridge.audiobridge

data class MicState(val requested: Boolean, val capturing: Boolean, val muted: Boolean) {
    val status: String get() = when {
        !requested -> "Mic off"
        !capturing -> if (muted) "Mic waiting for input (muted)" else "Mic waiting for input"
        muted -> "Mic muted"
        else -> "Mic on"
    }
    val action: String get() = if (!requested) "Start mic" else if (muted) "Unmute" else "Mute"

    fun toMap() = mapOf("micRequested" to requested, "recording" to capturing, "micMuted" to muted)
}

/** Microphone controls that the foreground service can use without the activity. */
object NativeMic {
    init {
        System.loadLibrary("native_audio")
    }

    external fun setMuted(muted: Boolean)
    private external fun stateFlags(): Int
    fun state(): MicState {
        val flags = stateFlags()
        return MicState(flags and 1 != 0, flags and 2 != 0, flags and 4 != 0)
    }
}
