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
                pc.macs.isNotEmpty() && isOnWifi() -> "DESLIGADO? TOQUE EM ENERGIA" to Arcade.DIM
                pc.deviceKey != null -> "FORA DE CASA · INTERNET" to Arcade.CYAN
                else -> "OFFLINE · CONECTE NO WI-FI DE CASA" to Arcade.DIM
            }
            savedList.addView(card(pc.name, sub, color,
                onClick = { if (pc.needsQr) askRescan(pc) else connectSaved(pc, inLan) },
                onLongClick = { confirmRemove(pc) },
                action = if (pc.needsQr) null else ("ENERGIA" to { energyMenu(pc, inLan) })))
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

    private fun card(title: String, subtitle: String, statusColor: Int, onClick: () -> Unit, onLongClick: (() -> Unit)?,
                     action: Pair<String, () -> Unit>? = null): View {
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
        if (action == null) {
            box.layoutParams = lp
            return box
        }
        // Botão ao lado do PC (ex.: ENERGIA): ligar, suspender, desligar.
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = lp
        }
        box.layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f)
        row.addView(box)
        val btn = Arcade.label(this, action.first, Arcade.PINK, 8f).apply {
            gravity = android.view.Gravity.CENTER
            setPadding(dp(10), dp(10), dp(10), dp(10))
            background = Arcade.box(this@MainActivity)
            isClickable = true
            setOnClickListener {
                it.performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY)
                action.second()
            }
            layoutParams = LinearLayout.LayoutParams(dp(96), LinearLayout.LayoutParams.MATCH_PARENT).apply {
                leftMargin = dp(8)
            }
        }
        row.addView(btn)
        return row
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

    private fun connectSaved(pc: SavedPc, inLan: FoundPc?, power: String? = null) {
        if (inLan != null) {
            // Atualiza o IP salvo (pode ter mudado) e conecta.
            if (pc.ips.firstOrNull() != inLan.ip) store.save(pc.copy(ips = listOf(inLan.ip) + pc.ips.filter { it != inLan.ip }))
            startStream(listOf("${inLan.ip}:${inLan.port}"), pc, remote = false, power = power)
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
        startStream(targets, current, remote = current.deviceKey != null, power = power)
    }

    private val waking = mutableMapOf<String, Long>()

    private fun isOnWifi(): Boolean = try {
        val cm = getSystemService(CONNECTIVITY_SERVICE) as android.net.ConnectivityManager
        cm.getNetworkCapabilities(cm.activeNetwork)?.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI) == true
    } catch (_: Exception) { false }

    /** Botão ENERGIA ao lado do PC: ligar (Wake-on-LAN), suspender, desligar ou reiniciar. */
    private fun energyMenu(pc: SavedPc, inLan: FoundPc?) {
        val online = inLan != null
        val canReach = online || pc.deviceKey != null
        val opts = mutableListOf<Arcade.Option>()
        if (!online) opts.add(Arcade.Option("LIGAR O PC", Arcade.GREEN) { wake(pc) })
        if (canReach) {
            opts.add(Arcade.Option("SUSPENDER (RECOMENDADO)", Arcade.YELLOW) { connectSaved(pc, inLan, "suspender") })
            opts.add(Arcade.Option("DESLIGAR", Arcade.RED) { connectSaved(pc, inLan, "desligar") })
            opts.add(Arcade.Option("REINICIAR", Arcade.CYAN) { connectSaved(pc, inLan, "reiniciar") })
        }
        opts.add(Arcade.Option("CANCELAR", Arcade.DIM) {})
        val msg = if (online) "O PC está ligado. Prefira SUSPENDER: assim dá para ligar de novo pelo celular."
        else "Para ligar pelo celular, deixe o PC SUSPENSO (não desligado) e prepare o PC uma vez " +
            "(no programa do PC: aba LIGAR O PC).\n\nNa rede de casa funciona sempre. Fora de casa, só se a " +
            "internet da sua casa tiver IPv6 e o roteador deixar (veja AJUDA E DICAS)."
        Arcade.dialog(this, pc.name, msg, options = opts)
    }

    private fun wake(pc: SavedPc) {
        if (pc.macs.isEmpty()) {
            Arcade.dialog(this, "AINDA NÃO DÁ PARA LIGAR",
                "Conecte neste PC uma vez com o programa do PC 1.6 (ou mais novo): o celular aprende o endereço " +
                    "da placa de rede dele. Depois é só tocar em ENERGIA > LIGAR O PC.",
                options = listOf(Arcade.Option("ENTENDI", Arcade.YELLOW) {}))
            return
        }
        val lan = isOnWifi()
        if (!lan && pc.ip6s.isEmpty()) {
            Arcade.dialog(this, "SÓ NA REDE DE CASA",
                "Fora de casa, o celular só consegue ligar o PC pelo IPv6, e a internet da casa do PC não tem IPv6 " +
                    "(ou ainda não informou). Conecte no Wi-Fi de casa para ligar.",
                options = listOf(Arcade.Option("ENTENDI", Arcade.YELLOW) {}))
            return
        }
        Thread({
            val n = WakeOnLan.send(pc.macs, pc.ips, pc.ip6s, lan)
            ui.post {
                if (n > 0) {
                    waking[pc.id] = System.currentTimeMillis()
                    refreshLists()
                    val how = if (lan) "pela rede de casa" + (if (pc.ip6s.isNotEmpty()) " e pelo IPv6" else "") else "pela internet (IPv6)"
                    Toast.makeText(this, "Sinal enviado $how. O PC deve ligar em até 1 minuto.", Toast.LENGTH_LONG).show()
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
    private fun startStream(targets: List<String>, pc: SavedPc, remote: Boolean, power: String? = null) {
        // O layout de cada jogo é escolhido depois, na biblioteca (e fica lembrado por jogo).
        launchStream(targets, pc, remote, LayoutStore(this).lastUsed, power)
    }

    private fun launchStream(targets: List<String>, pc: SavedPc, remote: Boolean, layout: String, power: String? = null) {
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
                .apply { if (power != null) putExtra(StreamActivity.EXTRA_POWER, power) }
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
