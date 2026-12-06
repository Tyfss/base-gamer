package com.basegamer.client

/** Estado completo do controle (layout Xbox), igual ao que o PC entrega ao jogo. */
data class GamepadState(
    val buttons: Int = 0,      // bits do XInput (abaixo)
    val leftTrigger: Int = 0,  // 0..255
    val rightTrigger: Int = 0, // 0..255
    val lx: Int = 0,           // -32768..32767 (direita = positivo)
    val ly: Int = 0,           // (cima = positivo)
    val rx: Int = 0,
    val ry: Int = 0,
) {
    val isNeutral: Boolean
        get() = buttons == 0 && leftTrigger == 0 && rightTrigger == 0 && lx == 0 && ly == 0 && rx == 0 && ry == 0

    companion object {
        const val DPAD_UP = 0x0001
        const val DPAD_DOWN = 0x0002
        const val DPAD_LEFT = 0x0004
        const val DPAD_RIGHT = 0x0008
        const val START = 0x0010
        const val BACK = 0x0020
        const val LEFT_THUMB = 0x0040
        const val RIGHT_THUMB = 0x0080
        const val LB = 0x0100
        const val RB = 0x0200
        const val A = 0x1000
        const val B = 0x2000
        const val X = 0x4000
        const val Y = 0x8000
    }
}
