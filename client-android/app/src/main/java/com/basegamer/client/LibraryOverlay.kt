package com.basegamer.client

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Color
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.View
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import java.io.File

/** Capas dos jogos guardadas no celular (só baixa de novo quando a capa muda no PC). */
class CoverCache(context: Context) {
    private val dir = File(context.filesDir, "capas").apply { mkdirs() }

    private fun file(id: String, key: String): File {
        val safe = (id + "_" + key).replace(Regex("[^A-Za-z0-9._-]"), "_")
        return File(dir, safe)
    }

    fun has(id: String, key: String) = key.isNotEmpty() && file(id, key).exists()

    fun save(id: String, key: String, bytes: ByteArray) {
        if (key.isEmpty()) return
        try { file(id, key).writeBytes(bytes) } catch (_: Exception) {}
    }

    /** Lê a capa já reduzida para o tamanho da tela (economiza memória). */
    fun load(id: String, key: String, maxW: Int): Bitmap? {
        val f = file(id, key)
        if (!f.exists()) return null
        val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(f.path, o)
        var sample = 1
        while (o.outWidth / (sample * 2) >= maxW) sample *= 2
        return BitmapFactory.decodeFile(f.path, BitmapFactory.Options().apply { inSampleSize = sample })
    }
}

/**
 * Tela "ESCOLHA O JOGO" por cima da imagem do PC: capas lado a lado (rolando para o lado).
 * O primeiro item é "TELA DO PC" (não abre nada, só fecha a lista).
 */
class LibraryOverlay(context: Context, private val onPick: (StreamClient.GameEntry?) -> Unit) : FrameLayout(context) {

    private val cache = CoverCache(context)
    private val row = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
    private val status = Arcade.label(context, "CONECTANDO...", Arcade.CYAN, 9f)
    private val tiles = HashMap<String, ImageView>()
    private var games: List<StreamClient.GameEntry> = emptyList()

