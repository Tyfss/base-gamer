package com.basegamer.client

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.google.mlkit.vision.barcode.common.Barcode
import com.google.mlkit.vision.codescanner.GmsBarcodeScannerOptions
import com.google.mlkit.vision.codescanner.GmsBarcodeScanning

/**
 * Tela inicial no estilo Arcade (fliperama):
 *  - PCs salvos (pelo QR code). Toque = escolher o layout e jogar. Toque longo = remover.
 *  - PCs novos encontrados na rede (procura sozinho a cada 3 s) → pede para ler o QR.
 *  - Menu: adicionar PC, layouts, última sessão.
 */
class MainActivity : Activity() {

    private lateinit var store: PcStore
    private lateinit var savedList: LinearLayout
    private lateinit var foundList: LinearLayout
    private lateinit var foundHeader: TextView

    private val ui = Handler(Looper.getMainLooper())
    @Volatile private var found: List<FoundPc> = emptyList()
    @Volatile private var scanning = false
    private var visible = false

    @Suppress("DEPRECATION") // cor das barras do sistema (ainda funciona até o Android 14)
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        store = PcStore(this)
        window.statusBarColor = Arcade.BG
        window.navigationBarColor = Arcade.BG

        val root = FrameLayout(this)
        root.addView(ArcadeBackground(this))
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(28), dp(20), dp(24))
        }
        col.addView(Arcade.label(this, "BASE GAMER", Arcade.YELLOW, 24f).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            setShadowLayer(0.01f, dp(3).toFloat(), dp(3).toFloat(), Arcade.PINK)
        }, LinearLayout.LayoutParams(-1, -2))
        col.addView(Arcade.label(this, "— PLAYER 1 —", Arcade.PINK, 10f).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(0, dp(12), 0, dp(26))
        }, LinearLayout.LayoutParams(-1, -2))

        savedList = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        col.addView(savedList)
        foundHeader = Arcade.label(this, "NOVO NA REDE", Arcade.GREEN, 9f).apply { setPadding(0, dp(10), 0, dp(8)) }
        col.addView(foundHeader)
        foundList = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        col.addView(foundList)

        col.addView(View(this), LinearLayout.LayoutParams(1, dp(16)))
        col.addView(Arcade.menuItem(this, "ADICIONAR PC", Arcade.WHITE, 12f) { scanQr() })
        col.addView(Arcade.menuItem(this, "AJUDA E DICAS", Arcade.YELLOW, 12f) { showHelp() })
        col.addView(Arcade.menuItem(this, "LAYOUTS", Arcade.WHITE, 12f) {
            startActivity(Intent(this, LayoutsActivity::class.java))
        })
        lastSessionItem = Arcade.menuItem(this, "ÚLTIMA SESSÃO", Arcade.WHITE, 12f) { showLastSummary() }
        aboutItem = Arcade.menuItem(this, "SOBRE E LICENÇAS", Arcade.DIM, 10f) { showAbout() }
        col.addView(lastSessionItem)
        col.addView(aboutItem)

        col.addView(Arcade.label(this, "INSERT COIN · TOQUE NO PC PARA JOGAR", Arcade.YELLOW, 8f).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(0, dp(36), 0, dp(6))
            Arcade.blink(this)
        }, LinearLayout.LayoutParams(-1, -2))
        col.addView(Arcade.label(this, "VERSÃO $VERSION", Arcade.DIM, 7f).apply {
            gravity = Gravity.CENTER_HORIZONTAL
        }, LinearLayout.LayoutParams(-1, -2))

        root.addView(ScrollView(this).apply { addView(col) })
        setContentView(root)
    }

    private lateinit var lastSessionItem: View

    override fun onResume() {
        super.onResume()
        visible = true
        refreshLists()
        lastSessionItem.visibility =
            if (getSharedPreferences("basegamer", MODE_PRIVATE).getString("last_summary", null).isNullOrEmpty()) View.GONE
            else View.VISIBLE
        ui.post(discoveryLoop)
    }

    override fun onPause() {
        visible = false
        ui.removeCallbacks(discoveryLoop)
        super.onPause()
    }

    // ---- procura de PCs na rede ----

    private val discoveryLoop = object : Runnable {
        override fun run() {
            if (!visible) return
            if (!scanning) {
                scanning = true
                Thread({
                    val result = Discovery.scan()
                    found = result
                    scanning = false
                    ui.post { if (visible) refreshLists() }
                }, "BG-discovery").start()
            }
            ui.postDelayed(this, 3000)
        }
    }

    // ---- listas ----

    private fun refreshLists() {
        val saved = store.all()
        val foundNow = found
        savedList.removeAllViews()
        if (saved.isEmpty()) {
            savedList.addView(hint("Nenhum PC ainda. Toque em ADICIONAR PC e leia o QR code que aparece no programa do PC."))
        }
        for (pc in saved) {
            val inLan = foundNow.firstOrNull { it.id == pc.id }
            // O PC informa pela rede de casa o endereço de fora de casa atual (o IP da casa pode mudar).
            if (inLan != null && inLan.publicAddr != null && inLan.publicAddr != pc.publicAddr)
                store.save(pc.copy(publicAddr = inLan.publicAddr))
            val (sub, color) = when {
                pc.needsQr -> "LER O QR DE NOVO" to Arcade.YELLOW
                inLan != null -> "ONLINE · CASA" to Arcade.GREEN
                waking[pc.id]?.let { System.currentTimeMillis() - it < 90_000 } == true -> "LIGANDO O PC... AGUARDE" to Arcade.YELLOW
                pc.macs.isNotEmpty() && isOnWifi() -> "DESLIGADO? SEGURE PARA LIGAR" to Arcade.DIM
                pc.deviceKey != null -> "FORA DE CASA · INTERNET" to Arcade.CYAN
                else -> "OFFLINE · CONECTE NO WI-FI DE CASA" to Arcade.DIM
            }
            savedList.addView(card(pc.name, sub, color,
                onClick = { if (pc.needsQr) askRescan(pc) else connectSaved(pc, inLan) },
                onLongClick = { pcMenu(pc, inLan != null) }))
        }

        foundList.removeAllViews()
        val notSaved = foundNow.filter { f -> saved.none { it.id == f.id } }
        foundHeader.visibility = if (notSaved.isEmpty()) View.GONE else View.VISIBLE
        for (f in notSaved) {
            foundList.addView(card(f.name, "${f.ip} · LER O QR PARA ADICIONAR", Arcade.GREEN,
                onClick = { scanQr() },
                onLongClick = null))
        }
    }

    private fun card(title: String, subtitle: String, statusColor: Int, onClick: () -> Unit, onLongClick: (() -> Unit)?): View {
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(14), dp(14), dp(14), dp(14))
            background = Arcade.box(this@MainActivity)
            isClickable = true
            setOnClickListener {
                it.performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY)
                onClick()
            }
            if (onLongClick != null) setOnLongClickListener { onLongClick(); true }
        }
        box.addView(Arcade.label(this, "> $title", Arcade.CYAN, 12f))
        box.addView(Arcade.label(this, subtitle, statusColor, 8f).apply { setPadding(0, dp(10), 0, 0) })
        val lp = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT)
        lp.bottomMargin = dp(12)
        box.layoutParams = lp
        return box
    }

    private fun hint(text: String) = Arcade.body(this, text, Arcade.WHITE, 18f).apply {
        setPadding(0, dp(4), 0, dp(12))
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density + 0.5f).toInt()

    // ---- ações ----

    private fun scanQr() {
        val options = GmsBarcodeScannerOptions.Builder()
            .setBarcodeFormats(Barcode.FORMAT_QR_CODE)
            .build()
        GmsBarcodeScanning.getClient(this, options).startScan()
            .addOnSuccessListener { barcode ->
                val pc = PcStore.parseQr(barcode.rawValue ?: "")
                if (pc == null) {
                    Toast.makeText(this, "Esse QR code não é de um PC com Base Gamer (ou o programa do PC está desatualizado).", Toast.LENGTH_LONG).show()
                } else {
                    store.save(pc)
                    Toast.makeText(this, "PC \"${pc.name}\" salvo!", Toast.LENGTH_SHORT).show()
                    refreshLists()
                }
            }
            .addOnFailureListener {
                Toast.makeText(this, "Não consegui abrir o leitor de QR code: ${it.message}", Toast.LENGTH_LONG).show()
            }
    }

    private fun askRescan(pc: SavedPc) {
        Arcade.dialog(this, "LER O QR DE ${pc.name}",
            "Por segurança, o PC só aceita celulares que leram o QR code dele. " +
                "Abra o Base Gamer no PC e leia o QR code que aparece na janela.",
            options = listOf(
                Arcade.Option("LER QR CODE", Arcade.GREEN) { scanQr() },
                Arcade.Option("CANCELAR", Arcade.DIM) {},
            ))
    }

    private fun connectSaved(pc: SavedPc, inLan: FoundPc?) {
        if (inLan != null) {
            // Atualiza o IP salvo (pode ter mudado) e conecta.
            if (pc.ips.firstOrNull() != inLan.ip) store.save(pc.copy(ips = listOf(inLan.ip) + pc.ips.filter { it != inLan.ip }))
            startStream(listOf("${inLan.ip}:${inLan.port}"), pc, remote = false)
            return
        }
        // Não está na rede de casa: tenta o endereço de fora de casa e os últimos IPs de casa.
        val current = store.get(pc.id) ?: pc
        val targets = buildList {
            current.publicAddr?.let { add(it) }
            current.ips.forEach { add("$it:${current.port}") }
        }
        if (targets.isEmpty() && current.deviceKey == null) {
            Toast.makeText(this, "Não sei o endereço desse PC. Leia o QR code de novo.", Toast.LENGTH_LONG).show()
            return
        }
        startStream(targets, current, remote = current.deviceKey != null)
    }

    private val waking = mutableMapOf<String, Long>()

    private fun isOnWifi(): Boolean = try {
        val cm = getSystemService(CONNECTIVITY_SERVICE) as android.net.ConnectivityManager
        cm.getNetworkCapabilities(cm.activeNetwork)?.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI) == true
    } catch (_: Exception) { false }

    /** Segurar o PC na lista: ligar (Wake-on-LAN) ou remover. */
    private fun pcMenu(pc: SavedPc, online: Boolean) {
        val opts = mutableListOf<Arcade.Option>()
        if (!online) {
            opts.add(Arcade.Option("LIGAR O PC", Arcade.GREEN) { wake(pc) })
        }
        opts.add(Arcade.Option("REMOVER", Arcade.RED) { confirmRemove(pc) })
        opts.add(Arcade.Option("CANCELAR", Arcade.DIM) {})
        Arcade.dialog(this, pc.name, if (online) "O PC está ligado e na rede de casa." else null, options = opts)
    }

    private fun wake(pc: SavedPc) {
        if (pc.macs.isEmpty()) {
            Arcade.dialog(this, "AINDA NÃO DÁ PARA LIGAR",
                "Conecte neste PC uma vez com o Base Gamer 1.6 (ou mais novo) no PC: o celular aprende o endereço " +
                    "da placa de rede dele. Depois é só segurar o PC aqui e tocar em LIGAR O PC.",
                options = listOf(Arcade.Option("ENTENDI", Arcade.YELLOW) {}))
            return
        }
        if (!isOnWifi()) {
            Arcade.dialog(this, "SÓ NA REDE DE CASA",
                "Para ligar o PC, o celular precisa estar no mesmo Wi-Fi que ele. Fora de casa ainda não dá.",
                options = listOf(Arcade.Option("ENTENDI", Arcade.YELLOW) {}))
            return
        }
        Thread({
            val ok = WakeOnLan.send(pc.macs, pc.ips)
            ui.post {
                if (ok) {
                    waking[pc.id] = System.currentTimeMillis()
                    refreshLists()
                    Toast.makeText(this, "Sinal enviado. O PC deve aparecer como ONLINE em até 1 minuto.", Toast.LENGTH_LONG).show()
                } else {
                    Toast.makeText(this, "Não consegui mandar o sinal pela rede.", Toast.LENGTH_LONG).show()
                }
            }
        }, "BG-wol").start()
    }

    private fun confirmRemove(pc: SavedPc) {
        Arcade.dialog(this, "REMOVER ${pc.name}?", "Para usar de novo, é só ler o QR code outra vez.",
            options = listOf(
                Arcade.Option("REMOVER", Arcade.RED) { store.remove(pc.id); refreshLists() },
                Arcade.Option("CANCELAR", Arcade.DIM) {},
            ))
    }

    /** Conecta no PC (a biblioteca de jogos aparece em seguida, na tela do jogo). */
    private fun startStream(targets: List<String>, pc: SavedPc, remote: Boolean) {
        // O layout de cada jogo é escolhido depois, na biblioteca (e fica lembrado por jogo).
        launchStream(targets, pc, remote, LayoutStore(this).lastUsed)
    }

    private fun launchStream(targets: List<String>, pc: SavedPc, remote: Boolean, layout: String) {
        if (remote) Toast.makeText(this, "Procurando o PC pela internet...", Toast.LENGTH_SHORT).show()
        val first = targets.firstOrNull() ?: "0.0.0.0:${pc.port}"
        startActivity(
            Intent(this, StreamActivity::class.java)
                .putExtra(StreamActivity.EXTRA_HOST, first.substringBeforeLast(':'))
                .putExtra(StreamActivity.EXTRA_PORT, first.substringAfterLast(':').toIntOrNull() ?: pc.port)
                .putStringArrayListExtra(StreamActivity.EXTRA_TARGETS, ArrayList(targets))
                .putExtra(StreamActivity.EXTRA_REMOTE, remote)
                .putExtra(StreamActivity.EXTRA_NAME, pc.name)
                .putExtra(StreamActivity.EXTRA_PC_ID, pc.id)
                .putExtra(StreamActivity.EXTRA_LAYOUT, layout)
        )
    }

    private var aboutItem: android.view.View? = null

    /** Privacidade e licenças dos componentes de terceiros (fontes, leitor de QR, drivers do PC). */
    private fun showAbout() {
        val text = resources.openRawResource(R.raw.licencas).bufferedReader(Charsets.UTF_8).use { it.readText() }
        Arcade.dialog(this, "SOBRE · BASE GAMER $VERSION", text,
            options = listOf(Arcade.Option("FECHAR", Arcade.YELLOW) {}), monospaceMessage = true)
    }

    /** Ajuda com o que não é óbvio: ligar/suspender o PC, Wake-on-LAN, localização, tela preta etc. */
    private fun showHelp() {
        val text = resources.openRawResource(R.raw.ajuda).bufferedReader(Charsets.UTF_8).use { it.readText() }
        Arcade.dialog(this, "AJUDA E DICAS", text, options = listOf(Arcade.Option("FECHAR", Arcade.YELLOW) {}))
    }

    /** Mostra o resumo da última sessão de jogo (para mandar print sem precisar gravar a tela). */
    private fun showLastSummary() {
        val text = getSharedPreferences("basegamer", MODE_PRIVATE).getString("last_summary", null)
        if (text.isNullOrEmpty()) {
            Toast.makeText(this, "Nenhuma sessão ainda", Toast.LENGTH_SHORT).show()
            return
        }
        Arcade.dialog(this, "ÚLTIMA SESSÃO", text, options = listOf(
            Arcade.Option("COMPARTILHAR", Arcade.CYAN) { Arcade.shareText(this, text) },
            Arcade.Option("FECHAR", Arcade.YELLOW) {},
        ), monospaceMessage = true)
    }

    companion object {
        const val VERSION = "1.6"
    }
}
