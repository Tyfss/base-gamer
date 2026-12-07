package com.basegamer.client

import android.app.Activity
import android.content.Context
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Display
import android.view.Gravity
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.TextView
import android.widget.Toast
import java.util.Locale

/** Tela do jogo: vídeo em tela cheia + estatísticas no canto (toque na tela para esconder/mostrar). */
class StreamActivity : Activity(), SurfaceHolder.Callback {

    private lateinit var surfaceView: SurfaceView
    private lateinit var statsText: TextView
    private lateinit var root: FrameLayout
    private lateinit var controls: ControllerOverlayView
    private lateinit var currentLayout: ControlLayout
    private var editor: LayoutEditor? = null

    // Modo mouse e teclado
    private lateinit var mouseView: MouseOverlayView
    private lateinit var keyboard: PcKeyboard
    private var mouseMode = false
    private var imeWasVisible = false

    // Biblioteca de jogos
    private var library: LibraryOverlay? = null
    private var libraryShownOnce = false
    private var libListReceived = false
    private val coverQueue = ArrayDeque<StreamClient.GameEntry>()
    private var coverPending: String? = null
    private var currentGameId: String? = null
    private var currentGameName: String? = null
    private var launchAnswered = false
    private var closeAsked = false

    // Controle físico (Bluetooth/USB): somado aos controles na tela.
    private var touchState = GamepadState()
    private val pad = PhysicalGamepad(onChange = { sendMergedInput() }, onMenu = { showQuickMenu() }).also { p ->
        p.onFirstUse = { name -> onPadConnected(name) }
    }
    private var padActive = false
    private val inputManager by lazy { getSystemService(INPUT_SERVICE) as android.hardware.input.InputManager }
    private val padListener = object : android.hardware.input.InputManager.InputDeviceListener {
        override fun onInputDeviceAdded(id: Int) { PhysicalGamepad.connectedName()?.let { onPadConnected(it) } }
        override fun onInputDeviceChanged(id: Int) {}
        override fun onInputDeviceRemoved(id: Int) {
            if (PhysicalGamepad.connectedName() == null && padActive) {
                padActive = false
                pad.reset()
                applyPrefs()
                Toast.makeText(this@StreamActivity, "Controle desconectado", Toast.LENGTH_SHORT).show()
            }
        }
    }

    /** Toque + controle físico viram um só controle de Xbox no PC. */
    private fun sendMergedInput() {
        val t = touchState
        val p = pad.state
        fun stick(a: Int, b: Int) = if (b != 0) b else a  // o controle físico tem prioridade quando mexido
        val merged = GamepadState(
            buttons = t.buttons or p.buttons,
            leftTrigger = maxOf(t.leftTrigger, p.leftTrigger),
            rightTrigger = maxOf(t.rightTrigger, p.rightTrigger),
            lx = if (p.lx != 0 || p.ly != 0) p.lx else t.lx, ly = if (p.lx != 0 || p.ly != 0) p.ly else t.ly,
            rx = stick(t.rx, p.rx), ry = if (p.rx != 0 || p.ry != 0) p.ry else t.ry,
        )
        stats.inputActive = !merged.isNeutral
        client?.updateInput(merged)
    }

    private fun onPadConnected(name: String) {
        if (padActive) return
        padActive = true
        Toast.makeText(this, "Controle conectado: $name", Toast.LENGTH_SHORT).show()
        applyPrefs()
    }

    override fun dispatchKeyEvent(event: android.view.KeyEvent): Boolean {
        // Com a biblioteca ou o editor abertos, o controle navega na tela (setas + A) em vez de ir para o PC.
        if (library?.visibility != View.VISIBLE && editor == null && pad.onKey(event)) return true
        return super.dispatchKeyEvent(event)
    }

    override fun dispatchGenericMotionEvent(event: android.view.MotionEvent): Boolean {
        if (library?.visibility != View.VISIBLE && editor == null && pad.onMotion(event)) return true
        return super.dispatchGenericMotionEvent(event)
    }
    private var lastInputsSent = 0L
    private lateinit var host: String

    private val stats = Stats()
    private var decoder: VideoDecoder? = null
    private var client: StreamClient? = null
    private var audio: AudioPlayer? = null
    private var wifiLock: WifiManager.WifiLock? = null
    private var videoW = 16
    private var videoH = 9
    private var maxRefreshHz = 60f