    init {
        setBackgroundColor(Color.argb(235, 0x14, 0x00, 0x2e))
        isClickable = true  // não deixa o toque passar para os controles
        val col = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            val p = Arcade.dp(context, 16f)
            setPadding(p, p, p, p)
        }
        col.addView(Arcade.label(context, "ESCOLHA O JOGO", Arcade.YELLOW, 16f).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            setShadowLayer(0.01f, Arcade.dp(context, 2f).toFloat(), Arcade.dp(context, 2f).toFloat(), Arcade.PINK)
        }, LinearLayout.LayoutParams(-1, -2))
        col.addView(status.apply {
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(0, Arcade.dp(context, 8f), 0, Arcade.dp(context, 10f))
        }, LinearLayout.LayoutParams(-1, -2))
        val scroll = HorizontalScrollView(context).apply {
            isHorizontalScrollBarEnabled = false
            addView(row)
        }
        col.addView(scroll, LinearLayout.LayoutParams(-1, 0, 1f))
        col.addView(Arcade.label(context, "VOLTAR = USAR A TELA DO PC", Arcade.DIM, 7f).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(0, Arcade.dp(context, 8f), 0, 0)
        }, LinearLayout.LayoutParams(-1, -2))
        addView(col, LayoutParams(-1, -1))
        setGames(null)
    }

    /** Mensagem no lugar da contagem (ex.: o PC não respondeu). */
    fun setStatus(text: String) {
        status.clearAnimation()
        status.text = text
    }

    /** null = ainda carregando. */
    fun setGames(list: List<StreamClient.GameEntry>?) {
        row.removeAllViews()
        tiles.clear()
        games = list ?: emptyList()
        row.addView(tile(null))
        when {
            list == null -> { status.text = "CARREGANDO JOGOS DO PC..."; Arcade.blink(status) }
            list.isEmpty() -> {
                status.clearAnimation()
                status.text = "NENHUM JOGO. NO PC: BIBLIOTECA DE JOGOS > ADICIONAR"
            }
            else -> {
                status.clearAnimation()
                status.text = "${list.size} JOGO(S) · TOQUE PARA ABRIR"
                for (g in list) row.addView(tile(g))
            }
        }
    }

    /** Capas que ainda não estão no celular (o app pede ao PC, uma por vez). */
    fun missingCovers(): List<StreamClient.GameEntry> = games.filter { it.coverKey.isNotEmpty() && !cache.has(it.id, it.coverKey) }

    fun coverArrived(id: String, bytes: ByteArray) {
        val g = games.firstOrNull { it.id == id } ?: return
        cache.save(id, g.coverKey, bytes)
        tiles[id]?.let { showCover(it, g) }
    }

    private fun tileHeight(): Int {
        val h = resources.displayMetrics.heightPixels
        return (h * 0.52f).toInt()
    }

    private fun tile(g: StreamClient.GameEntry?): View {
        val c = context
        val h = tileHeight()
        val w = h * 2 / 3
        val box = LinearLayout(c).apply {
            orientation = LinearLayout.VERTICAL
            isClickable = true
            isFocusable = true  // dá para escolher com o controle (setas + A)
            setOnClickListener {
                it.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
                onPick(g)
            }
        }
        val normal = if (g == null) Arcade.GREEN else Arcade.CYAN
        val img = ImageView(c).apply {
            background = Arcade.box(c, Arcade.PANEL, normal, 3f)
            val p = Arcade.dp(c, 3f)
            setPadding(p, p, p, p)
            scaleType = ImageView.ScaleType.CENTER_CROP
        }
        val frame = FrameLayout(c)
        frame.addView(img, LayoutParams(w, h))
        if (g == null) {
            frame.addView(Arcade.label(c, "TELA\nDO PC", Arcade.GREEN, 11f).apply { gravity = Gravity.CENTER },
                LayoutParams(w, h))
        } else {
            tiles[g.id] = img
            // Sem capa: nome no meio do quadro (até a capa chegar, se houver).
            frame.addView(Arcade.label(c, g.name.uppercase(), Arcade.WHITE, 8f).apply {
                gravity = Gravity.CENTER
                val p = Arcade.dp(c, 8f)
                setPadding(p, p, p, p)
                tag = "placeholder"
            }, LayoutParams(w, h))
            showCover(img, g)
        }
        box.addView(frame)
        box.setOnFocusChangeListener { _, has ->
            img.background = Arcade.box(c, Arcade.PANEL, if (has) Arcade.YELLOW else normal, if (has) 5f else 3f)
        }
        box.addView(Arcade.label(c, (g?.name ?: "SÓ A TELA").uppercase(), if (g == null) Arcade.GREEN else Arcade.WHITE, 7f).apply {
            maxLines = 2
            setPadding(0, Arcade.dp(c, 6f), 0, 0)
            layoutParams = LinearLayout.LayoutParams(w, -2)
        })
        if (g != null) {
            box.addView(Arcade.label(c, g.source, Arcade.DIM, 6f).apply { setPadding(0, Arcade.dp(c, 3f), 0, 0) })
        }
        box.layoutParams = LinearLayout.LayoutParams(-2, -2).apply { marginEnd = Arcade.dp(c, 14f) }
        return box
    }

    private fun showCover(img: ImageView, g: StreamClient.GameEntry) {
        val bmp = cache.load(g.id, g.coverKey, img.layoutParams?.width ?: 300) ?: return
        img.setImageBitmap(bmp)
        // Capa "de pé" (Steam) preenche; ícone quadrado fica inteiro no meio.
        img.scaleType = if (bmp.height > bmp.width) ImageView.ScaleType.CENTER_CROP else ImageView.ScaleType.FIT_CENTER
        val frame = img.parent as? FrameLayout ?: return
        for (i in 0 until frame.childCount) {
            val v = frame.getChildAt(i)
            if (v is TextView && v.tag == "placeholder") v.visibility = View.GONE
        }
    }
}
