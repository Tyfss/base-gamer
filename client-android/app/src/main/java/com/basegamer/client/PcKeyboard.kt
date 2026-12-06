package com.basegamer.client

import android.content.Context
import android.text.InputType
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.TextView

/**
 * Teclado do PC pelo celular: o teclado do Android digita no PC, e uma barra no topo tem as teclas que ele
 * não tem (Esc, Tab, Ctrl, Alt, Win, setas, F1–F12...).
 * Ctrl/Alt/Shift/Win ficam presos até a próxima tecla (ex.: CTRL e depois C = Ctrl+C) ou até tocar de novo.
 */
class PcKeyboard(private val context: Context, private val root: FrameLayout, private val send: (Int, Int) -> Unit) {

    var onClosed: (() -> Unit)? = null
    var isOpen = false
        private set

    // ---------- captura do teclado do Android ----------
    private val capture = object : View(context) {
        init {
            isFocusable = true
            isFocusableInTouchMode = true
        }

        override fun onCheckIsTextEditor() = true

        override fun onCreateInputConnection(out: EditorInfo): InputConnection {
            // "Senha visível" desliga as sugestões e a correção automática: cada tecla vai na hora.
            out.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD or
                InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            out.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_NO_FULLSCREEN or
                EditorInfo.IME_ACTION_NONE or EditorInfo.IME_FLAG_NO_ENTER_ACTION
            return Connection(this)
        }
    }

    private inner class Connection(v: View) : BaseInputConnection(v, false) {
        private var composing = ""

        override fun commitText(text: CharSequence, newCursorPosition: Int): Boolean {
            replaceComposing(text.toString())
            composing = ""
            return true
        }

        override fun setComposingText(text: CharSequence, newCursorPosition: Int): Boolean {
            replaceComposing(text.toString())
            composing = text.toString()
            return true
        }

        override fun finishComposingText(): Boolean {
            composing = ""
            return true
        }

        override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
            repeat(beforeLength.coerceAtMost(64)) { tapKey(VK_BACK) }
            repeat(afterLength.coerceAtMost(64)) { tapKey(VK_DELETE) }
            return true
        }

        override fun performEditorAction(actionCode: Int): Boolean {
            tapKey(VK_RETURN)
            return true
        }

        override fun sendKeyEvent(event: KeyEvent): Boolean {
            if (event.action != KeyEvent.ACTION_DOWN) return true
            when (event.keyCode) {
                KeyEvent.KEYCODE_DEL -> tapKey(VK_BACK)
                KeyEvent.KEYCODE_FORWARD_DEL -> tapKey(VK_DELETE)
                KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> tapKey(VK_RETURN)
                KeyEvent.KEYCODE_TAB -> tapKey(VK_TAB)
                KeyEvent.KEYCODE_ESCAPE -> tapKey(VK_ESCAPE)
                KeyEvent.KEYCODE_DPAD_LEFT -> tapKey(VK_LEFT)
                KeyEvent.KEYCODE_DPAD_RIGHT -> tapKey(VK_RIGHT)
                KeyEvent.KEYCODE_DPAD_UP -> tapKey(VK_UP)
                KeyEvent.KEYCODE_DPAD_DOWN -> tapKey(VK_DOWN)
                else -> {
                    val c = event.unicodeChar
                    if (c != 0) typeText(String(Character.toChars(c)))
                }
            }
            return true
        }