    private val ui = Handler(Looper.getMainLooper())
    private var lastStatsUs = 0L
    private var lastBytes = 0L
    private var lastFrames = 0L

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_stream)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        host = intent.getStringExtra(EXTRA_HOST) ?: run { finish(); return }
        root = findViewById(R.id.root)
        surfaceView = findViewById(R.id.videoSurface)
        statsText = findViewById(R.id.statsText)

        surfaceView.holder.addCallback(this)

        // Controles na tela, por cima de tudo. O botão ≡ mostra/esconde as estatísticas.
        controls = ControllerOverlayView(this).apply {
            onStateChanged = { state ->
                touchState = state
                sendMergedInput()
            }
            onMenuTap = { showQuickMenu() }
        }
        // Layout escolhido na tela inicial (ou o último usado).
        val layouts = LayoutStore(this)
        currentLayout = layouts.get(intent.getStringExtra(EXTRA_LAYOUT) ?: layouts.lastUsed)
        controls.setLayout(currentLayout)
        root.addView(controls, FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))

        // Modo mouse: touchpad/toque direto + cursor do PC. Fica no lugar dos controles quando ligado.
        mouseView = MouseOverlayView(this).apply {
            onMouse = { b, dx, dy, w, hw, abs, x, y -> client?.mouse(b, dx, dy, w, hw, abs, x, y) }
            onMenu = { showQuickMenu() }
            onKeyboard = { keyboard.toggle(); mouseView.keyboardOpen = keyboard.isOpen }
            onModeChanged = { d -> prefs.edit().putBoolean("mouse_direct", d).apply() }
            direct = prefs.getBoolean("mouse_direct", false)
            visibility = View.GONE
        }
        root.addView(mouseView, FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))
        keyboard = PcKeyboard(this, root) { kind, code -> client?.key(kind, code) }.apply {
            onClosed = { mouseView.keyboardOpen = false; hideSystemBars() }
        }
        // Fechou o teclado do Android pelo botão voltar: fecha a barra de teclas junto.
        if (Build.VERSION.SDK_INT >= 30) {
            root.setOnApplyWindowInsetsListener { v, insets ->
                val ime = insets.isVisible(WindowInsets.Type.ime())
                if (imeWasVisible && !ime) keyboard.imeHidden()
                imeWasVisible = ime
                v.onApplyWindowInsets(insets)
            }
        }
        setMouseMode(prefs.getBoolean("mouse_mode", false))
        applyPrefs()
        warnIfLocationOn()
        ui.postDelayed(wifiCheck, 3000)
        root.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> fitVideo() }
        requestMaxRefreshRate()
    }

    // ---- tela na taxa máxima (ex.: 120 Hz): cada quadro aparece mais cedo ----

    @Suppress("DEPRECATION")
    private fun currentDisplay(): Display? =
        if (Build.VERSION.SDK_INT >= 30) display else windowManager.defaultDisplay

    private fun requestMaxRefreshRate() {
        val d = currentDisplay() ?: return
        val current = d.mode
        val best = d.supportedModes
            .filter { it.physicalWidth == current.physicalWidth && it.physicalHeight == current.physicalHeight }
            .maxByOrNull { it.refreshRate } ?: return
        maxRefreshHz = best.refreshRate
        val attrs = window.attributes
        attrs.preferredDisplayModeId = best.modeId
        window.attributes = attrs
    }

    // ---- menu rápido (botão ≡): opções salvas no celular ----

    private val prefs by lazy { getSharedPreferences("basegamer", MODE_PRIVATE) }
    private val hevcSupported by lazy { VideoDecoder.hasHardwareHevc() }

    private val videoFit: String get() = prefs.getString("video_fit", "stretch") ?: "stretch"

    private fun applyPrefs() {
        statsText.visibility = if (prefs.getBoolean("show_stats", false)) View.VISIBLE else View.GONE
        // Com controle físico, os botões da tela somem (fica só o ⚙), se a opção estiver ligada.
        controls.controlsVisible = prefs.getBoolean("show_controls", true) &&
            !(padActive && prefs.getBoolean("pad_hides_touch", true))
        client?.audioEnabled = prefs.getBoolean("audio_on", true)
        client?.hevcEnabled = prefs.getBoolean("use_hevc", true) && hevcSupported
        audio?.gain = if (prefs.getBoolean("audio_boost", false)) 3f else 1f
    }

    /** Menu do ⚙: opções que ligam/desligam na hora + editar/trocar layout + sair. */
    private fun showQuickMenu() {
        if (editor != null) return
        class Toggle(val key: String, val label: String, val def: Boolean)
        val toggles = listOf(
            Toggle("show_stats", "ESTATÍSTICAS", false),
            Toggle("show_controls", "CONTROLES NA TELA", true),
            Toggle("pad_hides_touch", "ESCONDER TOQUE C/ CONTROLE", true),
            Toggle("audio_on", "SOM NO CELULAR", true),
            Toggle("audio_boost", "VOLUME X3", false),
            Toggle("use_hevc", if (hevcSupported) "VÍDEO HEVC" else "VÍDEO HEVC (SEM SUPORTE)", true),
        )
        val box = android.widget.LinearLayout(this).apply { orientation = android.widget.LinearLayout.VERTICAL }
        for (t in toggles) {
            fun text(on: Boolean) = "${t.label}: ${if (on) "ON" else "OFF"}"
            val on0 = prefs.getBoolean(t.key, t.def)
            box.addView(Arcade.menuItem(this, text(on0), if (on0) Arcade.GREEN else Arcade.DIM, 10f) {}.also { tv ->
                tv.setOnClickListener {
                    val on = !prefs.getBoolean(t.key, t.def)
                    prefs.edit().putBoolean(t.key, on).apply()
                    applyPrefs()
                    tv.text = "  ${text(on)}"
                    tv.setTextColor(if (on) Arcade.GREEN else Arcade.DIM)
                    it.performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY)
                }
                // o "> " do menuItem usa o texto original; aqui o texto muda, então só a cor indica o toque
                tv.setOnTouchListener(null)
            })
        }
        // Encaixe da imagem na tela (troca a cada toque).
        val fits = listOf("stretch" to "TELA: ESTICAR", "zoom" to "TELA: ZOOM (CORTA)", "fit" to "TELA: COM FAIXAS")
        fun fitLabel() = fits.firstOrNull { it.first == videoFit }?.second ?: fits[0].second
        box.addView(Arcade.menuItem(this, fitLabel(), Arcade.YELLOW, 10f) {}.also { tv ->
            tv.setOnTouchListener(null)
            tv.setOnClickListener {
                val i = fits.indexOfFirst { it.first == videoFit }
                prefs.edit().putString("video_fit", fits[(i + 1) % fits.size].first).apply()
                tv.text = "  ${fitLabel()}"
                fitVideo()
                it.performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY)
            }
        })
        Arcade.dialog(this, if (mouseMode) "MODO MOUSE" else "LAYOUT: ${currentLayout.name}", content = box, options = listOf(
            Arcade.Option("BIBLIOTECA DE JOGOS", Arcade.YELLOW) { showLibrary() },
            if (mouseMode) Arcade.Option("USAR CONTROLE NA TELA", Arcade.GREEN) { setMouseMode(false) }
            else Arcade.Option("USAR MOUSE E TECLADO", Arcade.GREEN) { setMouseMode(true) },
            Arcade.Option("TECLADO DO PC", Arcade.GREEN) {
                ui.postDelayed({ keyboard.open(); mouseView.keyboardOpen = true }, 150)
            },
        ) + (currentGameId?.let { gid ->
            listOf(Arcade.Option("JOGO NÃO RESPONDE? TRAZER P/ FRENTE", Arcade.YELLOW) {
                client?.focusGame(gid)
                Toast.makeText(this, "Trazendo o jogo para a frente no PC...", Toast.LENGTH_SHORT).show()
            })
        } ?: emptyList()) + listOf(
            Arcade.Option("ALT+ENTER (TELA CHEIA / JANELA)", Arcade.YELLOW) {
                currentGameId?.let { client?.focusGame(it) }
                ui.postDelayed({ client?.sendKeys("altenter") }, if (currentGameId != null) 600L else 0L)
            },
            Arcade.Option("EDITAR LAYOUT", Arcade.CYAN) { openEditor() },
            Arcade.Option("TROCAR LAYOUT", Arcade.CYAN) { chooseLayout() },
            Arcade.Option("SUSPENDER / DESLIGAR O PC", Arcade.PINK) { ui.postDelayed({ showPowerMenu() }, 150) },
            Arcade.Option("SAIR DO JOGO", Arcade.RED) { showSummaryAndExit() },
            Arcade.Option("VOLTAR AO JOGO", Arcade.WHITE) {},
        ), onDismiss = { hideSystemBars() })
    }

    /** Suspender, desligar ou reiniciar o PC pelo celular. */
    private fun showPowerMenu() {
        Arcade.dialog(this, "ENERGIA DO PC",
            "SUSPENDER: o PC \"dorme\" gastando pouca energia e liga de novo em segundos — inclusive pelo celular, " +
                "na rede de casa (segure o PC na lista e toque em LIGAR O PC).\n\n" +
                "DESLIGAR: desliga de vez. Para ligar de novo pelo celular, o PC precisa ter o Wake-on-LAN ativado " +
                "(veja AJUDA E DICAS); senão, só no botão do PC.",
            options = listOf(
                Arcade.Option("SUSPENDER (RECOMENDADO)", Arcade.GREEN) { powerAndExit("suspender") },
                Arcade.Option("DESLIGAR", Arcade.RED) { powerAndExit("desligar") },
                Arcade.Option("REINICIAR", Arcade.YELLOW) { powerAndExit("reiniciar") },
                Arcade.Option("VOLTAR AO JOGO", Arcade.WHITE) {},
            ), onDismiss = { hideSystemBars() })
    }

    @Volatile private var powerSent = false

    private fun powerAndLeave(action: String) {
        client?.power(action)
        ui.postDelayed({ client?.power(action) }, 300)
        Toast.makeText(this, when (action) {
            "suspender" -> "PC suspenso. Para ligar: botão ENERGIA > LIGAR O PC."
            "desligar" -> "Desligando o PC..."
            else -> "Reiniciando o PC..."
        }, Toast.LENGTH_LONG).show()
        exiting = true
        ui.postDelayed({ finish() }, 900)
    }

    private fun powerAndExit(action: String) {
        client?.power(action)
        ui.postDelayed({ client?.power(action) }, 300)  // UDP pode perder: manda de novo
        Toast.makeText(this, when (action) {
            "suspender" -> "Suspendendo o PC..."
            "desligar" -> "Desligando o PC..."
            else -> "Reiniciando o PC..."
        }, Toast.LENGTH_LONG).show()
        closeAsked = true
        ui.postDelayed({ showSummaryAndExit() }, 900)
    }

    /** Wi-Fi 2,4 GHz? (o celular pode trocar de faixa no meio do jogo: conferido a cada 3 s) */
    @Suppress("DEPRECATION")
    private fun onSlowWifi(): Boolean {
        val cm = getSystemService(CONNECTIVITY_SERVICE) as android.net.ConnectivityManager
        val caps = cm.getNetworkCapabilities(cm.activeNetwork) ?: return false
        if (!caps.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI)) return false
        val wm = applicationContext.getSystemService(WIFI_SERVICE) as? WifiManager ?: return false
        val mhz = wm.connectionInfo?.frequency ?: 0
        return mhz in 1..4899
    }

    private val wifiCheck = object : Runnable {
        override fun run() {
            client?.let { c ->
                val slow = onSlowWifi()
                if (slow != c.slowWifi) {
                    c.slowWifi = slow
                    cachedConnection = null  // o resumo mostra a faixa atual
                }
            }
            ui.postDelayed(this, 3000)
        }
    }

    /** Com a localização ligada o celular faz varreduras de Wi-Fi que travam a conexão (picos de 1 s no ping). */
    private fun warnIfLocationOn() {
        if (Build.VERSION.SDK_INT < 28) return
        val lm = getSystemService(LOCATION_SERVICE) as? android.location.LocationManager ?: return
        if (lm.isLocationEnabled)
            Toast.makeText(this, "Dica: desligue a LOCALIZAÇÃO do celular. Ela faz o Wi-Fi dar travadas durante o jogo.",
                Toast.LENGTH_LONG).show()
    }

    /** Troca entre controle (botões na tela) e mouse/teclado. */
    private fun setMouseMode(on: Boolean) {
        if (mouseMode && !on) mouseView.releaseAll()
        if (!on && keyboard.isOpen) keyboard.close()
        mouseMode = on
        prefs.edit().putBoolean("mouse_mode", on).apply()
        mouseView.visibility = if (on) View.VISIBLE else View.GONE
        controls.visibility = if (on) View.GONE else View.VISIBLE
        if (on) { touchState = GamepadState(); sendMergedInput() }
        client?.cursorWanted = on
        fitVideo()
    }

    private fun openEditor() {
        if (editor != null) return
        if (mouseMode) setMouseMode(false)
        statsText.visibility = View.GONE
        editor = LayoutEditor(this, controls, root, currentLayout,
            onExit = { l ->
                currentLayout = l
                editor = null
                applyPrefs()
                hideSystemBars()
            },
            onDialogClosed = { hideSystemBars() },
        ).also { it.start() }
    }

    // ---- biblioteca de jogos ----

    private fun setupLibrary(c: StreamClient) {
        c.onConnected = { ui.post { if (!libraryShownOnce) { libraryShownOnce = true; showLibrary() } } }
        c.onLibrary = { list -> ui.post { onLibraryList(list) } }
        c.onCover = { id, bytes ->
            ui.post {
                library?.coverArrived(id, bytes)
                if (coverPending == id) { coverPending = null; nextCover() }
            }
        }
        c.onHostInfo = { info ->
            // Guarda as placas de rede do PC: com elas o celular consegue ligar o PC depois (Wake-on-LAN).
            val macs = info.getOrNull(5)?.split(',')?.filter { it.length == 17 }.orEmpty()
            val ip6s = info.getOrNull(6)?.split(',')?.filter { it.contains(':') }.orEmpty()
            val id = intent.getStringExtra(EXTRA_PC_ID)
            if (macs.isNotEmpty() && id != null) PcStore(this).setWake(id, macs, ip6s)
            // Aberto só para mandar um comando de energia (botão ENERGIA da tela inicial): manda e sai.
            intent.getStringExtra(EXTRA_POWER)?.let { action ->
                if (!powerSent) {
                    powerSent = true
                    ui.post { powerAndLeave(action) }
                }
            }
        }
        c.onLaunchResult = { ok, msg ->
            ui.post {
                if (!launchAnswered && !ok) Toast.makeText(this, "Não consegui abrir o jogo: $msg", Toast.LENGTH_LONG).show()
                launchAnswered = true
            }
        }
    }

    private fun showLibrary() {
        if (editor != null || exiting) return
        val ov = library ?: LibraryOverlay(this) { g -> pickGame(g) }.also {
            library = it
            root.addView(it, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))
        }
        ov.visibility = View.VISIBLE
        ov.setGames(null)
        libListReceived = false
        requestLibrary(0)
    }

    /** Pede a lista ao PC; repete se não chegar (UDP pode perder pacotes). */
    private fun requestLibrary(attempt: Int) {
        if (libListReceived || library?.visibility != View.VISIBLE) return
        if (attempt >= 6) {
            library?.setStatus("O PC NÃO MANDOU A LISTA. ATUALIZE O PROGRAMA DO PC.")
            return
        }
        client?.requestLibrary()
        ui.postDelayed({ requestLibrary(attempt + 1) }, 1500)
    }

    private fun onLibraryList(list: List<StreamClient.GameEntry>) {
        val ov = library ?: return
        if (libListReceived) return
        libListReceived = true
        ov.setGames(list)
        coverQueue.clear()
        coverQueue.addAll(ov.missingCovers())
        coverPending = null
        nextCover()
    }

    /** Baixa as capas que faltam, uma por vez (cada uma tem ~100 KB). */
    private fun nextCover() {
        if (coverPending != null) return
        val g = coverQueue.removeFirstOrNull() ?: return
        coverPending = g.id
        client?.requestCover(g.id)
        ui.postDelayed({
            if (coverPending == g.id) { coverPending = null; nextCover() }  // não chegou: segue para a próxima
        }, 5000)
    }

    /** Escolheu um jogo (null = só usar a tela do PC). */
    private fun pickGame(g: StreamClient.GameEntry?) {
        library?.visibility = View.GONE
        hideSystemBars()
        if (g == null) return
        currentGameId = g.id
        currentGameName = g.name.uppercase()
        closeAsked = false
        launchAnswered = false
        client?.launchGame(g.id)
        ui.postDelayed({ if (!launchAnswered) client?.launchGame(g.id) }, 2000)
        Toast.makeText(this, "Abrindo ${g.name}...", Toast.LENGTH_SHORT).show()

        // Layout dos botões: o que este jogo usou da última vez; se nunca escolheu, pergunta.
        val store = LayoutStore(this)
        val remembered = prefs.getString("game_layout_${g.id}", null)
        if (remembered != null) {
            currentLayout = store.get(remembered)
            controls.setLayout(currentLayout)
        } else if (store.all().isNotEmpty()) {
            chooseLayout()
        }
    }

    private fun chooseLayout() {
        val store = LayoutStore(this)
        val all = listOf(ControlLayout.default()) + store.all().filter { it.name != ControlLayout.DEFAULT_NAME }
        Arcade.dialog(this, "TROCAR LAYOUT", options = all.map { l ->
            Arcade.Option(l.name, if (l.name == currentLayout.name) Arcade.CYAN else Arcade.WHITE) {
                currentLayout = l
                controls.setLayout(l)
                store.lastUsed = l.name
                // lembra este layout para o jogo aberto
                currentGameId?.let { prefs.edit().putString("game_layout_$it", l.name).apply() }
            }
        } + Arcade.Option("VOLTAR", Arcade.DIM) {}, onDismiss = { hideSystemBars() })
    }

    // ---- resumo da sessão ----

    private var inputsSentTotal = 0L
    private var exiting = false

    /** Gera o resumo e guarda para aparecer também na tela inicial. */
    private fun saveSummary(): String? {
        if (stats.framesDecoded.get() == 0L) return null
        val sent = inputsSentTotal + (client?.inputsSent?.get() ?: 0L)
        val text = stats.buildSessionSummary(connectionText(), phoneText(), pcText(), sent)
        prefs.edit().putString("last_summary", text).apply()
        return text
    }

    // ---- dados do resumo (sem IP: o resumo é feito para ser compartilhado) ----

    private var cachedConnection: String? = null

    @Suppress("DEPRECATION")
    private fun connectionText(): String {
        cachedConnection?.let { return it }
        val cm = getSystemService(CONNECTIVITY_SERVICE) as android.net.ConnectivityManager
        val caps = cm.getNetworkCapabilities(cm.activeNetwork)
        val cell = caps?.hasTransport(android.net.NetworkCapabilities.TRANSPORT_CELLULAR) == true
        val wifi = caps?.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI) == true
        var band = ""
        if (wifi) {
            val wm = applicationContext.getSystemService(WIFI_SERVICE) as? WifiManager
            val mhz = wm?.connectionInfo?.frequency ?: 0
            band = when {
                mhz >= 5925 -> " 6 GHz"
                mhz >= 4900 -> " 5 GHz"
                mhz > 0 -> " 2,4 GHz"
                else -> ""
            }
        }
        val how = when {
            cell -> "dados móveis"
            wifi -> "Wi-Fi$band"
            else -> "rede desconhecida"
        }
        val remote = client?.isRemote ?: intent.getBooleanExtra(EXTRA_REMOTE, false)
        return (if (remote) "pela internet ($how)" else "rede de casa ($how)").also { cachedConnection = it }
    }

    private fun phoneText(): String {
        val dm = resources.displayMetrics
        val w = maxOf(dm.widthPixels, dm.heightPixels)
        val h = minOf(dm.widthPixels, dm.heightPixels)
        val soc = if (Build.VERSION.SDK_INT >= 31 && Build.SOC_MODEL != Build.UNKNOWN) " · chip ${Build.SOC_MODEL}" else ""
        return "${Auth.deviceName()} · Android ${Build.VERSION.RELEASE}$soc · tela ${w}x$h (até ${maxRefreshHz.toInt()} Hz)"
    }

    private var lastPcText: String? = null

    private fun pcText(): String {
        val i = client?.hostInfo
        if (i == null || i.size < 5) return lastPcText ?: "(o programa do PC não mandou os dados — versão antiga?)"
        return "${i[0]} · ${i[1]} · encoder ${i[2]} · ${i[4]}".also { lastPcText = it }
    }

    private fun showSummaryAndExit() {
        if (exiting) return
        // Abriu um jogo pelo celular? Pergunta se fecha ele no PC.
        val gid = currentGameId
        if (gid != null && !closeAsked) {
            Arcade.dialog(this, "FECHAR ${currentGameName ?: "O JOGO"} NO PC?",
                "Se não fechar, o jogo continua aberto no PC e dá para voltar depois de onde parou.",
                options = listOf(
                    Arcade.Option("SIM, FECHAR O JOGO", Arcade.RED) {
                        closeAsked = true
                        client?.closeGame(gid)
                        ui.postDelayed({ client?.closeGame(gid); showSummaryAndExit() }, 400)
                    },
                    Arcade.Option("NÃO, DEIXAR ABERTO", Arcade.GREEN) { closeAsked = true; showSummaryAndExit() },
                    Arcade.Option("VOLTAR AO JOGO", Arcade.WHITE) {},
                ), onDismiss = { hideSystemBars() })
            return
        }
        val text = saveSummary()
        exiting = true
        if (text == null) { finish(); return }
        stopStreaming()
        Arcade.dialog(this, "GAME OVER · RESUMO", text, options = listOf(
            Arcade.Option("COMPARTILHAR", Arcade.CYAN) { Arcade.shareText(this, text) },
            Arcade.Option("FECHAR", Arcade.YELLOW) {},
        ), monospaceMessage = true, onDismiss = { finish() })
    }

    @Deprecated("Usamos o botão voltar para mostrar o resumo antes de sair")
    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        if (library?.visibility == View.VISIBLE) { pickGame(null); return }
        if (keyboard.isOpen) { keyboard.close(); return }
        val ed = editor
        if (ed != null) { ed.exit(); return }
        showSummaryAndExit()
    }

    override fun onResume() {
        super.onResume()
        hideSystemBars()
        inputManager.registerInputDeviceListener(padListener, ui)
        PhysicalGamepad.connectedName()?.let { onPadConnected(it) }
    }

    override fun onPause() {
        inputManager.unregisterInputDeviceListener(padListener)
        pad.reset()
        if (mouseMode) mouseView.releaseAll()
        if (keyboard.isOpen) keyboard.close()
        super.onPause()
    }

    // ---- ciclo de vida da superfície de vídeo ----

    override fun surfaceCreated(holder: SurfaceHolder) {
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                holder.surface.setFrameRate(maxRefreshHz, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)
            } catch (_: Exception) {}
        }
        startStreaming(holder)
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        stopStreaming()
    }

    private fun startStreaming(holder: SurfaceHolder) {
        acquireWifiLock()
        val dec = VideoDecoder(holder.surface, stats) { w, h ->
            ui.post {
                videoW = w
                videoH = h
                fitVideo()
            }
        }
        decoder = dec
        audio = AudioPlayer(stats).also { it.start() }
        // Chaves lidas na hora (podem ter mudado: o primeiro acesso troca a chave do QR pela chave do celular).
        val pcId = intent.getStringExtra(EXTRA_PC_ID) ?: ""
        val store = PcStore(this)
        val pc = store.get(pcId)
        val creds = Credentials(
            deviceId = Auth.deviceId(this),
            deviceName = Auth.deviceName(),
            deviceKey = Auth.fromHex(pc?.deviceKey),
            pairKey = Auth.fromHex(pc?.pairKey),
        )
        client = StreamClient(
            intent.getStringArrayListExtra(EXTRA_TARGETS)
                ?: listOf("$host:${intent.getIntExtra(EXTRA_PORT, Protocol.DEFAULT_PORT)}"),
            intent.getBooleanExtra(EXTRA_REMOTE, false),
            dec, audio, stats, creds,
            onPaired = { keyHex -> store.setDeviceKey(pcId, keyHex) },
            onAuthFailed = { msg ->
                store.clearKeys(pcId)
                ui.post { Toast.makeText(this, msg, Toast.LENGTH_LONG).show(); finish() }
            },
            onError = { msg -> ui.post { Toast.makeText(this, msg, Toast.LENGTH_LONG).show(); finish() } },
        ).also {
            setupLibrary(it)
            it.cursorWanted = mouseMode
            it.slowWifi = onSlowWifi()
            it.onCursorPos = { vis, id, x, y -> mouseView.pcCursor(vis, id, x, y) }
            it.onCursorShape = { id, w, h, hx, hy, px -> mouseView.pcCursorShape(id, w, h, hx, hy, px) }
            it.start()
        }
        applyPrefs()

        lastStatsUs = Protocol.nowUs()
        ui.post(statsUpdater)
    }

    private fun stopStreaming() {
        ui.removeCallbacks(statsUpdater)
        if (!exiting) saveSummary()
        inputsSentTotal += client?.inputsSent?.get() ?: 0L
        client?.stop()
        client = null
        audio?.stop()
        audio = null
        decoder?.release()
        decoder = null
        wifiLock?.let { if (it.isHeld) it.release() }
        wifiLock = null
    }

    override fun onDestroy() {
        ui.removeCallbacks(wifiCheck)
        stopStreaming()
        super.onDestroy()
    }

    // ---- Wi-Fi em modo baixa latência (desliga a economia de energia do Wi-Fi enquanto joga) ----

    @Suppress("DEPRECATION")
    private fun acquireWifiLock() {
        val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager ?: return
        val mode = if (Build.VERSION.SDK_INT >= 29) WifiManager.WIFI_MODE_FULL_LOW_LATENCY
        else WifiManager.WIFI_MODE_FULL_HIGH_PERF
        wifiLock = wm.createWifiLock(mode, "BaseGamer").apply {
            setReferenceCounted(false)
            acquire()
        }
    }

    // ---- layout: mantém a proporção do vídeo (barras pretas nas laterais se precisar) ----

    private fun fitVideo() {
        val rw = root.width
        val rh = root.height
        if (rw == 0 || rh == 0 || videoW == 0 || videoH == 0) return
        // O PC manda 16:9; a tela do celular é mais comprida (ex.: 20:9). Três jeitos de encaixar:
        //  - "fit": imagem inteira, com faixas pretas dos lados;
        //  - "stretch": estica até as bordas (a imagem fica um pouco mais larga, nada é cortado);
        //  - "zoom": preenche sem esticar, cortando um pouco em cima e embaixo.
        val sx = rw.toFloat() / videoW
        val sy = rh.toFloat() / videoH
        val (w, h) = when (videoFit) {
            "stretch" -> rw to rh
            "zoom" -> maxOf(sx, sy).let { (videoW * it).toInt() to (videoH * it).toInt() }
            else -> minOf(sx, sy).let { (videoW * it).toInt() to (videoH * it).toInt() }
        }
        val lp = surfaceView.layoutParams as FrameLayout.LayoutParams
        if (lp.width != w || lp.height != h) {
            surfaceView.layoutParams = FrameLayout.LayoutParams(w, h, Gravity.CENTER)
        }
        // O mouse precisa saber onde a imagem do PC ficou na tela (para o cursor e o toque direto).
        val l = (rw - w) / 2f
        val t = (rh - h) / 2f
        if (::mouseView.isInitialized) mouseView.setVideoRect(l, t, l + w, t + h, videoW, videoH)
    }

    @Suppress("DEPRECATION")
    private fun hideSystemBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            window.insetsController?.let {
                it.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
                it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            window.decorView.systemUiVisibility = (View.SYSTEM_UI_FLAG_FULLSCREEN
                    or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                    or View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    or View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                    or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN)
        }
    }

    // ---- estatísticas na tela, atualizadas a cada 0,5 s ----

    private val statsUpdater = object : Runnable {
        override fun run() {
            val now = Protocol.nowUs()
            val secs = (now - lastStatsUs) / 1e6
            val bytes = stats.bytesReceived.get()
            val frames = stats.framesDecoded.get()
            val fps = if (secs > 0) (frames - lastFrames) / secs else 0.0
            val mbps = if (secs > 0) (bytes - lastBytes) * 8 / secs / 1e6 else 0.0
            lastStatsUs = now; lastBytes = bytes; lastFrames = frames

            val ping = stats.pingUs
            stats.displayHz = currentDisplay()?.refreshRate ?: 0f
            val pc = stats.pc.take()
            val net = stats.network.take()
            val dec = stats.decode.take()
            val total = stats.total.take()
            fun ms(x: Stats.Summary?) = if (x == null) "-" else String.format(Locale.US, "%.1f", x.avgMs)

            val sb = StringBuilder()
            sb.append("Base Gamer · fase 4\n")
            sb.append("PC: ").append(client?.connectedTo ?: host)
            if (stats.videoWidth > 0) sb.append("  |  ").append(stats.videoWidth).append('x').append(stats.videoHeight)
            sb.append(String.format(Locale.US, "  |  tela %.0f Hz\n", stats.displayHz))
            sb.append(String.format(Locale.US, "FPS: %.1f  |  %.1f Mbps", fps, mbps))
            sb.append(if (ping >= 0) String.format(Locale.US, "  |  ping %.1f ms\n", ping / 1000.0) else "  |  ping -\n")
            sb.append("Etapas (média, ms): PC ").append(ms(pc))
                .append("  →  Rede ").append(ms(net))
                .append("  →  Decoder ").append(ms(dec)).append('\n')
            if (total != null) {
                sb.append(String.format(Locale.US, "TOTAL captura→decodificado: %.1f ms (min %.1f / max %.1f)\n",
                    total.avgMs, total.minMs, total.maxMs))
            } else {
                sb.append("TOTAL captura→decodificado: -\n")
            }
            val ab = stats.audioBuffer.take()
            sb.append("Áudio: ").append(if (ab != null) "buffer ${ms(ab)} ms" else "sem som")
                .append("  |  perdidos ").append(stats.audioLost.get())
                .append("  |  pulados ").append(stats.audioDropped.get()).append('\n')
            val sent = client?.inputsSent?.get() ?: 0L
            val cmdRate = if (secs > 0) (sent - lastInputsSent) / secs else 0.0
            lastInputsSent = sent
            sb.append(String.format(Locale.US, "Comandos enviados: %.0f/s\n", cmdRate))
            sb.append("Frames perdidos: ").append(stats.framesLost.get())
                .append("  |  pedidos de keyframe: ").append(stats.keyframeRequests.get()).append('\n')
            sb.append("Vídeo: ").append(stats.codecName).append("  |  Decoder: ").append(stats.decoderName)
                .append(if (stats.decoderLowLatency) " (baixa latência: sim)" else " (baixa latência: não declarada)")
            if (frames == 0L) sb.append("\n\nAguardando vídeo do PC... (o Base Gamer Host está aberto?)")
            statsText.text = sb.toString()
            ui.postDelayed(this, 500)
        }
    }

    companion object {
        const val EXTRA_HOST = "host"
        const val EXTRA_PORT = "port"
        const val EXTRA_NAME = "name"
        const val EXTRA_PC_ID = "pc_id"
        /** Nome do layout de controles escolhido antes de jogar. */
        const val EXTRA_LAYOUT = "layout"
        /** Lista de "ip:porta" para tentar em ordem (casa primeiro, depois fora de casa). */
        const val EXTRA_TARGETS = "targets"
        /** true = fora de casa: acha o PC pelo ponto de encontro antes de conectar. */
        const val EXTRA_REMOTE = "remote"
        /** Só manda um comando de energia ("suspender" | "desligar" | "reiniciar") e fecha. */
        const val EXTRA_POWER = "power"
    }
}
