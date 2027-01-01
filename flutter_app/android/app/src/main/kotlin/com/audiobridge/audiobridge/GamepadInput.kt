package com.audiobridge.audiobridge

import android.content.Context
import android.hardware.input.InputManager
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import kotlin.math.abs
import kotlin.math.roundToInt

/** Turns a game controller connected to this phone into the state of an Xbox 360 controller. */
class GamepadInput(
    context: Context,
    private val onState: (connected: Boolean, buttons: Int, leftTrigger: Int, rightTrigger: Int,
                          leftX: Int, leftY: Int, rightX: Int, rightY: Int) -> Unit,
    /** The connected controller's name, or null. Only while watching for one. */
    private val onDevice: (String?) -> Unit,
) : InputManager.InputDeviceListener {
    private val manager = context.getSystemService(Context.INPUT_SERVICE) as InputManager
    private var device: InputDevice? = null
    private var watching = false
    private var forwarding = false
    private var keys = 0
    private var hat = 0
    private var triggerKeys = 0 // controllers with plain trigger buttons have no trigger axes
    private val triggers = IntArray(2)
    private val sticks = IntArray(4)
    private var layout = Layout(null)

    /** Which axes are the right stick and the triggers. Controllers without a known layout differ. */
    private class Layout(device: InputDevice?) {
        private val axes = device?.motionRanges.orEmpty()
            .filter { it.isFromSource(InputDevice.SOURCE_JOYSTICK) }.map { it.axis }.toSet()
        private val named = listOf(MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_RTRIGGER,
            MotionEvent.AXIS_BRAKE, MotionEvent.AXIS_GAS).any { it in axes }
        // Without trigger axes, a pad with all four has its triggers on Z and RZ, except Sony's
        // older ones, which have them on RX and RY.
        private val unnamed = !named && listOf(MotionEvent.AXIS_RX, MotionEvent.AXIS_RY,
            MotionEvent.AXIS_Z, MotionEvent.AXIS_RZ).all { it in axes }
        val swapped = unnamed && device?.vendorId != 0x054c
        val analogTriggers = named || unnamed
        val triggers = when {
            swapped -> MotionEvent.AXIS_Z to MotionEvent.AXIS_RZ
            unnamed -> MotionEvent.AXIS_RX to MotionEvent.AXIS_RY
            else -> null
        }
        val rightX = if (swapped) MotionEvent.AXIS_RX else MotionEvent.AXIS_Z
        val rightY = if (swapped) MotionEvent.AXIS_RY else MotionEvent.AXIS_RZ
        val range = { axis: Int -> device?.getMotionRange(axis, InputDevice.SOURCE_JOYSTICK) }
    }

    fun watch(on: Boolean) {
        if (on == watching) return
        watching = on
        if (on) manager.registerInputDeviceListener(this, null) else manager.unregisterInputDeviceListener(this)
        select(if (on) find() else null)
    }

    /** While on, the controller's input goes to the PC instead of this app. */
    fun setForwarding(on: Boolean) {
        if (on == forwarding) return
        forwarding = on
        center()
        send()
    }

    /** Another window took the focus, so releases may never arrive. */
    fun release() {
        if (!forwarding) return
        center()
        send()
    }

    override fun onInputDeviceAdded(id: Int) { if (device == null) select(find()) }
    override fun onInputDeviceChanged(id: Int) = Unit
    override fun onInputDeviceRemoved(id: Int) { if (id == device?.id) select(find()) }

    private fun find() = manager.inputDeviceIds.toList().mapNotNull { manager.getInputDevice(it) }.firstOrNull(::isGamepad)

    private fun isGamepad(candidate: InputDevice) =
        !candidate.isVirtual && candidate.supportsSource(InputDevice.SOURCE_GAMEPAD) &&
            candidate.supportsSource(InputDevice.SOURCE_JOYSTICK)

    private fun select(next: InputDevice?) {
        if (next?.id == device?.id) return
        device = next
        layout = Layout(next)
        center()
        send()
        onDevice(next?.name)
    }

    private fun center() {
        keys = 0
        hat = 0
        triggerKeys = 0
        triggers.fill(0)
        sticks.fill(0)
    }

    private fun send() {
        val trigger = { i: Int -> maxOf(triggers[i], if (triggerKeys shr i and 1 != 0) 255 else 0) }
        onState(forwarding && device != null, keys or hat, trigger(0), trigger(1),
            sticks[0], sticks[1], sticks[2], sticks[3])
    }

    /** With several controllers connected, the one last used counts. */
    private fun accepts(id: Int, used: Boolean): Boolean {
        if (!forwarding) return false
        if (id == device?.id) return true
        if (!used) return false // A resting stick trembles, too.
        val other = manager.getInputDevice(id) ?: return false
        if (!isGamepad(other)) return false
        select(other)
        return true
    }

    fun key(event: KeyEvent): Boolean {
        val trigger = when (event.keyCode) {
            KeyEvent.KEYCODE_BUTTON_L2 -> 1
            KeyEvent.KEYCODE_BUTTON_R2 -> 2
            else -> 0
        }
        val button = BUTTONS[event.keyCode] ?: 0
        if ((trigger == 0 && button == 0) || !accepts(event.deviceId, event.action == KeyEvent.ACTION_DOWN)) return false
        if (event.repeatCount > 0) return true
        val down = event.action == KeyEvent.ACTION_DOWN
        keys = if (down) keys or button else keys and button.inv()
        // Many controllers also report a trigger as a button, already at a light pull.
        if (!layout.analogTriggers) {
            triggerKeys = if (down) triggerKeys or trigger else triggerKeys and trigger.inv()
        }
        send()
        return true
    }

    fun motion(event: MotionEvent): Boolean {
        if (!event.isFromSource(InputDevice.SOURCE_JOYSTICK)) return false
        if (event.action == MotionEvent.ACTION_CANCEL && event.deviceId == device?.id) release()
        if (event.action != MotionEvent.ACTION_MOVE ||
            !accepts(event.deviceId, STICKS.any { abs(event.getAxisValue(it)) > 0.5f })) return false
        val x = event.getAxisValue(MotionEvent.AXIS_HAT_X)
        val y = event.getAxisValue(MotionEvent.AXIS_HAT_Y)
        hat = (if (y < -0.5f) 1 else 0) or (if (y > 0.5f) 2 else 0) or (if (x < -0.5f) 4 else 0) or (if (x > 0.5f) 8 else 0)
        val other = layout.triggers
        if (other != null) {
            triggers[0] = pull(event, other.first)
            triggers[1] = pull(event, other.second)
        } else {
            triggers[0] = trigger(event, MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE)
            triggers[1] = trigger(event, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS)
        }
        // Android points down where Xbox controllers point up.
        sticks[0] = stick(event, MotionEvent.AXIS_X, 1)
        sticks[1] = stick(event, MotionEvent.AXIS_Y, -1)
        sticks[2] = stick(event, layout.rightX, 1)
        sticks[3] = stick(event, layout.rightY, -1)
        send()
        return true
    }

    private fun trigger(event: MotionEvent, vararg axes: Int) =
        (axes.maxOf { event.getAxisValue(it) }.coerceIn(0f, 1f) * 255).roundToInt()

    /** An axis Android does not know as a trigger may rest at -1 instead of 0. */
    private fun pull(event: MotionEvent, axis: Int): Int {
        val range = layout.range(axis) ?: return 0
        if (range.range <= 0f) return 0
        return ((event.getAxisValue(axis) - range.min) / range.range * 255).roundToInt().coerceIn(0, 255)
    }

    private fun stick(event: MotionEvent, axis: Int, sign: Int): Int {
        val value = event.getAxisValue(axis)
        // The controller's own noise around the center; games add their larger dead zones.
        val flat = event.device?.getMotionRange(axis, event.source)?.flat ?: 0f
        return if (abs(value) <= flat) 0 else (value * sign * 32767).roundToInt().coerceIn(-32767, 32767)
    }

    private companion object {
        val STICKS = intArrayOf(MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_HAT_X, MotionEvent.AXIS_HAT_Y)
        val BUTTONS = mapOf( // XINPUT_GAMEPAD button bits
            KeyEvent.KEYCODE_DPAD_UP to 0x0001,
            KeyEvent.KEYCODE_DPAD_DOWN to 0x0002,
            KeyEvent.KEYCODE_DPAD_LEFT to 0x0004,
            KeyEvent.KEYCODE_DPAD_RIGHT to 0x0008,
            KeyEvent.KEYCODE_BUTTON_START to 0x0010,
            KeyEvent.KEYCODE_BUTTON_SELECT to 0x0020,
            KeyEvent.KEYCODE_BUTTON_THUMBL to 0x0040,
            KeyEvent.KEYCODE_BUTTON_THUMBR to 0x0080,
            KeyEvent.KEYCODE_BUTTON_L1 to 0x0100,
            KeyEvent.KEYCODE_BUTTON_R1 to 0x0200,
            KeyEvent.KEYCODE_BUTTON_MODE to 0x0400,
            KeyEvent.KEYCODE_BUTTON_A to 0x1000,
            KeyEvent.KEYCODE_BUTTON_B to 0x2000,
            KeyEvent.KEYCODE_BUTTON_X to 0x4000,
            KeyEvent.KEYCODE_BUTTON_Y to 0x8000,
        )
    }
}
