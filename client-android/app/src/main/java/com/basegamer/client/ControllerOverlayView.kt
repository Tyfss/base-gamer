package com.basegamer.client

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.Paint
import android.graphics.RectF
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min

/**
 * Controle de Xbox desenhado por cima do vídeo, no estilo Arcade (contornos finos e translúcidos).
 *  - Posição, tamanho, opacidade e visibilidade de cada peça vêm do [layout] (editável).
 *  - Analógicos podem ser "flutuantes" (nascem onde o dedo encosta) ou fixos.
 *  - Multitoque; nos botões A/B/X/Y dá para deslizar o dedo de um para outro.
 *  - [editMode]: os toques arrastam as peças em vez de apertar (usado pelo editor de layout).
 * Cada mudança de botão/analógico é avisada na hora por [onStateChanged].
 */
class ControllerOverlayView(context: Context) : View(context) {

    var onStateChanged: ((GamepadState) -> Unit)? = null
    var onMenuTap: (() -> Unit)? = null

    /** false = só o botão ⚙ aparece (para ver o jogo sem os controles na frente). */
    var controlsVisible = true
        set(value) { field = value; releaseAll(); invalidate() }

    // ---------------- edição ----------------

    /** Modo edição: arrastar peças, tocar para selecionar. Nenhum comando vai para o PC. */
    var editMode = false
        set(value) {
            field = value
            releaseAll()
            selectedId = null
            invalidate()
        }
    var selectedId: String? = null
        private set

    fun clearSelection() {
        selectedId = null
        invalidate()
    }
    /** Peça selecionada mudou (null = nenhuma). */
    var onSelectionChanged: ((String?) -> Unit)? = null
    /** Vai mudar algo no layout (o editor guarda uma cópia para o "desfazer"). */
    var onBeforeEdit: (() -> Unit)? = null
    /** Algo mudou no layout. */
    var onLayoutEdited: (() -> Unit)? = null

    private var layout: ControlLayout = ControlLayout.default()

    /** Troca o layout em uso (uma cópia: editar aqui não muda o salvo até "salvar"). */
    fun setLayout(l: ControlLayout) {
        layout = l.copy()
        releaseAll()
        relayout()
    }

    /** Cópia do layout como está agora (com as mudanças do editor). */
    fun currentLayout(): ControlLayout = layout.copy()

    /** Muda um ajuste da peça [id] (tamanho, opacidade, esconder, flutuante) e redesenha. */
    fun editItem(id: String, change: (ItemCfg) -> Unit) {
        val e = elements.firstOrNull { it.id == id } ?: return
        val c = layout.cfg(id)
        if (c.x < 0 || c.y < 0) { c.x = e.x / width; c.y = e.y / height }  // fixa a posição atual
        change(c)
        if (!e.canHide) c.hidden = false
        c.scale = c.scale.coerceIn(0.5f, 2.2f)
        c.alpha = c.alpha.coerceIn(0.15f, 1f)
        relayout()
        onLayoutEdited?.invoke()
    }

    fun itemCfg(id: String): ItemCfg {
        val e = elements.firstOrNull { it.id == id }
        val c = layout.peek(id)?.copy() ?: ItemCfg()
        if (e != null && e.kind == Kind.STICK && c.floating == null) c.floating = e.defaultFloating
        return c
    }

    fun nameOf(id: String): String = elements.firstOrNull { it.id == id }?.title ?: id
    fun canHide(id: String): Boolean = elements.firstOrNull { it.id == id }?.canHide ?: false
    fun isStick(id: String): Boolean = elements.firstOrNull { it.id == id }?.kind == Kind.STICK

    // ---------------- modelo das peças ----------------

    private enum class Kind { CIRCLE, RECT, DPAD, STICK }

    private class Element(
        val id: String,
        val title: String,       // nome no editor
        val label: String,       // texto desenhado
        val kind: Kind,
        val bit: Int = 0,        // bit XInput, ou TRIGGER_L / TRIGGER_R / MENU
        val color: Int = Color.WHITE,
        val face: Boolean = false,
        val canHide: Boolean = true,
        val defaultFloating: Boolean = false,
    ) {
        // padrão (calculado pelo tamanho da tela)
        var defX = 0f; var defY = 0f; var defW = 0f; var defH = 0f
        // atual (centro e tamanho)
        var x = 0f; var y = 0f; var w = 0f; var h = 0f
        var alpha = 1f
        var hidden = false
        var floating = false
        val rect = RectF()

        fun bounds(out: RectF) = out.set(x - w / 2, y - h / 2, x + w / 2, y + h / 2)
    }

