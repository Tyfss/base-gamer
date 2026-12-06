package com.basegamer.client

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.min

/**
 * Modo mouse: a tela do celular vira um touchpad (ou toque direto) e mostra o cursor do PC.
 *
 * TOUCHPAD (como o de um notebook):
 *  - 1 dedo arrasta = move o cursor (mais rápido quanto mais rápido o dedo);
 *  - toque = clique; dois toques e segura = arrastar (botão esquerdo preso);
 *  - toque com 2 dedos = clique direito; 2 dedos arrastando = rolar a página.
 * TOQUE DIRETO: o cursor vai onde o dedo toca. Toque = clique; arrastar = arrastar; segurar = clique direito.
 *
 * Barra de baixo: ⚙ menu · ESQ e DIR (seguram o botão, dá para usar junto com o outro dedo) · ⌨ teclado · modo.
 *
 * O cursor é desenhado aqui (a imagem do PC não traz o cursor). Com o cursor visível no PC, o celular calcula
 * a posição e manda a posição exata (o cursor responde na hora, sem esperar o vídeo). Com o cursor escondido
 * (jogo controlando o mouse, ex.: câmera), manda movimento relativo, que é o que os jogos leem.
 */
class MouseOverlayView(context: Context) : View(context) {

    /** Envia ao PC: botões, dx, dy, roda, roda horizontal, absoluto?, x, y. */
    var onMouse: ((Int, Int, Int, Int, Int, Boolean, Int, Int) -> Unit)? = null
    var onMenu: (() -> Unit)? = null
    var onKeyboard: (() -> Unit)? = null
    var onModeChanged: ((Boolean) -> Unit)? = null

    /** true = toque direto; false = touchpad. */
    var direct = false
        set(v) { field = v; invalidate() }
    /** Velocidade do cursor no touchpad (1 = normal). */
    var sensitivity = 1f
    var keyboardOpen = false
        set(v) { field = v; invalidate() }

    // Onde a imagem do PC está na tela (muda com ESTICAR/ZOOM/FAIXAS) e o tamanho dela no PC.
    private val video = RectF()
    private var pcW = 1920
    private var pcH = 1080

    fun setVideoRect(left: Float, top: Float, right: Float, bottom: Float, w: Int, h: Int) {
        video.set(left, top, right, bottom)
        if (w >= 320 && h >= 200) { pcW = w; pcH = h }
        invalidate()
    }

    // ---------------- cursor do PC ----------------
    private class CursorImg(val bmp: Bitmap, val hx: Int, val hy: Int)
    private val shapes = HashMap<Long, CursorImg>()
    @Volatile private var pcVisible = false
    @Volatile private var pcShape = 0L
    @Volatile private var pcX = 0.5f
    @Volatile private var pcY = 0.5f
    /** Posição mostrada (0..1). Enquanto o dedo mexe, quem manda é o celular; parado, segue o PC. */
    private var curX = 0.5f
    private var curY = 0.5f
    private var ownUntilMs = 0L

    /** Chamado pela thread de rede. */
    fun pcCursor(visible: Boolean, shape: Long, x: Int, y: Int) {
        pcVisible = visible
        pcShape = shape
        pcX = x / 65535f
        pcY = y / 65535f
        postInvalidateOnAnimation()
    }

    /** Chamado pela thread de rede. */
    fun pcCursorShape(id: Long, w: Int, h: Int, hx: Int, hy: Int, argb: IntArray) {
        val bmp = Bitmap.createBitmap(argb, w, h, Bitmap.Config.ARGB_8888)
        post {
            shapes[id] = CursorImg(bmp, hx, hy)
            invalidate()
        }
    }

