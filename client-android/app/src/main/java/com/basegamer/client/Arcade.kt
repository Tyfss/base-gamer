package com.basegamer.client

import android.app.Activity
import android.app.Dialog
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.text.InputType
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.view.animation.AlphaAnimation
import android.view.animation.Animation
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

/**
 * Visual "Arcade" (fliperama) do Base Gamer: cores fortes, fonte de pixel e caixas retas.
 *  - Press Start 2P (títulos, menus, botões) e VT323 (textos longos) — fontes livres (SIL OFL, ver LICENCA-FONTES-OFL.txt).
 */
object Arcade {
    /** Abre o "compartilhar" do Android com um texto (ex.: WhatsApp). */
    fun shareText(c: Context, text: String) {
        val send = android.content.Intent(android.content.Intent.ACTION_SEND).apply {
            type = "text/plain"
            putExtra(android.content.Intent.EXTRA_TEXT, text)
        }
        try { c.startActivity(android.content.Intent.createChooser(send, "Compartilhar resumo")) } catch (_: Exception) {}
    }

    val BG = Color.rgb(0x14, 0x00, 0x2e)        // roxo bem escuro (fundo)
    val PANEL = Color.rgb(0x1d, 0x06, 0x40)     // caixas
    val GRID = Color.rgb(0x2a, 0x0a, 0x5e)      // linhas da grade
    val CYAN = Color.rgb(0x00, 0xe5, 0xff)      // seleção / destaque
    val PINK = Color.rgb(0xff, 0x4f, 0xd8)
    val YELLOW = Color.rgb(0xff, 0xd2, 0x3f)
    val GREEN = Color.rgb(0x7c, 0xff, 0x4f)
    val RED = Color.rgb(0xff, 0x55, 0x55)
    val WHITE = Color.WHITE
    val DIM = Color.rgb(0x9a, 0x8c, 0xc0)

    private var pixel: Typeface? = null
    private var text: Typeface? = null

    fun pixelFont(c: Context): Typeface =
        pixel ?: (try { c.resources.getFont(R.font.arcade) } catch (_: Exception) { Typeface.MONOSPACE }).also { pixel = it }

    fun textFont(c: Context): Typeface =
        text ?: (try { c.resources.getFont(R.font.arcade_text) } catch (_: Exception) { Typeface.MONOSPACE }).also { text = it }

    fun dp(c: Context, v: Float): Int = (v * c.resources.displayMetrics.density + 0.5f).toInt()

    /** Caixa reta com borda grossa (sem cantos arredondados: pixel). */
    fun box(c: Context, fill: Int = PANEL, stroke: Int = CYAN, strokeDp: Float = 3f) = GradientDrawable().apply {
        setColor(fill)
        setStroke(dp(c, strokeDp), stroke)
        cornerRadius = 0f
    }

    /** Texto com a fonte de pixel (títulos, itens de menu). */
    fun label(c: Context, s: String, color: Int = WHITE, sizeSp: Float = 11f) = TextView(c).apply {
        text = s
        setTextColor(color)
        textSize = sizeSp
        typeface = pixelFont(c)
        setLineSpacing(0f, 1.35f)
        includeFontPadding = false
    }

    /** Texto longo (VT323, maior e mais legível). */
    fun body(c: Context, s: String, color: Int = WHITE, sizeSp: Float = 20f) = TextView(c).apply {
        text = s
        setTextColor(color)
        textSize = sizeSp
        typeface = textFont(c)
        setLineSpacing(0f, 1.05f)
    }

    /** Pisca devagar (ex.: "TOQUE PARA JOGAR"). */
    fun blink(v: View) {
        v.startAnimation(AlphaAnimation(1f, 0.15f).apply {
            duration = 650
            repeatMode = Animation.REVERSE
            repeatCount = Animation.INFINITE
        })
    }

    /**
     * Item de menu: "  ITEM" que vira "> ITEM" em ciano enquanto o dedo está em cima.
     * [onClick] recebe o próprio TextView.
     */
    fun menuItem(c: Context, s: String, color: Int = WHITE, sizeSp: Float = 12f, onClick: () -> Unit): TextView {
        val tv = label(c, "  $s", color, sizeSp)
        val pad = dp(c, 10f)
        tv.setPadding(pad, pad, pad, pad)
        tv.isClickable = true
        // Navegável pelo controle (setas + A): o item focado fica com "> " em ciano, como no toque.
        tv.isFocusable = true
        tv.setOnFocusChangeListener { v, has ->
            val t = v as TextView
            val label = t.text.toString().removePrefix("> ").removePrefix("  ")
            t.text = if (has) "> $label" else "  $label"
            t.setTextColor(if (has) CYAN else color)
        }
        tv.setOnTouchListener { v, e ->
            when (e.actionMasked) {
                android.view.MotionEvent.ACTION_DOWN -> { (v as TextView).text = "> $s"; v.setTextColor(CYAN) }
                android.view.MotionEvent.ACTION_UP, android.view.MotionEvent.ACTION_CANCEL -> {
                    (v as TextView).text = "  $s"; v.setTextColor(color)
                }
            }
            false
        }
        tv.setOnClickListener {
            it.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
            onClick()
        }
        return tv
    }

