package com.basegamer.client

import android.app.Activity
import android.content.res.ColorStateList
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import android.widget.Toast

/**
 * Editor de layout dos controles na tela. Funciona por cima do jogo (StreamActivity) ou sozinho
 * (LayoutEditorActivity). Arrastar = mover; tocar = selecionar e ajustar tamanho/opacidade/esconder.
 *
 * [onExit] recebe o layout que deve ficar em uso ao sair (o salvo, ou o original se não salvou).
 */
class LayoutEditor(
    private val activity: Activity,
    private val overlay: ControllerOverlayView,
    private val container: FrameLayout,
    initial: ControlLayout,
    private val onExit: (ControlLayout) -> Unit,
    /** Chamado quando uma janela do editor fecha (o jogo usa para esconder de novo as barras do Android). */
    private val onDialogClosed: () -> Unit = {},
) {
    private val store = LayoutStore(activity)
    private val original = initial.copy()
    private var name = initial.name
    private val undo = ArrayList<ControlLayout>()
    private var dirty = false

    private val c = activity
    private val bar = LinearLayout(c)
    private val nameLabel = Arcade.label(c, "", Arcade.YELLOW, 9f)
    private val panel = LinearLayout(c)
    private val hint = Arcade.label(c, "TOQUE E ARRASTE UM BOTÃO", Arcade.CYAN, 9f)
    private var panelId: String? = null
    private var updatingPanel = false

    fun start() {
        overlay.setLayout(original.copy())
        overlay.editMode = true
        overlay.onBeforeEdit = { pushUndo() }
        overlay.onLayoutEdited = { dirty = true }
        overlay.onSelectionChanged = { id -> showPanel(id) }

        // ---- barra de cima ----
        bar.orientation = LinearLayout.HORIZONTAL
        bar.gravity = Gravity.CENTER_VERTICAL
        bar.background = Arcade.box(c, Arcade.BG, Arcade.CYAN, 2f)
        val p = Arcade.dp(c, 6f)
        bar.setPadding(p, p, p, p)
        updateName()
        bar.addView(nameLabel, LinearLayout.LayoutParams(-2, -2).apply { marginEnd = Arcade.dp(c, 10f) })
        bar.addView(barButton("DESFAZER", Arcade.WHITE) { doUndo() })
        bar.addView(barButton("PADRÃO", Arcade.PINK) { resetDefault() })
        bar.addView(barButton("SALVAR", Arcade.GREEN) { save(exitAfter = false) })
        bar.addView(barButton("SAIR", Arcade.DIM) { exit() })
        container.addView(bar, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.CENTER_HORIZONTAL).apply {
            topMargin = Arcade.dp(c, 8f)
        })

        // ---- dica ----
        Arcade.blink(hint)
        container.addView(hint, FrameLayout.LayoutParams(-2, -2, Gravity.CENTER).apply {
            topMargin = -Arcade.dp(c, 40f)
        })

        // ---- painel da peça selecionada ----
        panel.orientation = LinearLayout.VERTICAL
        panel.background = Arcade.box(c, Arcade.BG, Arcade.PINK, 2f)
        val pp = Arcade.dp(c, 10f)
        panel.setPadding(pp, pp, pp, pp)
        panel.visibility = View.GONE
        container.addView(panel, FrameLayout.LayoutParams(Arcade.dp(c, 230f), -2, Gravity.CENTER_VERTICAL or Gravity.START))
    }

    private fun barButton(s: String, color: Int, onClick: () -> Unit) = Arcade.button(c, s, color, 8f, onClick).apply {
        layoutParams = LinearLayout.LayoutParams(-2, -2).apply { marginStart = Arcade.dp(c, 6f) }
    }

    private fun updateName() {
        nameLabel.text = "LAYOUT: $name" + if (dirty) " *" else ""
    }

    private fun pushUndo() {
        undo.add(overlay.currentLayout())
        if (undo.size > 50) undo.removeAt(0)
        dirty = true
        updateName()
    }

    private fun doUndo() {
        if (undo.isEmpty()) {
            Toast.makeText(c, "Nada para desfazer", Toast.LENGTH_SHORT).show()
            return
        }
        overlay.setLayout(undo.removeAt(undo.size - 1))
        refreshPanel()
    }

    private fun resetDefault() {
        pushUndo()
        overlay.setLayout(ControlLayout.default().also { it.name = name })
        refreshPanel()
    }

    // ---------------- painel ----------------

    private fun showPanel(id: String?) {
        panelId = id
        hint.clearAnimation()
        hint.visibility = View.GONE
        if (id == null) { panel.visibility = View.GONE; return }
        refreshPanel()
        // Painel do lado oposto ao da peça, para não ficar por cima dela.
        val lp = panel.layoutParams as FrameLayout.LayoutParams
        val cfg = overlay.itemCfg(id)
        val pieceOnLeft = if (cfg.x >= 0) cfg.x < 0.5f else id in LEFT_SIDE
        lp.gravity = Gravity.CENTER_VERTICAL or (if (pieceOnLeft) Gravity.END else Gravity.START)
        lp.marginStart = Arcade.dp(c, 8f)
        lp.marginEnd = Arcade.dp(c, 8f)
        panel.layoutParams = lp
        panel.visibility = View.VISIBLE
    }

    private fun refreshPanel() {
        val id = panelId ?: return
        updatingPanel = true
        panel.removeAllViews()
        val cfg = overlay.itemCfg(id)
        panel.addView(Arcade.label(c, overlay.nameOf(id), Arcade.YELLOW, 9f).apply {
            setPadding(0, 0, 0, Arcade.dp(c, 8f))
        })

        panel.addView(Arcade.label(c, "TAMANHO ${(cfg.scale * 100).toInt()}%", Arcade.WHITE, 8f))
        panel.addView(slider(((cfg.scale - 0.5f) / 1.7f * 100).toInt()) { v ->
            overlay.editItem(id) { it.scale = 0.5f + v / 100f * 1.7f }
        })
        panel.addView(Arcade.label(c, "OPACIDADE ${(cfg.alpha * 100).toInt()}%", Arcade.WHITE, 8f))
        panel.addView(slider(((cfg.alpha - 0.15f) / 0.85f * 100).toInt()) { v ->
            overlay.editItem(id) { it.alpha = 0.15f + v / 100f * 0.85f }
        })

        if (overlay.isStick(id)) {
            val floating = cfg.floating == true
            panel.addView(Arcade.button(c, if (floating) "FLUTUANTE: SIM" else "FLUTUANTE: NÃO",
                if (floating) Arcade.CYAN else Arcade.DIM, 8f) {
                pushUndo()
                overlay.editItem(id) { it.floating = !floating }
                refreshPanel()
            }.apply { layoutParams = rowParams() })
            panel.addView(Arcade.body(c, if (floating)
                "Nasce onde o dedo encosta (na metade da tela onde ele está)."
            else "Fica sempre no mesmo lugar.", Arcade.DIM, 15f))
        }

        if (overlay.canHide(id)) {
            panel.addView(Arcade.button(c, if (cfg.hidden) "MOSTRAR" else "ESCONDER",
                if (cfg.hidden) Arcade.GREEN else Arcade.RED, 8f) {
                pushUndo()
                overlay.editItem(id) { it.hidden = !cfg.hidden }
                refreshPanel()
            }.apply { layoutParams = rowParams() })
        } else {
            panel.addView(Arcade.body(c, "O menu ⚙ não pode ser escondido (é por ele que se sai do jogo).", Arcade.DIM, 15f))
        }
        panel.addView(Arcade.button(c, "OK", Arcade.WHITE, 8f) {
            overlay.clearSelection()
            showPanel(null)
        }.apply { layoutParams = rowParams() })
        updatingPanel = false
        updateName()
    }

    private fun rowParams() = LinearLayout.LayoutParams(-1, -2).apply { topMargin = Arcade.dp(c, 8f) }

    private fun slider(value: Int, onChange: (Int) -> Unit) = SeekBar(c).apply {
        max = 100
        progress = value.coerceIn(0, 100)
        progressTintList = ColorStateList.valueOf(Arcade.CYAN)
        thumbTintList = ColorStateList.valueOf(Arcade.PINK)
        progressBackgroundTintList = ColorStateList.valueOf(Arcade.GRID)
        setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(sb: SeekBar, p: Int, fromUser: Boolean) {
                if (fromUser && !updatingPanel) {
                    onChange(p)
                    updateLabels()
                }
            }
            override fun onStartTrackingTouch(sb: SeekBar) { pushUndo() }
            override fun onStopTrackingTouch(sb: SeekBar) {}
        })
    }

    /** Atualiza só os números de tamanho/opacidade (sem recriar o painel, para não soltar o slider). */
    private fun updateLabels() {
        val id = panelId ?: return
        val cfg = overlay.itemCfg(id)
        for (i in 0 until panel.childCount) {
            val v = panel.getChildAt(i) as? TextView ?: continue
            val t = v.text.toString()
            if (t.startsWith("TAMANHO")) v.text = "TAMANHO ${(cfg.scale * 100).toInt()}%"
            if (t.startsWith("OPACIDADE")) v.text = "OPACIDADE ${(cfg.alpha * 100).toInt()}%"
        }
    }

    // ---------------- salvar / sair ----------------

    private fun save(exitAfter: Boolean) {
        val suggestion = if (name == ControlLayout.DEFAULT_NAME) "MEU LAYOUT" else name
        Arcade.askText(activity, "NOME DO LAYOUT", suggestion, "SALVAR", onOk = { n ->
            val l = overlay.currentLayout().also { it.name = n.uppercase() }
            store.save(l)
            name = l.name
            dirty = false
            undo.clear()
            updateName()
            Toast.makeText(c, "Layout \"${l.name}\" salvo", Toast.LENGTH_SHORT).show()
            if (exitAfter) finish(l)
        }, onDismiss = onDialogClosed)
    }

    fun exit() {
        if (!dirty) { finish(overlay.currentLayout().also { it.name = name }); return }
        Arcade.dialog(activity, "SAIR DO EDITOR?", "Você mudou o layout e ainda não salvou.", options = listOf(
            Arcade.Option("SALVAR E SAIR", Arcade.GREEN) { save(exitAfter = true) },
            Arcade.Option("SAIR SEM SALVAR", Arcade.RED) { finish(original.copy()) },
            Arcade.Option("CONTINUAR EDITANDO", Arcade.WHITE) {},
        ), onDismiss = onDialogClosed)
    }

    private fun finish(result: ControlLayout) {
        overlay.editMode = false
        overlay.onBeforeEdit = null
        overlay.onLayoutEdited = null
        overlay.onSelectionChanged = null
        overlay.setLayout(result)
        hint.clearAnimation()
        container.removeView(bar)
        container.removeView(panel)
        container.removeView(hint)
        onExit(result)
    }

    companion object {
        private val LEFT_SIDE = setOf("LSTICK", "LB", "LT", "BACK", "DPAD", "L3")
    }
}