    // ---------------- desenho ----------------
    private val density = resources.displayMetrics.density
    private val barPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val strokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = 2 * density }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        textAlign = Paint.Align.CENTER
        typeface = Arcade.pixelFont(context)
        textSize = 8.5f * resources.displayMetrics.scaledDensity
    }
    private val cursorPaint = Paint(Paint.FILTER_BITMAP_FLAG)
    private val dotPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE }
    private val dotStroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.BLACK; style = Paint.Style.STROKE; strokeWidth = 1.5f * density }

    private class Btn(val id: String, var label: String, val color: Int) { val rect = RectF() }
    private val btnMenu = Btn("menu", "⚙", Arcade.GREEN)
    private val btnLeft = Btn("left", "ESQ", Arcade.CYAN)
    private val btnRight = Btn("right", "DIR", Arcade.CYAN)
    private val btnKeys = Btn("keys", "⌨", Arcade.YELLOW)
    private val btnMode = Btn("mode", "PAD", Arcade.PINK)
    private val buttons = listOf(btnMenu, btnLeft, btnRight, btnKeys, btnMode)

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        val bh = 40 * density
        val bw = 62 * density
        val gap = 8 * density
        val total = buttons.size * bw + (buttons.size - 1) * gap
        var x = (w - total) / 2f
        val y = h - bh - 8 * density
        for (b in buttons) {
            b.rect.set(x, y, x + bw, y + bh)
            x += bw + gap
        }
    }

    override fun onDraw(canvas: Canvas) {
        btnMode.label = if (direct) "DIRETO" else "PAD"
        for (b in buttons) {
            val pressed = pointers.containsValue(b) || (b === btnKeys && keyboardOpen)
            barPaint.color = if (pressed) b.color else Color.argb(150, 0x14, 0x00, 0x2e)
            canvas.drawRoundRect(b.rect, 6 * density, 6 * density, barPaint)
            strokePaint.color = b.color
            canvas.drawRoundRect(b.rect, 6 * density, 6 * density, strokePaint)
            textPaint.color = if (pressed) Color.BLACK else b.color
            val ty = b.rect.centerY() - (textPaint.descent() + textPaint.ascent()) / 2
            canvas.drawText(b.label, b.rect.centerX(), ty, textPaint)
        }

        // Cursor
        if (!pcVisible || video.width() <= 0f) return
        if (System.currentTimeMillis() > ownUntilMs) { curX = pcX; curY = pcY }
        val px = video.left + curX * video.width()
        val py = video.top + curY * video.height()
        val img = shapes[pcShape]
        if (img == null) {
            canvas.drawCircle(px, py, 5 * density, dotPaint)
            canvas.drawCircle(px, py, 5 * density, dotStroke)
            return
        }
        // Mesmo tamanho proporcional do PC, um pouco maior (tela pequena).
        val k = video.width() / pcW * 1.5f
        val l = px - img.hx * k
        val t = py - img.hy * k
        tmpRect.set(l, t, l + img.bmp.width * k, t + img.bmp.height * k)
        canvas.drawBitmap(img.bmp, null, tmpRect, cursorPaint)
    }
    private val tmpRect = RectF()

    // ---------------- toque ----------------
    private class PadPtr(var x: Float, var y: Float, val sx: Float, val sy: Float)
    private val pointers = HashMap<Int, Any>()  // id -> Btn ou PadPtr
    private val slop = 10 * density

    private var held = 0            // botões presos pela barra (ESQ/DIR)
    private var gestureButtons = 0  // botões presos por gesto (arrastar)
    private val buttonsNow get() = held or gestureButtons

    private var gestureStartMs = 0L
    private var gestureMoved = false
    private var twoFinger = false
    private var lastTapUpMs = 0L
    private var lastTapX = 0f
    private var lastTapY = 0f
    private var lastMoveMs = 0L
    private var fracX = 0f
    private var fracY = 0f
    private var fracWheel = 0f
    private var fracHWheel = 0f
    private var longPressDone = false
    private val longPress = Runnable {
        if (direct && pointers.values.count { it is PadPtr } == 1 && !gestureMoved && !twoFinger) {
            longPressDone = true
            performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
            click(2)
        }
    }

    private fun send(dx: Int = 0, dy: Int = 0, wheel: Int = 0, hwheel: Int = 0, abs: Boolean = false) {
        onMouse?.invoke(buttonsNow, dx, dy, wheel, hwheel, abs,
            (curX * 65535).toInt().coerceIn(0, 65535), (curY * 65535).toInt().coerceIn(0, 65535))
    }

    private fun click(bit: Int) {
        gestureButtons = gestureButtons or bit
        send()
        postDelayed({ gestureButtons = gestureButtons and bit.inv(); send() }, 35)
    }

    private fun padPointers() = pointers.values.filterIsInstance<PadPtr>()

    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                if (e.actionMasked == MotionEvent.ACTION_DOWN) requestUnbufferedDispatch(e)
                val i = e.actionIndex
                down(e.getPointerId(i), e.getX(i), e.getY(i))
            }
            MotionEvent.ACTION_MOVE -> move(e)
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> up(e.getPointerId(e.actionIndex), false)
            MotionEvent.ACTION_CANCEL -> pointers.keys.toList().forEach { up(it, true) }
        }
        invalidate()
        return true
    }

    private fun down(id: Int, x: Float, y: Float) {
        val b = buttons.firstOrNull { it.rect.contains(x, y) }
        if (b != null) {
            pointers[id] = b
            performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
            when (b) {
                btnLeft -> { held = held or 1; send() }
                btnRight -> { held = held or 2; send() }
            }
            return
        }
        val pads = padPointers()
        pointers[id] = PadPtr(x, y, x, y)
        val now = System.currentTimeMillis()
        if (pads.isEmpty()) {
            gestureStartMs = now
            gestureMoved = false
            twoFinger = false
            longPressDone = false
            lastMoveMs = now
            if (direct) {
                moveTo(x, y)
                removeCallbacks(longPress)
                postDelayed(longPress, 500)
            } else if (now - lastTapUpMs < 280 && hypot(x - lastTapX, y - lastTapY) < slop * 4) {
                // dois toques e segura: arrasta com o botão esquerdo
                gestureButtons = gestureButtons or 1
                send()
            }
        } else {
            // segundo dedo: rolar / clique direito
            if (!twoFinger) {
                twoFinger = true
                removeCallbacks(longPress)
                if (direct && gestureButtons and 1 != 0) { gestureButtons = gestureButtons and 1.inv(); send() }
            }
        }
    }

    /** Toque direto: leva o cursor para o ponto da imagem embaixo do dedo. */
    private fun moveTo(x: Float, y: Float) {
        if (video.width() <= 0f) return
        curX = ((x - video.left) / video.width()).coerceIn(0f, 1f)
        curY = ((y - video.top) / video.height()).coerceIn(0f, 1f)
        ownUntilMs = System.currentTimeMillis() + 400
        send(abs = true)
    }

    private fun move(e: MotionEvent) {
        val now = System.currentTimeMillis()
        var sumDx = 0f
        var sumDy = 0f
        var n = 0
        for (i in 0 until e.pointerCount) {
            val p = pointers[e.getPointerId(i)] as? PadPtr ?: continue
            val x = e.getX(i)
            val y = e.getY(i)
            sumDx += x - p.x; sumDy += y - p.y; n++
            p.x = x; p.y = y
            if (hypot(x - p.sx, y - p.sy) > slop) gestureMoved = true
        }
        if (n == 0) return
        if (twoFinger) {
            if (n < 2) return
            // rolar: o conteúdo acompanha os dedos (como no celular). 120 = um "clique" da roda.
            val k = 120f / (36 * density)
            fracWheel += sumDy / n * k
            fracHWheel -= sumDx / n * k
            val w = fracWheel.toInt(); fracWheel -= w
            val hw = fracHWheel.toInt(); fracHWheel -= hw
            if (w != 0 || hw != 0) send(wheel = w, hwheel = hw)
            return
        }
        val dx = sumDx
        val dy = sumDy
        if (direct) {
            val p = padPointers().firstOrNull() ?: return
            if (gestureMoved && !longPressDone && gestureButtons and 1 == 0) {
                removeCallbacks(longPress)
                gestureButtons = gestureButtons or 1  // arrastando com o dedo: segura o botão esquerdo
                send()                                // ...no ponto onde o dedo encostou
            }
            moveTo(p.x, p.y)
            return
        }
        if (!gestureMoved) return
        // Touchpad: dedo rápido = cursor anda mais (aceleração), dedo lento = precisão.
        val dt = (now - lastMoveMs).coerceIn(1L, 50L)
        lastMoveMs = now
        val speed = hypot(dx, dy) / density / dt  // dp por ms
        val accel = 1f + min(2.5f, speed * 0.9f)
        val scale = if (video.width() > 0f) pcW / video.width() else 1f
        val gx = dx * scale * sensitivity * accel
        val gy = dy * scale * sensitivity * accel
        if (pcVisible) {
            // Cursor visível: o celular calcula a posição e manda exata (aparece na hora).
            if (System.currentTimeMillis() > ownUntilMs) { curX = pcX; curY = pcY }
            curX = (curX + gx / pcW).coerceIn(0f, 1f)
            curY = (curY + gy / pcH).coerceIn(0f, 1f)
            ownUntilMs = System.currentTimeMillis() + 400
            send(abs = true)
        } else {
            // Cursor escondido (jogo controlando a câmera): movimento relativo.
            fracX += gx; fracY += gy
            val ix = fracX.toInt(); fracX -= ix
            val iy = fracY.toInt(); fracY -= iy
            if (ix != 0 || iy != 0) send(dx = ix, dy = iy)
        }
    }

    private fun up(id: Int, cancelled: Boolean) {
        val t = pointers.remove(id) ?: return
        if (t is Btn) {
            when (t) {
                btnLeft -> { held = held and 1.inv(); send() }
                btnRight -> { held = held and 2.inv(); send() }
                btnMenu -> if (!cancelled) onMenu?.invoke()
                btnKeys -> if (!cancelled) onKeyboard?.invoke()
                btnMode -> if (!cancelled) {
                    direct = !direct
                    onModeChanged?.invoke(direct)
                }
            }
            return
        }
        if (padPointers().isNotEmpty()) return  // ainda tem dedo na tela: o gesto continua
        removeCallbacks(longPress)
        val now = System.currentTimeMillis()
        val quick = now - gestureStartMs < 250 && !gestureMoved && !cancelled
        when {
            twoFinger -> if (quick) click(2)
            gestureButtons and 1 != 0 -> { gestureButtons = gestureButtons and 1.inv(); send() }
            longPressDone -> {}
            direct -> if (!cancelled && !gestureMoved) click(1)
            quick -> {
                click(1)
                lastTapUpMs = now
                lastTapX = (t as PadPtr).x
                lastTapY = t.y
            }
        }
        twoFinger = false
    }

    /** Solta tudo (ao sair do modo mouse ou pausar). */
    fun releaseAll() {
        pointers.clear()
        removeCallbacks(longPress)
        held = 0
        gestureButtons = 0
        send()
        invalidate()
    }
}