        /** O teclado trocou a palavra em edição: apaga o que mudou e digita o novo. */
        private fun replaceComposing(new: String) {
            val old = composing
            var same = 0
            while (same < old.length && same < new.length && old[same] == new[same]) same++
            repeat(old.length - same) { tapKey(VK_BACK) }
            typeText(new.substring(same))
        }
    }

    private fun typeText(s: String) {
        for (ch in s) {
            if (ch == '\n') tapKey(VK_RETURN) else send(2, ch.code)
        }
        if (s.isNotEmpty()) releaseOneShots()
    }

    private fun tapKey(vk: Int) {
        send(3, vk)
        releaseOneShots()
    }

    // ---------- barra de teclas especiais ----------
    private class Mod(val vk: Int, val label: String) { var on = false; var view: TextView? = null }
    private val mods = listOf(Mod(VK_LCONTROL, "CTRL"), Mod(VK_LMENU, "ALT"), Mod(VK_LSHIFT, "SHIFT"), Mod(VK_LWIN, "WIN"))

    private fun releaseOneShots() {
        for (m in mods) if (m.on) setMod(m, false)
    }

    private fun setMod(m: Mod, on: Boolean) {
        if (m.on == on) return
        m.on = on
        send(if (on) 0 else 1, m.vk)
        m.view?.let { styleKey(it, if (on) Arcade.YELLOW else Arcade.CYAN, on) }
    }

    private fun styleKey(tv: TextView, color: Int, filled: Boolean) {
        tv.setTextColor(if (filled) Arcade.BG else color)
        tv.background = Arcade.box(context, if (filled) color else Arcade.PANEL, color, 2f)
    }

    private val bar: View by lazy {
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(Arcade.dp(context, 6f), Arcade.dp(context, 4f), Arcade.dp(context, 6f), Arcade.dp(context, 4f))
        }
        fun key(label: String, color: Int = Arcade.CYAN, onTap: (TextView) -> Unit): TextView {
            val tv = TextView(context).apply {
                text = label
                typeface = Arcade.pixelFont(context)
                textSize = 9f
                gravity = Gravity.CENTER
                minWidth = Arcade.dp(context, 44f)
                setPadding(Arcade.dp(context, 8f), 0, Arcade.dp(context, 8f), 0)
            }
            styleKey(tv, color, false)
            tv.setOnClickListener { v ->
                v.performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY)
                onTap(tv)
            }
            row.addView(tv, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, Arcade.dp(context, 36f)).apply {
                marginEnd = Arcade.dp(context, 5f)
            })
            return tv
        }
        key("✕", Arcade.RED) { close() }
        key("ESC") { tapKey(VK_ESCAPE) }
        key("TAB") { tapKey(VK_TAB) }
        for (m in mods) m.view = key(m.label) { setMod(m, !m.on) }
        key("←") { tapKey(VK_LEFT) }
        key("↑") { tapKey(VK_UP) }
        key("↓") { tapKey(VK_DOWN) }
        key("→") { tapKey(VK_RIGHT) }
        key("ENTER", Arcade.GREEN) { tapKey(VK_RETURN) }
        key("⌫") { tapKey(VK_BACK) }
        key("DEL") { tapKey(VK_DELETE) }
        key("HOME") { tapKey(VK_HOME) }
        key("END") { tapKey(VK_END) }
        key("PGUP") { tapKey(VK_PRIOR) }
        key("PGDN") { tapKey(VK_NEXT) }
        for (i in 1..12) key("F$i", Arcade.PINK) { tapKey(VK_F1 + i - 1) }
        key("PRTSC") { tapKey(VK_SNAPSHOT) }
        HorizontalScrollView(context).apply {
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(android.graphics.Color.argb(200, 0x14, 0x00, 0x2e))
            addView(row)
            visibility = View.GONE
        }
    }

    private var attached = false
    private fun attach() {
        if (attached) return
        attached = true
        root.addView(capture, FrameLayout.LayoutParams(1, 1))
        root.addView(bar, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP))
    }

    private val imm get() = context.getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager

    fun open() {
        attach()
        isOpen = true
        bar.visibility = View.VISIBLE
        bar.bringToFront()
        capture.requestFocus()
        capture.post { imm.showSoftInput(capture, InputMethodManager.SHOW_FORCED) }
    }

    fun close() {
        if (!isOpen) return
        isOpen = false
        releaseOneShots()
        bar.visibility = View.GONE
        imm.hideSoftInputFromWindow(capture.windowToken, 0)
        capture.clearFocus()
        onClosed?.invoke()
    }

    fun toggle() = if (isOpen) close() else open()

    /** O teclado do Android foi fechado por fora (botão voltar): a barra some junto. */
    fun imeHidden() {
        if (isOpen) close()
    }

    companion object {
        const val VK_BACK = 0x08
        const val VK_TAB = 0x09
        const val VK_RETURN = 0x0D
        const val VK_ESCAPE = 0x1B
        const val VK_PRIOR = 0x21
        const val VK_NEXT = 0x22
        const val VK_END = 0x23
        const val VK_HOME = 0x24
        const val VK_LEFT = 0x25
        const val VK_UP = 0x26
        const val VK_RIGHT = 0x27
        const val VK_DOWN = 0x28
        const val VK_SNAPSHOT = 0x2C
        const val VK_DELETE = 0x2E
        const val VK_LWIN = 0x5B
        const val VK_F1 = 0x70
        const val VK_LSHIFT = 0xA0
        const val VK_LCONTROL = 0xA2
        const val VK_LMENU = 0xA4
    }
}