    /** Uma seta do D-pad (o D-pad é uma peça só no editor, mas cada seta é um botão). */
    private class DpadArrow(val bit: Int, val label: String, val dx: Int, val dy: Int)

    private val dpadArrows = listOf(
        DpadArrow(GamepadState.DPAD_UP, "▲", 0, -1), DpadArrow(GamepadState.DPAD_DOWN, "▼", 0, 1),
        DpadArrow(GamepadState.DPAD_LEFT, "◀", -1, 0), DpadArrow(GamepadState.DPAD_RIGHT, "▶", 1, 0),
    )

    private val elements = listOf(
        Element("A", "BOTÃO A", "A", Kind.CIRCLE, GamepadState.A, Color.rgb(0x5d, 0xca, 0xa5), face = true),
        Element("B", "BOTÃO B", "B", Kind.CIRCLE, GamepadState.B, Color.rgb(0xff, 0x55, 0x55), face = true),
        Element("X", "BOTÃO X", "X", Kind.CIRCLE, GamepadState.X, Color.rgb(0x37, 0x9a, 0xff), face = true),
        Element("Y", "BOTÃO Y", "Y", Kind.CIRCLE, GamepadState.Y, Color.rgb(0xff, 0xd2, 0x3f), face = true),
        Element("DPAD", "D-PAD", "", Kind.DPAD),
        Element("LB", "LB", "LB", Kind.RECT, GamepadState.LB),
        Element("RB", "RB", "RB", Kind.RECT, GamepadState.RB),
        Element("LT", "LT", "LT", Kind.RECT, TRIGGER_L),
        Element("RT", "RT", "RT", Kind.RECT, TRIGGER_R),
        Element("BACK", "BACK", "⧉", Kind.CIRCLE, GamepadState.BACK),
        Element("START", "START", "☰", Kind.CIRCLE, GamepadState.START),
        Element("L3", "L3 (APERTAR ANALÓGICO ESQ.)", "L3", Kind.CIRCLE, GamepadState.LEFT_THUMB),
        Element("R3", "R3 (APERTAR ANALÓGICO DIR.)", "R3", Kind.CIRCLE, GamepadState.RIGHT_THUMB),
        Element("MENU", "MENU ⚙", "⚙", Kind.CIRCLE, MENU, Color.rgb(0x7c, 0xff, 0x4f), canHide = false),
        Element("LSTICK", "ANALÓGICO ESQUERDO", "", Kind.STICK, defaultFloating = true),
        Element("RSTICK", "ANALÓGICO DIREITO", "", Kind.STICK, defaultFloating = false),
    )
    private val byId = elements.associateBy { it.id }

    /** Estado de cada analógico. */
    private class StickState {
        var baseX = 0f; var baseY = 0f   // centro atual (muda quando flutuante)
        var knobX = 0f; var knobY = 0f
        var valueX = 0f; var valueY = 0f // -1..1 (Y: cima = positivo)
    }
    private val stickState = mapOf("LSTICK" to StickState(), "RSTICK" to StickState())

    /** O que cada dedo (pointer id) está segurando: Element (botão/analógico) ou DpadArrow. */
    private val pointers = HashMap<Int, Any>()
    private var lastState = GamepadState()

