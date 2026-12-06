package com.basegamer.client

import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import kotlin.math.abs
import kotlin.math.max

/**
 * Controle físico (Bluetooth ou USB) ligado no celular: Xbox, PlayStation, 8BitDo, genéricos...
 * O Android entrega botões como KeyEvent e analógicos/gatilhos como MotionEvent; aqui vira o mesmo
 * [GamepadState] dos controles na tela (e chega no PC como o controle de Xbox virtual).
 *
 * [onChange] é chamado a cada mudança. [onMenu] = botão "home" do controle (Xbox/PS), abre o menu ⚙.
 */
class PhysicalGamepad(
    private val onChange: (GamepadState) -> Unit,
    private val onMenu: () -> Unit,
) {
    private var buttons = 0
    private var lt = 0f; private var rt = 0f
    private var ltKey = false; private var rtKey = false
    private var lx = 0f; private var ly = 0f; private var rx = 0f; private var ry = 0f
    private var hatBits = 0
    private var last = GamepadState()

    /** Nome do último controle usado (para avisar na tela). */
    var deviceName: String? = null
        private set
    /** Controle usado pela primeira vez nesta sessão. */
    var onFirstUse: ((String) -> Unit)? = null

    val state: GamepadState get() = last

    private fun isPad(source: Int) =
        (source and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
            (source and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK

    private fun seen(dev: InputDevice?) {
        val n = dev?.name ?: "Controle"
        if (deviceName == null) {
            deviceName = n
            onFirstUse?.invoke(n)
        }
        deviceName = n
    }

    /** true = o evento era do controle e já foi tratado. */
    fun onKey(e: KeyEvent): Boolean {
        if (!isPad(e.source) && !KeyEvent.isGamepadButton(e.keyCode)) return false
        val down = e.action == KeyEvent.ACTION_DOWN
        if (e.action != KeyEvent.ACTION_DOWN && e.action != KeyEvent.ACTION_UP) return false
        val bit = when (e.keyCode) {
            KeyEvent.KEYCODE_BUTTON_A -> GamepadState.A
            KeyEvent.KEYCODE_BUTTON_B -> GamepadState.B
            KeyEvent.KEYCODE_BUTTON_X -> GamepadState.X
            KeyEvent.KEYCODE_BUTTON_Y -> GamepadState.Y
            KeyEvent.KEYCODE_BUTTON_L1 -> GamepadState.LB
            KeyEvent.KEYCODE_BUTTON_R1 -> GamepadState.RB
            KeyEvent.KEYCODE_BUTTON_THUMBL -> GamepadState.LEFT_THUMB
            KeyEvent.KEYCODE_BUTTON_THUMBR -> GamepadState.RIGHT_THUMB
            KeyEvent.KEYCODE_BUTTON_START -> GamepadState.START
            KeyEvent.KEYCODE_BUTTON_SELECT -> GamepadState.BACK
            KeyEvent.KEYCODE_DPAD_UP -> GamepadState.DPAD_UP
            KeyEvent.KEYCODE_DPAD_DOWN -> GamepadState.DPAD_DOWN
            KeyEvent.KEYCODE_DPAD_LEFT -> GamepadState.DPAD_LEFT
            KeyEvent.KEYCODE_DPAD_RIGHT -> GamepadState.DPAD_RIGHT
            KeyEvent.KEYCODE_BUTTON_L2 -> { ltKey = down; publish(); seen(e.device); return true }
            KeyEvent.KEYCODE_BUTTON_R2 -> { rtKey = down; publish(); seen(e.device); return true }
            KeyEvent.KEYCODE_BUTTON_MODE -> { if (down && e.repeatCount == 0) onMenu(); return true }
            else -> return false
        }
        // D-pad que chega como tecla só conta se vier do controle (não do teclado/setas do sistema)
        if (!isPad(e.source) && bit in DPAD_BITS) return false
        buttons = if (down) buttons or bit else buttons and bit.inv()
        seen(e.device)
        publish()
        return true
    }

    fun onMotion(e: MotionEvent): Boolean {
        if (!isPad(e.source) || e.action != MotionEvent.ACTION_MOVE) return false
        val dev = e.device
        lx = axis(e, dev, MotionEvent.AXIS_X)
        ly = axis(e, dev, MotionEvent.AXIS_Y)
        // Analógico direito: a maioria usa Z/RZ; alguns controles usam RX/RY.
        if (dev?.getMotionRange(MotionEvent.AXIS_Z) != null && dev.getMotionRange(MotionEvent.AXIS_RZ) != null) {
            rx = axis(e, dev, MotionEvent.AXIS_Z)
            ry = axis(e, dev, MotionEvent.AXIS_RZ)
        } else {
            rx = axis(e, dev, MotionEvent.AXIS_RX)
            ry = axis(e, dev, MotionEvent.AXIS_RY)
        }
        // Gatilhos: LTRIGGER/RTRIGGER ou BRAKE/GAS (depende do controle).
        lt = max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE)).coerceIn(0f, 1f)
        rt = max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS)).coerceIn(0f, 1f)
        // D-pad que chega como eixo (HAT)
        val hx = e.getAxisValue(MotionEvent.AXIS_HAT_X)
        val hy = e.getAxisValue(MotionEvent.AXIS_HAT_Y)
        hatBits = (if (hx < -0.5f) GamepadState.DPAD_LEFT else 0) or (if (hx > 0.5f) GamepadState.DPAD_RIGHT else 0) or
            (if (hy < -0.5f) GamepadState.DPAD_UP else 0) or (if (hy > 0.5f) GamepadState.DPAD_DOWN else 0)
        seen(dev)
        publish()
        return true
    }

    /** Soltar tudo (ex.: controle desconectou, ou a tela perdeu o foco). */
    fun reset() {
        buttons = 0; hatBits = 0; lt = 0f; rt = 0f; ltKey = false; rtKey = false
        lx = 0f; ly = 0f; rx = 0f; ry = 0f
        publish()
    }

    /** Eixo com zona morta (a "folga" que o próprio controle informa, ou 8%). */
    private fun axis(e: MotionEvent, dev: InputDevice?, a: Int): Float {
        val v = e.getAxisValue(a)
        val flat = max(dev?.getMotionRange(a, e.source)?.flat ?: 0f, 0.08f)
        return if (abs(v) <= flat) 0f else v.coerceIn(-1f, 1f)
    }

    private fun publish() {
        val st = GamepadState(
            buttons = buttons or hatBits,
            leftTrigger = if (ltKey) 255 else (lt * 255).toInt(),
            rightTrigger = if (rtKey) 255 else (rt * 255).toInt(),
            lx = (lx * 32767).toInt(), ly = (-ly * 32767).toInt(),   // Android: baixo = positivo; Xbox: cima
            rx = (rx * 32767).toInt(), ry = (-ry * 32767).toInt(),
        )
        if (st != last) {
            last = st
            onChange(st)
        }
    }

    companion object {
        private val DPAD_BITS = setOf(GamepadState.DPAD_UP, GamepadState.DPAD_DOWN, GamepadState.DPAD_LEFT, GamepadState.DPAD_RIGHT)

        /** Há algum controle ligado no celular agora? */
        fun connectedName(): String? {
            for (id in InputDevice.getDeviceIds()) {
                val d = InputDevice.getDevice(id) ?: continue
                val s = d.sources
                if (!d.isVirtual && ((s and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                        (s and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)) return d.name
            }
            return null
        }
    }
}