    /** Botão retangular "pixel" (ex.: SALVAR). */
    fun button(c: Context, s: String, color: Int = CYAN, sizeSp: Float = 10f, onClick: () -> Unit) =
        label(c, s, color, sizeSp).apply {
            background = box(c, PANEL, color, 2f)
            val h = dp(c, 10f); val v = dp(c, 8f)
            setPadding(h, v, h, v)
            gravity = Gravity.CENTER
            isClickable = true
            setOnClickListener {
                it.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
                onClick()
            }
        }

    // ---------------- diálogos ----------------

    class Option(val label: String, val color: Int = WHITE, val action: () -> Unit)

    /**
     * Janela no estilo arcade: título amarelo, conteúdo opcional e uma lista de opções.
     * Escolher uma opção fecha a janela e executa a ação.
     */
    fun dialog(
        a: Activity,
        title: String,
        message: String? = null,
        content: View? = null,
        options: List<Option>,
        monospaceMessage: Boolean = false,
        onDismiss: (() -> Unit)? = null,
    ): Dialog {
        val d = Dialog(a)
        d.requestWindowFeature(Window.FEATURE_NO_TITLE)
        val col = LinearLayout(a).apply {
            orientation = LinearLayout.VERTICAL
            background = box(a)
            val p = dp(a, 16f)
            setPadding(p, p, p, dp(a, 8f))
        }
        col.addView(label(a, title, YELLOW, 13f).apply { setPadding(0, 0, 0, dp(a, 12f)) })
        if (message != null) {
            val m = body(a, message, WHITE, if (monospaceMessage) 15f else 20f)
            if (monospaceMessage) {
                m.setTextIsSelectable(true)
                m.setTextColor(GREEN)
            }
            col.addView(m)
        }
        if (content != null) col.addView(content)
        val opts = LinearLayout(a).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, dp(a, 8f), 0, 0)
        }
        for (o in options) {
            opts.addView(menuItem(a, o.label, o.color, 11f) {
                d.dismiss()
                o.action()
            })
        }
        col.addView(opts)
        val scroll = ScrollView(a).apply { addView(col) }
        d.setContentView(scroll)
        d.window?.let { w ->
            w.setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            // Resumo da sessão (texto em colunas): janela mais larga para não quebrar as linhas.
            val screenW = a.resources.displayMetrics.widthPixels
            val width = if (monospaceMessage) (screenW * 0.96f).toInt()
                else (screenW * 0.9f).toInt().coerceAtMost(dp(a, 520f))
            w.setLayout(width, ViewGroup.LayoutParams.WRAP_CONTENT)
            w.setDimAmount(0.75f)
        }
        d.setOnDismissListener { onDismiss?.invoke() }
        d.show()
        return d
    }

    /** Pergunta um texto (ex.: nome do layout). */
    fun askText(a: Activity, title: String, initial: String, ok: String, onOk: (String) -> Unit, onDismiss: (() -> Unit)? = null) {
        val input = EditText(a).apply {
            setText(initial)
            setSelection(initial.length)
            setTextColor(WHITE)
            setHintTextColor(DIM)
            hint = "NOME"
            typeface = pixelFont(a)
            textSize = 12f
            isSingleLine = true
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_CHARACTERS
            background = box(a, BG, PINK, 2f)
            val p = dp(a, 10f)
            setPadding(p, p, p, p)
        }
        dialog(a, title, content = input, options = listOf(
            Option(ok, GREEN) {
                val name = input.text.toString().trim().take(20)
                if (name.isNotEmpty()) onOk(name)
            },
            Option("CANCELAR", DIM) {},
        ), onDismiss = onDismiss)
        input.requestFocus()
    }
}

/** Fundo do fliperama: roxo escuro com a "grade" em perspectiva na parte de baixo. */
class ArcadeBackground(context: Context) : View(context) {
    private val line = Paint().apply { color = Arcade.GRID; strokeWidth = 2f }
    private val sun = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.argb(60, 0xff, 0x4f, 0xd8) }
    private val floor = Paint().apply { color = Arcade.BG }

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(Arcade.BG)
        val w = width.toFloat()
        val h = height.toFloat()
        val horizon = h * 0.72f
        canvas.drawCircle(w / 2, horizon, w * 0.28f, sun)
        canvas.drawRect(0f, horizon, w, h, floor)
        // linhas horizontais cada vez mais próximas do horizonte (no máximo 14; para quando ficam coladas)
        var y = h
        var step = h * 0.06f
        for (i in 0 until 14) {
            if (y <= horizon || step < 2f) break
            canvas.drawLine(0f, y, w, y, line)
            y -= step
            step *= 0.78f
        }
        canvas.drawLine(0f, horizon, w, horizon, line)
        // linhas que convergem para o centro do horizonte
        val n = 14
        for (i in -n..n) {
            val xb = w / 2 + i * (w / n)
            canvas.drawLine(w / 2 + i * (w / n) * 0.08f, horizon, xb, h, line)
        }
    }
}
