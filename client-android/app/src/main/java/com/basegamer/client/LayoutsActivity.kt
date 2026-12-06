package com.basegamer.client

import android.app.Activity
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView

/** Lista de layouts salvos: criar, editar, renomear e apagar. */
class LayoutsActivity : Activity() {

    private lateinit var store: LayoutStore
    private lateinit var list: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        store = LayoutStore(this)
        val root = FrameLayout(this)
        root.addView(ArcadeBackground(this))
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val p = Arcade.dp(this@LayoutsActivity, 24f)
            setPadding(p, p, p, p)
        }
        col.addView(Arcade.label(this, "LAYOUTS", Arcade.YELLOW, 20f).apply {
            gravity = Gravity.CENTER_HORIZONTAL
        }, LinearLayout.LayoutParams(-1, -2))
        col.addView(Arcade.label(this, "— SEUS CONTROLES —", Arcade.PINK, 9f).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(0, Arcade.dp(this@LayoutsActivity, 10f), 0, Arcade.dp(this@LayoutsActivity, 24f))
        }, LinearLayout.LayoutParams(-1, -2))
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        col.addView(list)
        col.addView(Arcade.menuItem(this, "+ NOVO LAYOUT", Arcade.GREEN, 12f) { newLayout() }.apply {
            setPadding(paddingLeft, Arcade.dp(this@LayoutsActivity, 20f), paddingRight, paddingBottom)
        })
        col.addView(Arcade.menuItem(this, "VOLTAR", Arcade.DIM, 12f) { finish() })
        col.addView(Arcade.body(this,
            "Dica: na hora de jogar você escolhe qual layout usar. Também dá para editar durante o jogo pelo botão ⚙.",
            Arcade.DIM, 16f).apply { setPadding(0, Arcade.dp(this@LayoutsActivity, 24f), 0, 0) })
        root.addView(ScrollView(this).apply { addView(col) })
        setContentView(root)
    }

    override fun onResume() {
        super.onResume()
        refresh()
    }

    private fun refresh() {
        list.removeAllViews()
        val all = store.all()
        if (all.isEmpty()) {
            list.addView(Arcade.body(this, "Nenhum layout salvo ainda. Crie um para cada jogo (ex.: HADES, BROTATO).",
                Arcade.WHITE, 18f))
        }
        for (l in all) {
            val box = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                background = Arcade.box(this@LayoutsActivity)
                val p = Arcade.dp(this@LayoutsActivity, 4f)
                setPadding(p, p, p, p)
            }
            val last = l.name == store.lastUsed
            box.addView(Arcade.menuItem(this, l.name + if (last) "  (ÚLTIMO)" else "", Arcade.CYAN, 12f) { options(l) })
            list.addView(box, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = Arcade.dp(this@LayoutsActivity, 12f) })
        }
    }

    private fun options(l: ControlLayout) {
        Arcade.dialog(this, l.name, options = listOf(
            Arcade.Option("EDITAR", Arcade.CYAN) { edit(l.name) },
            Arcade.Option("RENOMEAR", Arcade.WHITE) {
                Arcade.askText(this, "NOVO NOME", l.name, "OK", onOk = { n ->
                    store.rename(l.name, n.uppercase())
                    refresh()
                })
            },
            Arcade.Option("APAGAR", Arcade.RED) {
                Arcade.dialog(this, "APAGAR ${l.name}?", "Isso não pode ser desfeito.", options = listOf(
                    Arcade.Option("APAGAR", Arcade.RED) { store.delete(l.name); refresh() },
                    Arcade.Option("CANCELAR", Arcade.DIM) {},
                ))
            },
            Arcade.Option("VOLTAR", Arcade.DIM) {},
        ))
    }

    private fun newLayout() {
        Arcade.askText(this, "NOME DO LAYOUT", "MEU LAYOUT", "CRIAR", onOk = { n ->
            val l = ControlLayout.default().also { it.name = n.uppercase() }
            store.save(l)
            edit(l.name)
        })
    }

    private fun edit(name: String) {
        startActivity(Intent(this, LayoutEditorActivity::class.java).putExtra(LayoutEditorActivity.EXTRA_NAME, name))
    }
}

/** Editor de layout fora do jogo: celular deitado, fundo do fliperama no lugar do vídeo. */
class LayoutEditorActivity : Activity() {

    private var editor: LayoutEditor? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = FrameLayout(this)
        root.addView(ArcadeBackground(this))
        val overlay = ControllerOverlayView(this)
        root.addView(overlay, FrameLayout.LayoutParams(-1, -1))
        setContentView(root)
        val l = LayoutStore(this).get(intent.getStringExtra(EXTRA_NAME))
        editor = LayoutEditor(this, overlay, root, l, onExit = { finish() }, onDialogClosed = { hideBars() })
            .also { it.start() }
    }

    override fun onResume() {
        super.onResume()
        hideBars()
    }

    @Deprecated("O voltar passa pelo editor (perguntar se quer salvar)")
    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        editor?.exit() ?: super.onBackPressed()
    }

    @Suppress("DEPRECATION")
    private fun hideBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            window.decorView.systemUiVisibility = (android.view.View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                or android.view.View.SYSTEM_UI_FLAG_FULLSCREEN or android.view.View.SYSTEM_UI_FLAG_HIDE_NAVIGATION)
        }
    }

    companion object {
        const val EXTRA_NAME = "name"
    }
}