    // ---------------- layout ----------------

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) = relayout()

    private fun def(id: String, x: Float, y: Float, w: Float, h: Float = w) {
        byId[id]?.apply { defX = x; defY = y; defW = w; defH = h }
    }

    /** Posições padrão (as mesmas da versão anterior) + ajustes do layout. */
    private fun relayout() {
        if (width == 0 || height == 0) return
        val W = width.toFloat()
        val H = height.toFloat()

        // A/B/X/Y em losango, embaixo à direita
        val fx = W - 0.24f * H; val fy = 0.66f * H; val fs = 0.135f * H; val fd = 0.136f * H
        def("A", fx, fy + fs, fd); def("B", fx + fs, fy, fd)
        def("X", fx - fs, fy, fd); def("Y", fx, fy - fs, fd)
        // D-pad em cruz (peça única de 0.31 H)
        def("DPAD", 0.84f * H, 0.84f * H, 0.31f * H)
        // Ombros e gatilhos nos cantos de cima
        val bw = 0.26f * H; val bh = 0.11f * H
        def("LT", 0.03f * H + bw / 2, 0.08f * H + bh / 2, bw, bh); def("LB", 0.03f * H + bw / 2, 0.22f * H + bh / 2, bw, bh)
        def("RT", W - 0.03f * H - bw / 2, 0.08f * H + bh / 2, bw, bh); def("RB", W - 0.03f * H - bw / 2, 0.22f * H + bh / 2, bw, bh)
        // Back e Start ao lado do LB/RB; L3/R3 pequenos, perto dos analógicos (escondidos no layout padrão)
        def("BACK", 0.37f * H, 0.275f * H, 0.09f * H)
        def("START", W - 0.37f * H, 0.275f * H, 0.09f * H)
        def("L3", 0.50f * H, 0.47f * H, 0.085f * H)
        def("R3", W - 0.86f * H, 0.56f * H, 0.085f * H)
        def("MENU", W / 2, H - 0.07f * H, 0.09f * H)
        // Analógicos
        def("LSTICK", 0.25f * H, 0.66f * H, 0.30f * H)
        def("RSTICK", W - 0.66f * H, 0.80f * H, 0.22f * H)

        for (e in elements) {
            val c = layout.peek(e.id)
            val s = c?.scale ?: 1f
            e.x = if (c != null && c.x >= 0) c.x * W else e.defX
            e.y = if (c != null && c.y >= 0) c.y * H else e.defY
            e.w = e.defW * s
            e.h = e.defH * s
            e.alpha = c?.alpha ?: 1f
            e.hidden = c?.hidden ?: false
            if (!e.canHide) e.hidden = false
            e.floating = c?.floating ?: e.defaultFloating
            e.bounds(e.rect)
        }
        for ((id, st) in stickState) resetStick(byId.getValue(id), st)
        textPaint.textSize = 0.045f * H
        invalidate()
    }

    private fun visible(e: Element): Boolean = when {
        e.id == "MENU" -> true
        !controlsVisible -> false
        else -> !e.hidden
    }

    private fun releaseAll() {
        pointers.clear()
        for ((id, st) in stickState) byId[id]?.let { resetStick(it, st) }
        publish()
    }

    private fun resetStick(e: Element, st: StickState) {
        st.baseX = e.x; st.baseY = e.y; st.knobX = e.x; st.knobY = e.y; st.valueX = 0f; st.valueY = 0f
    }

    // ---------------- toque ----------------

    private var dragId: String? = null
    private var dragDx = 0f
    private var dragDy = 0f
    private var dragStartX = 0f
    private var dragStartY = 0f
    private var dragMoved = false

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (editMode) return onEditTouch(e)
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                // Entrega os movimentos na hora, sem esperar o próximo quadro da tela (menos atraso).
                if (e.actionMasked == MotionEvent.ACTION_DOWN) requestUnbufferedDispatch(e)
                val i = e.actionIndex
                pointerDown(e.getPointerId(i), e.getX(i), e.getY(i))
            }
            MotionEvent.ACTION_MOVE -> {
                for (i in 0 until e.pointerCount) pointerMove(e.getPointerId(i), e.getX(i), e.getY(i))
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> pointerUp(e.getPointerId(e.actionIndex))
            MotionEvent.ACTION_CANCEL -> pointers.keys.toList().forEach { pointerUp(it, cancelled = true) }
        }
        publish()
        invalidate()
        return true
    }

    private fun arrowCenter(d: Element, a: DpadArrow, out: FloatArray) {
        val ds = d.w * 0.3226f
        out[0] = d.x + a.dx * ds
        out[1] = d.y + a.dy * ds
    }
    private val tmp = FloatArray(2)

    private fun hitButton(e: Element, x: Float, y: Float, slack: Float): Boolean = when (e.kind) {
        Kind.CIRCLE -> hypot(x - e.x, y - e.y) <= e.w / 2 * slack
        Kind.RECT -> {
            val m = (slack - 1f) * e.h
            x >= e.rect.left - m && x <= e.rect.right + m && y >= e.rect.top - m && y <= e.rect.bottom + m
        }
        else -> false
    }

    private fun hitArrow(d: Element, x: Float, y: Float): DpadArrow? {
        val r = d.w * 0.1774f * 1.4f
        for (a in dpadArrows) {
            arrowCenter(d, a, tmp)
            if (hypot(x - tmp[0], y - tmp[1]) <= r) return a
        }
        return null
    }

    private fun stickZoneHit(e: Element, x: Float, y: Float): Boolean {
        if (!e.floating) return hypot(x - e.x, y - e.y) <= e.w / 2 * 1.6f
        // Flutuante: a metade da tela onde o analógico está, abaixo dos ombros.
        val leftSide = e.x < width / 2f
        val inHalf = if (leftSide) x < width * 0.45f else x > width * 0.55f
        return inHalf && y > height * 0.33f
    }

    private fun pointerDown(id: Int, x: Float, y: Float) {
        // 1º botões (têm prioridade), depois D-pad, depois analógicos
        val btn = elements.firstOrNull {
            (it.kind == Kind.CIRCLE || it.kind == Kind.RECT) && visible(it) && hitButton(it, x, y, 1.15f)
        }
        if (btn != null) {
            pointers[id] = btn
            performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
            return
        }
        if (!controlsVisible) return
        val dpad = byId.getValue("DPAD")
        if (visible(dpad)) {
            val a = hitArrow(dpad, x, y)
            if (a != null) {
                pointers[id] = a
                performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
                return
            }
        }
        for (sid in listOf("RSTICK", "LSTICK")) {
            val e = byId.getValue(sid)
            if (!visible(e) || pointers.containsValue(e) || !stickZoneHit(e, x, y)) continue
            val st = stickState.getValue(sid)
            if (e.floating) {
                // o centro nasce embaixo do dedo, mas sem sair da tela
                val r = e.w / 2
                st.baseX = x.coerceIn(r, width - r)
                st.baseY = y.coerceIn(r, height - r)
            }
            pointers[id] = e
            moveStick(e, st, x, y)
            return
        }
    }

    private fun pointerMove(id: Int, x: Float, y: Float) {
        when (val target = pointers[id]) {
            is Element -> when {
                target.kind == Kind.STICK -> moveStick(target, stickState.getValue(target.id), x, y)
                target.face -> {
                    // deslizar entre A/B/X/Y
                    val other = elements.firstOrNull { it.face && it !== target && visible(it) && hitButton(it, x, y, 1.0f) }
                    if (other != null) {
                        pointers[id] = other
                        performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
                    }
                }
            }
            is DpadArrow -> {
                // deslizar entre as setas do D-pad
                val other = hitArrow(byId.getValue("DPAD"), x, y)
                if (other != null && other !== target) pointers[id] = other
            }
        }
    }

    private fun pointerUp(id: Int, cancelled: Boolean = false) {
        val target = pointers.remove(id)
        if (target is Element && target.kind == Kind.STICK) resetStick(target, stickState.getValue(target.id))
        if (!cancelled && target is Element && target.bit == MENU) onMenuTap?.invoke()
    }

    private fun moveStick(e: Element, s: StickState, x: Float, y: Float) {
        val radius = e.w / 2
        var dx = x - s.baseX
        var dy = y - s.baseY
        val dist = hypot(dx, dy)
        if (dist > radius) { dx *= radius / dist; dy *= radius / dist }
        s.knobX = s.baseX + dx
        s.knobY = s.baseY + dy
        // zona morta de 10% e reescala para usar o curso inteiro
        val mag = min(dist / radius, 1f)
        if (mag < DEADZONE) { s.valueX = 0f; s.valueY = 0f; return }
        val scaled = (mag - DEADZONE) / (1f - DEADZONE)
        val len = hypot(dx, dy)
        s.valueX = dx / len * scaled
        s.valueY = -dy / len * scaled
    }

    private fun publish() {
        var bits = 0
        var lt = 0
        var rt = 0
        if (!editMode) {
            for (t in pointers.values) {
                when (t) {
                    is DpadArrow -> bits = bits or t.bit
                    is Element -> when (t.bit) {
                        TRIGGER_L -> lt = 255
                        TRIGGER_R -> rt = 255
                        MENU, 0 -> {}
                        else -> bits = bits or t.bit
                    }
                }
            }
        }
        val l = stickState.getValue("LSTICK")
        val r = stickState.getValue("RSTICK")
        val st = GamepadState(
            buttons = bits, leftTrigger = lt, rightTrigger = rt,
            lx = axis(l.valueX), ly = axis(l.valueY),
            rx = axis(r.valueX), ry = axis(r.valueY),
        )
        if (st != lastState) {
            lastState = st
            onStateChanged?.invoke(st)
        }
    }

    private fun axis(v: Float): Int = (v.coerceIn(-1f, 1f) * 32767f).toInt()

    // ---------------- toque no modo edição ----------------

    private fun onEditTouch(ev: MotionEvent): Boolean {
        val x = ev.x
        val y = ev.y
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                // A peça menor por cima ganha (ex.: um botão em cima da área do analógico).
                val hit = elements.filter { it.rect.contains(x, y) || hypot(x - it.x, y - it.y) < it.w / 2 }
                    .minByOrNull { it.w * it.h }
                selectedId = hit?.id
                onSelectionChanged?.invoke(selectedId)
                dragId = hit?.id
                dragDx = (hit?.x ?: 0f) - x
                dragDy = (hit?.y ?: 0f) - y
                dragStartX = x; dragStartY = y
                dragMoved = false
                if (hit != null) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
            }
            MotionEvent.ACTION_MOVE -> {
                val id = dragId ?: return true
                val e = byId.getValue(id)
                if (!dragMoved) {
                    if (abs(x - dragStartX) < SLOP && abs(y - dragStartY) < SLOP) return true
                    dragMoved = true
                    onBeforeEdit?.invoke()
                }
                val nx = (x + dragDx).coerceIn(e.w / 2, width - e.w / 2)
                val ny = (y + dragDy).coerceIn(e.h / 2, height - e.h / 2)
                val c = layout.cfg(id)
                c.x = nx / width
                c.y = ny / height
                relayout()
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                if (dragMoved) onLayoutEdited?.invoke()
                dragId = null
            }
        }
        invalidate()
        return true
    }

    // ---------------- desenho ----------------

    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val strokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 2f * resources.displayMetrics.density
    }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        textAlign = Paint.Align.CENTER
        typeface = Arcade.pixelFont(context)
    }
    private val selPaint = Paint().apply {
        style = Paint.Style.STROKE
        color = Arcade.CYAN
        strokeWidth = 3f * resources.displayMetrics.density
    }
    private val dashPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        color = Color.argb(140, 255, 255, 255)
        strokeWidth = 2f * resources.displayMetrics.density
        pathEffect = DashPathEffect(floatArrayOf(12f, 10f), 0f)
    }
    private val gridPaint = Paint().apply { color = Color.argb(40, 0, 229, 255); strokeWidth = 1f }

    override fun onDraw(canvas: Canvas) {
        val held = pointers.values.toSet()
        if (editMode && height > 48) {
            // grade de fundo para ajudar a alinhar
            val step = height / 12f
            var gx = 0f
            while (gx < width) { canvas.drawLine(gx, 0f, gx, height.toFloat(), gridPaint); gx += step }
            var gy = 0f
            while (gy < height) { canvas.drawLine(0f, gy, width.toFloat(), gy, gridPaint); gy += step }
        }
        for (e in elements) {
            val show = visible(e)
            if (!show && !editMode) continue
            val ghost = editMode && e.hidden
            val a = if (ghost) 0.25f else e.alpha
            when (e.kind) {
                Kind.CIRCLE -> drawCircleButton(canvas, e.x, e.y, e.w / 2, e.label, e.color, e in held, a)
                Kind.RECT -> drawRectButton(canvas, e, e in held, a)
                Kind.DPAD -> for (arrow in dpadArrows) {
                    arrowCenter(e, arrow, tmp)
                    drawCircleButton(canvas, tmp[0], tmp[1], e.w * 0.1774f, arrow.label, Color.WHITE, arrow in held, a)
                }
                Kind.STICK -> {
                    val st = stickState.getValue(e.id)
                    val active = e in held
                    val r = e.w / 2
                    fillPaint.color = withAlpha(Color.BLACK, (50 * a).toInt())
                    strokePaint.color = withAlpha(Color.WHITE, ((if (active) 200 else 110) * a).toInt())
                    canvas.drawCircle(st.baseX, st.baseY, r, fillPaint)
                    canvas.drawCircle(st.baseX, st.baseY, r, strokePaint)
                    fillPaint.color = withAlpha(Color.WHITE, ((if (active) 170 else 80) * a).toInt())
                    canvas.drawCircle(st.knobX, st.knobY, r * 0.42f, fillPaint)
                    if (editMode && e.floating) {
                        textPaint.color = withAlpha(Arcade.CYAN, 200)
                        val ts = textPaint.textSize
                        textPaint.textSize = ts * 0.55f
                        canvas.drawText("FLUTUANTE", e.x, e.y + r + textPaint.textSize * 1.6f, textPaint)
                        textPaint.textSize = ts
                    }
                }
            }
            if (ghost) {
                e.bounds(e.rect)
                canvas.drawRect(e.rect, dashPaint)
            }
        }
        if (editMode) {
            selectedId?.let { id ->
                val e = byId.getValue(id)
                val pad = 6f * resources.displayMetrics.density
                canvas.drawRect(e.x - e.w / 2 - pad, e.y - e.h / 2 - pad, e.x + e.w / 2 + pad, e.y + e.h / 2 + pad, selPaint)
            }
        }
    }

    private fun drawCircleButton(c: Canvas, x: Float, y: Float, r: Float, label: String, color: Int, pressed: Boolean, a: Float) {
        fillPaint.color = withAlpha(if (pressed) color else Color.BLACK, ((if (pressed) 140 else 55) * a).toInt())
        strokePaint.color = withAlpha(color, ((if (pressed) 240 else 150) * a).toInt())
        textPaint.color = withAlpha(color, ((if (pressed) 255 else 190) * a).toInt())
        c.drawCircle(x, y, r, fillPaint)
        c.drawCircle(x, y, r, strokePaint)
        val ts = textPaint.textSize
        textPaint.textSize = min(ts, r * 0.9f)
        c.drawText(label, x, y - (textPaint.descent() + textPaint.ascent()) / 2, textPaint)
        textPaint.textSize = ts
    }

    private fun drawRectButton(c: Canvas, e: Element, pressed: Boolean, a: Float) {
        val color = e.color
        fillPaint.color = withAlpha(if (pressed) color else Color.BLACK, ((if (pressed) 140 else 55) * a).toInt())
        strokePaint.color = withAlpha(color, ((if (pressed) 240 else 150) * a).toInt())
        textPaint.color = withAlpha(color, ((if (pressed) 255 else 190) * a).toInt())
        val rr = e.rect.height() / 2
        c.drawRoundRect(e.rect, rr, rr, fillPaint)
        c.drawRoundRect(e.rect, rr, rr, strokePaint)
        val ts = textPaint.textSize
        textPaint.textSize = min(ts, e.rect.height() * 0.45f)
        c.drawText(e.label, e.rect.centerX(), e.rect.centerY() - (textPaint.descent() + textPaint.ascent()) / 2, textPaint)
        textPaint.textSize = ts
    }

    private fun withAlpha(color: Int, alpha: Int) =
        Color.argb(max(0, min(255, alpha)), Color.red(color), Color.green(color), Color.blue(color))

    companion object {
        private const val TRIGGER_L = 1 shl 16
        private const val TRIGGER_R = 1 shl 17
        private const val MENU = 1 shl 18
        private const val DEADZONE = 0.10f
        private const val SLOP = 12f

        /** Ordem das peças na lista do editor. */
        val EDITABLE_IDS = listOf("LSTICK", "RSTICK", "A", "B", "X", "Y", "DPAD", "LB", "RB", "LT", "RT",
            "BACK", "START", "L3", "R3", "MENU")
    }
}
