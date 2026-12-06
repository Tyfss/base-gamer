package com.basegamer.client

import android.util.Log
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.SocketTimeoutException

/** Chaves deste celular para um PC salvo. [deviceKey] tem prioridade; sem ela usa a [pairKey] do QR code. */
class Credentials(
    val deviceId: String,
    val deviceName: String,
    val deviceKey: ByteArray?,
    val pairKey: ByteArray?,
)

/**
 * Conversa com o Base Gamer Host via UDP:
 *  - antes de tudo, a autenticação (Auth.kt): sem ela o PC ignora qualquer comando;
 *  - thread de recepção: junta os pacotes de vídeo e entrega cada frame ao decoder;
 *  - thread de controle: manda HELLO (1 s), PING (0,5 s) e pedidos de keyframe.
 */
class StreamClient(
    /** Endereços para tentar, em ordem ("ip:porta"): os da rede de casa e o de fora de casa. Fica o que responder. */
    private val targets: List<String>,
    /** Fora de casa: antes de conectar, acha o PC pelo ponto de encontro (Rendezvous.kt). */
    private val remote: Boolean,
    private val decoder: VideoDecoder,
    private val audio: AudioPlayer?,
    private val stats: Stats,
    private val credentials: Credentials,
    /** Primeiro acesso deu certo: o PC entregou a chave própria deste celular (hex) para guardar. */
    private val onPaired: (String) -> Unit,
    /** O PC recusou as chaves: o celular foi removido lá ou o QR code foi trocado. */
    private val onAuthFailed: (String) -> Unit,
    private val onError: (String) -> Unit,
) {
    @Volatile private var signer: MessageSigner? = null
    @Volatile private var inputCipher: InputCipher? = null
    @Volatile private var opener: PacketOpener? = null
    @Volatile private var running = false
    /** Pede (ou não) o som do PC; vai junto em cada HELLO. */
    @Volatile var audioEnabled = true
    /** Pede vídeo em HEVC (só se o celular tiver decoder HEVC); vai junto em cada HELLO. */
    @Volatile var hevcEnabled = false
    @Volatile private var keyframeNeeded = true
    @Volatile private var socket: DatagramSocket? = null
    private var host: InetAddress? = null
    private var port = Protocol.DEFAULT_PORT
    private var candidates: List<java.net.InetSocketAddress> = emptyList()
    /** Endereço que respondeu (para o resumo da sessão). */
    @Volatile var connectedTo: String = targets.firstOrNull() ?: ""
        private set
    private val threads = java.util.concurrent.CopyOnWriteArrayList<Thread>()

    // Controle: o estado mais recente e um sinal para a thread de envio acordar na hora.
    private val inputLock = Object()
    @Volatile private var inputState = GamepadState()
    private var inputDirty = false
    val inputsSent = java.util.concurrent.atomic.AtomicLong()

    // Boletim da rede (qualidade adaptativa): acumulado entre um envio e outro (a cada 250 ms).
    private val reportLock = Any()
    private var repLost = 0
    private var repReceived = 0
    private var repNetSum = 0L
    private var repNetCount = 0
    private var repNetMin = Long.MAX_VALUE
    private var repNetMax = 0L

    // Sincronização de relógio: usamos a medição com o menor ping dos últimos 10 s (a mais precisa).
    private var bestRttUs = Long.MAX_VALUE
    private var bestRttSinceUs = 0L

    // ---------------- biblioteca de jogos ----------------

    /** Um jogo do PC. [coverKey] vazio = sem capa; muda quando a capa muda (o celular guarda as capas). */
    class GameEntry(val id: String, val name: String, val source: String, val coverKey: String)

    /** Primeira conexão com o PC deu certo (chamado na thread de rede). */
    @Volatile var onConnected: (() -> Unit)? = null
    @Volatile var onLibrary: ((List<GameEntry>) -> Unit)? = null
    @Volatile var onCover: ((String, ByteArray) -> Unit)? = null
    @Volatile var onLaunchResult: ((Boolean, String) -> Unit)? = null
    /** Dados do PC (placa, processador, encoder, codec, Windows, endereços físicos para ligar o PC). */
    @Volatile var onHostInfo: ((List<String>) -> Unit)? = null

    // ---------------- mouse e teclado ----------------
    /** Modo mouse ligado: o PC passa a mandar a posição e o desenho do cursor. */
    @Volatile var cursorWanted = false
    /** Celular num Wi-Fi 2,4 GHz (mais lento e com mais interferência). */
    @Volatile var slowWifi = false
    /** Dados do PC para o resumo: placa, processador, encoder, formato, Windows (null = ainda não chegou). */
    @Volatile var hostInfo: List<String>? = null
    /** Conectado pela internet (fora de casa)? */
    val isRemote: Boolean get() = remote
    /** Cursor do PC: visível, id do desenho, x e y de 0 a 65535 na imagem. Chamado na thread de rede. */
    @Volatile var onCursorPos: ((Boolean, Long, Int, Int) -> Unit)? = null
    /** Desenho do cursor: id, largura, altura, ponta x, ponta y, pixels ARGB. Chamado na thread de rede. */
    @Volatile var onCursorShape: ((Long, Int, Int, Int, Int, IntArray) -> Unit)? = null
    private val shapesHave = HashSet<Long>()
    private val shapeAskedAt = HashMap<Long, Long>()
    private class ShapeParts(val total: Int) {
        val parts = arrayOfNulls<ByteArray>(total)
        var count = 0
    }
    private val shapeParts = HashMap<Long, ShapeParts>()

    private val mouseLock = Object()
    private var mButtons = 0
    private var mDx = 0
    private var mDy = 0
    private var mWheel = 0
    private var mHwheel = 0
    private var mAbs = false
    private var mAx = 0
    private var mAy = 0
    private var mDirty = false

    /**
     * Mouse: [buttons] é o estado (bit0 esq, bit1 dir, bit2 meio). dx/dy/roda somam até o próximo envio.
     * [absolute]: leva o cursor para ax/ay (0..65535 na imagem). Não bloqueia.
     */
    fun mouse(buttons: Int, dx: Int = 0, dy: Int = 0, wheel: Int = 0, hwheel: Int = 0,
              absolute: Boolean = false, ax: Int = 0, ay: Int = 0) {
        synchronized(mouseLock) {
            mButtons = buttons
            mDx += dx; mDy += dy; mWheel += wheel; mHwheel += hwheel
            if (absolute) { mAbs = true; mAx = ax; mAy = ay }
            mDirty = true
            mouseLock.notifyAll()
        }
    }

    private val keyLock = Object()
    private val keyEvents = ArrayDeque<Long>()  // id << 32 | tipo << 16 | código
    private var keyNextId = 1
    private var keyDirty = false

    /** Teclado: [kind] 0 = desce, 1 = sobe, 2 = caractere, 3 = toca a tecla; [code] = tecla do Windows ou caractere. */
    fun key(kind: Int, code: Int) {
        synchronized(keyLock) {
            val id = keyNextId and 0xFFFF
            keyNextId++
            keyEvents.addLast((id.toLong() shl 32) or ((kind.toLong() and 0xFF) shl 16) or (code.toLong() and 0xFFFF))
            while (keyEvents.size > 16) keyEvents.removeFirst()
            keyDirty = true
            keyLock.notifyAll()
        }
    }

    private val libSender = java.util.concurrent.Executors.newSingleThreadExecutor()
    private var listChunks: Array<ByteArray?> = emptyArray()
    private class CoverParts(val total: Int, val size: Int) {
        val parts = arrayOfNulls<ByteArray>(total)
        var count = 0
    }
    private val covers = HashMap<String, CoverParts>()

    fun requestLibrary() = sendLib(Protocol.MSG_LIB_REQUEST, "")
    fun requestCover(id: String) = sendLib(Protocol.MSG_COVER_REQUEST, id)
    fun launchGame(id: String) = sendLib(Protocol.MSG_LAUNCH, id)
    fun closeGame(id: String) = sendLib(Protocol.MSG_CLOSE_GAME, id)
    /** Traz a janela do jogo para a frente no PC (alguns jogos só leem o controle com a janela em foco). */
    fun focusGame(id: String) = sendLib(Protocol.MSG_FOCUS_GAME, id)
    /** Atalho de teclado no PC ("altenter" = tela cheia / janela). */
    fun sendKeys(combo: String) = sendLib(Protocol.MSG_KEYS, combo)
    /** Suspender, desligar ou reiniciar o PC ("suspender" | "desligar" | "reiniciar"). */
    fun power(action: String) = sendLib(Protocol.MSG_POWER, action)

    /** Mensagem da biblioteca: [tipo][tamanho][id][2 bytes de folga] + assinatura. Enviada fora da tela (rede). */
    private fun sendLib(type: Byte, id: String) {
        val idBytes = id.toByteArray(Charsets.UTF_8)
        if (idBytes.size > 200) return
        try {
            libSender.execute {
                val sig = signer ?: return@execute
                val dest = host ?: return@execute
                val sock = socket ?: return@execute
                val body = maxOf(4, 2 + idBytes.size)
                val msg = ByteArray(body + Protocol.MAC_TRAILER_SIZE)
                msg[0] = type
                msg[1] = idBytes.size.toByte()
                System.arraycopy(idBytes, 0, msg, 2, idBytes.size)
                val n = sig.sign(msg, body)
                try { sock.send(DatagramPacket(msg, n, dest, port)) } catch (_: Exception) {}
            }
        } catch (_: java.util.concurrent.RejectedExecutionException) {}
    }

    private fun onLibPacket(p: ByteArray, len: Int) {
        when (p[0]) {
            Protocol.MSG_LIB_LIST -> {
                if (len < 5) return
                val seq = Protocol.u16(p, 1)
                val total = Protocol.u16(p, 3)
                if (total == 0 || seq >= total) return
                if (listChunks.size != total) listChunks = arrayOfNulls(total)
                listChunks[seq] = p.copyOfRange(5, len)
                if (listChunks.all { it != null }) {
                    val text = String(listChunks.fold(ByteArray(0)) { acc, b -> acc + b!! }, Charsets.UTF_8)
                    listChunks = emptyArray()
                    val games = text.split('\n').mapNotNull { line ->
                        val f = line.split('\t')
                        if (f.size < 4 || f[0].isEmpty()) null else GameEntry(f[0], f[1], f[2], f[3])
                    }
                    onLibrary?.invoke(games)
                }
            }
            Protocol.MSG_COVER -> {
                if (len < 2) return
                val idLen = p[1].toInt() and 0xFF
                val h = 2 + idLen
                if (len < h + 8) return
                val id = String(p, 2, idLen, Charsets.UTF_8)
                val seq = Protocol.u16(p, h)
                val total = Protocol.u16(p, h + 2)
                val size = Protocol.u32(p, h + 4).toInt()
                if (total == 0 || seq >= total || size <= 0 || size > 2_000_000) return
                var c = covers[id]
                if (c == null || c.total != total || c.size != size) { c = CoverParts(total, size); covers[id] = c }
                if (c.parts[seq] == null) {
                    c.parts[seq] = p.copyOfRange(h + 8, len)
                    c.count++
                }
                if (c.count == total) {
                    covers.remove(id)
                    val out = ByteArray(size)
                    var off = 0
                    for (part in c.parts) {
                        val n = minOf(part!!.size, size - off)
                        System.arraycopy(part, 0, out, off, n)
                        off += n
                    }
                    if (off == size) onCover?.invoke(id, out)
                }
            }
            Protocol.MSG_LAUNCH_RESULT -> {
                if (len < 2) return
                onLaunchResult?.invoke(p[1].toInt() == 0, String(p, 2, len - 2, Charsets.UTF_8))
            }
            Protocol.MSG_HOST_INFO -> {
                val info = String(p, 1, len - 1, Charsets.UTF_8).split('\t')
                hostInfo = info
                onHostInfo?.invoke(info)
            }
            Protocol.MSG_CURSOR_POS -> {
                if (len < 10) return
                val visible = p[1].toInt() != 0
                val id = Protocol.u32(p, 2)
                if (visible && id != 0L && id !in shapesHave) {
                    // Ainda não tem esse desenho: pede ao PC (de novo a cada 300 ms até chegar).
                    val now = System.currentTimeMillis()
                    if (now - (shapeAskedAt[id] ?: 0L) > 300) {
                        shapeAskedAt[id] = now
                        sendLib(Protocol.MSG_CURSOR_SHAPE_REQUEST, id.toString())
                    }
                }
                onCursorPos?.invoke(visible, id, Protocol.u16(p, 6), Protocol.u16(p, 8))
            }
            Protocol.MSG_CURSOR_SHAPE -> {
                if (len < 14) return
                val id = Protocol.u32(p, 2)
                val w = p[6].toInt() and 0xFF
                val h = p[7].toInt() and 0xFF
                val seq = Protocol.u16(p, 10)
                val total = Protocol.u16(p, 12)
                if (id in shapesHave || w == 0 || h == 0 || total == 0 || seq >= total) return
                var c = shapeParts[id]
                if (c == null || c.total != total) { c = ShapeParts(total); shapeParts[id] = c }
                if (c.parts[seq] == null) { c.parts[seq] = p.copyOfRange(14, len); c.count++ }
                if (c.count < total) return
                shapeParts.remove(id)
                val bytes = c.parts.fold(ByteArray(0)) { acc, b -> acc + b!! }
                if (bytes.size < w * h * 4) return
                val argb = IntArray(w * h) { i ->
                    val o = i * 4
                    ((bytes[o + 3].toInt() and 0xFF) shl 24) or ((bytes[o + 2].toInt() and 0xFF) shl 16) or
                        ((bytes[o + 1].toInt() and 0xFF) shl 8) or (bytes[o].toInt() and 0xFF)
                }
                shapesHave += id
                onCursorShape?.invoke(id, w, h, p[8].toInt() and 0xFF, p[9].toInt() and 0xFF, argb)
            }
        }
    }

    fun start() {
        running = true
        threads += Thread({ receiveLoop() }, "BG-receive").apply { priority = Thread.MAX_PRIORITY; start() }
    }

    /** Chamado pela tela de controles a cada mudança. Não bloqueia: só acorda a thread de envio. */
    fun updateInput(state: GamepadState) {
        synchronized(inputLock) {
            inputState = state
            inputDirty = true
            inputLock.notifyAll()
        }
    }

    fun stop() {
        running = false
        libSender.shutdownNow()
        synchronized(inputLock) { inputLock.notifyAll() }
        synchronized(mouseLock) { mouseLock.notifyAll() }
        synchronized(keyLock) { keyLock.notifyAll() }
        socket?.close()
        threads.forEach { it.join(500) }
        threads.clear()
    }

    private fun receiveLoop() {
        try { android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY) } catch (_: Exception) {}
        try {
            candidates = targets.mapNotNull { t ->
                val i = t.lastIndexOf(':')
                val h = if (i > 0) t.substring(0, i) else t
                val p = if (i > 0) t.substring(i + 1).toIntOrNull() ?: Protocol.DEFAULT_PORT else Protocol.DEFAULT_PORT
                try { java.net.InetSocketAddress(InetAddress.getByName(h), p) } catch (_: Exception) { null }
            }
            if (candidates.isEmpty() && !remote) throw java.net.UnknownHostException(targets.joinToString())
            socket = DatagramSocket().apply {
                receiveBufferSize = 4 * 1024 * 1024
                soTimeout = 200
                trafficClass = 0xB8 // marca como tráfego interativo (QoS)
            }
        } catch (e: Exception) {
            onError("Não consegui achar o PC (${targets.joinToString()}): ${e.message}")
            return
        }
        if (remote && !findPcOnInternet()) return
        val sessionKey = authenticate() ?: return
        signer = MessageSigner(sessionKey)
        opener = PacketOpener(sessionKey)
        inputCipher = InputCipher(sessionKey)
        threads += Thread({ controlLoop() }, "BG-control").apply { start() }
        onConnected?.invoke()
        threads += Thread({ inputLoop() }, "BG-input").apply { start() }
        threads += Thread({ mouseLoop() }, "BG-mouse").apply { start() }
        threads += Thread({ keyLoop() }, "BG-keys").apply { start() }

        val sock = socket ?: return
        val buf = ByteArray(2048)
        val plain = ByteArray(2048)  // pacote já decifrado
        val packet = DatagramPacket(buf, buf.size)
        val assembler = FrameAssembler()

        var lastRxMs = System.currentTimeMillis()
        while (running) {
            packet.length = buf.size // obrigatório: receive() encolhe o tamanho do pacote
            try {
                sock.receive(packet)
                lastRxMs = System.currentTimeMillis()
            } catch (e: SocketTimeoutException) {
                // 3 s sem nada do PC (nem a resposta do ping, que vem a cada 0,5 s): o programa do PC
                // reiniciou (ex.: "Aplicar" ou "Gerar novo QR code") e esqueceu a sessão. Autentica de novo.
                if (running && System.currentTimeMillis() - lastRxMs > 3000) {
                    Log.i(TAG, "PC parou de responder; autenticando de novo")
                    if (remote && !findPcOnInternet()) break
                    val key = authenticate() ?: break
                    signer = MessageSigner(key)
                    opener = PacketOpener(key)
                    inputCipher = InputCipher(key)
                    assembler.reset()  // o PC reiniciou: os quadros voltam a contar do zero
                    keyframeNeeded = true
                    lastRxMs = System.currentTimeMillis()
                }
                continue
            } catch (e: Exception) {
                if (running) Log.e(TAG, "Erro de rede", e)
                break
            }
            val rawLen = packet.length
            if (rawLen < 1) continue
            // Só vídeo, áudio e PONG interessam; chegam cifrados e assinados pelo PC.
            val busyStart = System.nanoTime()
            val op = opener ?: continue
            // Vídeo: os pacotes chegam "crus" e o quadro inteiro é decifrado e conferido ao ficar completo.
            // Áudio e PONG: cada pacote vem cifrado e assinado.
            val isVideo = buf[0] == Protocol.MSG_VIDEO || buf[0] == Protocol.MSG_VIDEO_FEC
            val len = if (isVideo) rawLen else op.open(buf, rawLen, plain)
            if (!isVideo) {
                stats.decryptNs.addAndGet(System.nanoTime() - busyStart)
                stats.decryptCount.incrementAndGet()
            }
            if (len < 0) continue
            val data = if (isVideo) buf else plain
            when (data[0]) {
                Protocol.MSG_VIDEO, Protocol.MSG_VIDEO_FEC -> {
                    stats.bytesReceived.addAndGet(rawLen.toLong())
                    val complete = if (data[0] == Protocol.MSG_VIDEO) assembler.add(buf, len) else assembler.addParity(buf, len)
                    if (assembler.recoveredPackets > 0) {
                        stats.fecRecovered.addAndGet(assembler.recoveredPackets.toLong())
                        assembler.recoveredPackets = 0
                    }
                    if (assembler.lossDetected) {
                        assembler.lossDetected = false
                        stats.framesLost.incrementAndGet()
                        keyframeNeeded = true
                        synchronized(reportLock) { repLost++ }
                    }
                    if (complete) {
                        if (assembler.frameRecovered) stats.fecFrames.incrementAndGet()
                        // Medição por etapa (o relógio do PC é convertido com o offset do PING).
                        val now = Protocol.nowUs()
                        stats.addPc(assembler.frameSendUs - assembler.frameCaptureUs)
                        val offset = decoder.clockOffsetUs
                        if (offset != Long.MIN_VALUE) {
                            val net = now + offset - assembler.frameSendUs
                            stats.addNetwork(net)
                            // Para a qualidade adaptativa só contam quadros "normais": keyframes e quadros grandes
                            // (que o PC envia de propósito mais devagar, o pacing) demoram por natureza.
                            val normalFrame = !assembler.frameKeyframe && assembler.frameLength <= PACING_FREE_BYTES
                            if (net in 0L..2_000_000L) synchronized(reportLock) {
                                repReceived++
                                if (normalFrame) {
                                    repNetSum += net; repNetCount++
                                    if (net < repNetMin) repNetMin = net
                                    if (net > repNetMax) repNetMax = net
                                }
                            }
                        }

                        val isKey = assembler.frameKeyframe
                        if (keyframeNeeded && !isKey) {
                            // Sem o frame completo anterior a imagem ficaria corrompida: espera o keyframe.
                            continue
                        }
                        val t0 = System.nanoTime()
                        val flags = (if (isKey) Protocol.FLAG_KEYFRAME else 0) or (if (assembler.frameHevc) Protocol.FLAG_HEVC else 0)
                        val plainLen = op.openFrame(assembler.buffer, assembler.frameLength, assembler.frameId, flags,
                            assembler.frameCaptureUs)
                        stats.decryptNs.addAndGet(System.nanoTime() - t0)
                        stats.frameDecrypts.incrementAndGet()
                        if (plainLen < 0) {
                            Log.w(TAG, "Quadro com etiqueta errada (descartado)")
                            keyframeNeeded = true
                            continue
                        }
                        val ok = decoder.submit(assembler.buffer, plainLen, isKey, assembler.frameCaptureUs, assembler.frameHevc)
                        keyframeNeeded = !ok
                    }
                }
                Protocol.MSG_PONG -> if (len >= 24) onPong(plain)
                Protocol.MSG_AUDIO -> audio?.onPacket(plain, len)
                Protocol.MSG_LIB_LIST, Protocol.MSG_COVER, Protocol.MSG_LAUNCH_RESULT,
                Protocol.MSG_CURSOR_POS, Protocol.MSG_CURSOR_SHAPE, Protocol.MSG_HOST_INFO -> onLibPacket(plain, len)
                else -> {}
            }
            stats.rxBusyNs.addAndGet(System.nanoTime() - busyStart)
        }
    }

    private var lanCandidates: List<java.net.InetSocketAddress>? = null

    /** Usa o ponto de encontro para saber o endereço do PC na internet; ele vira o primeiro a ser tentado. */
    private fun findPcOnInternet(): Boolean {
        val sock = socket ?: return false
        val key = credentials.deviceKey ?: run {
            onAuthFailed("Para jogar fora de casa, conecte uma vez no Wi-Fi de casa (o celular precisa estar autorizado).")
            return false
        }
        val base = lanCandidates ?: candidates.also { lanCandidates = it }
        val r = Rendezvous.find(sock, key) { running }
        if (r.error != null) Log.w(TAG, "Ponto de encontro: ${r.error}")
        lastRendezvousError = r.error
        // O endereço achado pela internet vem primeiro; os conhecidos (ex.: porta aberta no roteador) depois.
        candidates = r.pcs + base
        if (candidates.isEmpty()) {
            onError(r.error ?: "PC não encontrado pela internet.")
            return false
        }
        return true
    }

    @Volatile private var lastRendezvousError: String? = null

    /**
     * Prova para o PC que este celular é autorizado (e confere que o PC é o verdadeiro).
     * Devolve a chave de sessão, ou null (já avisou o motivo).
     */
    private fun authenticate(): ByteArray? {
        val sock = socket ?: return null
        if (candidates.isEmpty()) return null
        var dest = candidates[0].address
        var destPort = candidates[0].port
        val mode = if (credentials.deviceKey != null) 0 else 1
        val key = credentials.deviceKey ?: credentials.pairKey ?: run {
            onAuthFailed("Este PC precisa ser adicionado de novo: leia o QR code que aparece no programa do PC.")
            return null
        }
        val idBytes = credentials.deviceId.toByteArray(Charsets.US_ASCII)
        val nameBytes = credentials.deviceName.toByteArray(Charsets.UTF_8).let { if (it.size > 60) it.copyOf(60) else it }
        val buf = ByteArray(512)
        val rx = DatagramPacket(buf, buf.size)

        /** Espera um pacote do tipo [type] com pelo menos [minLen] bytes, até [timeoutMs]. */
        fun waitFor(type: Byte, minLen: Int, timeoutMs: Long, accept: (Int) -> Boolean): Int {
            val end = System.currentTimeMillis() + timeoutMs
            while (running && System.currentTimeMillis() < end) {
                rx.length = buf.size
                try { sock.receive(rx) } catch (_: SocketTimeoutException) { continue } catch (_: Exception) { return -1 }
                if (rx.address != dest || rx.port != destPort) continue  // só vale a resposta do endereço tentado
                if (rx.length >= minLen && buf[0] == type && accept(rx.length)) return rx.length
            }
            return -1
        }

        // Tenta os endereços alternando (casa, fora de casa...): 4 voltas completas.
        val attempts = maxOf(8, candidates.size * 4)
        for (attempt in 0 until attempts) {
            if (!running) return null
            dest = candidates[attempt % candidates.size].address
            destPort = candidates[attempt % candidates.size].port
            val cn = Auth.randomBytes(Protocol.NONCE_SIZE)
            // AUTH_REQUEST: tipo, versão, id do celular (16), número aleatório (16), modo, tamanho do nome, nome
            val req = ByteArray(36 + nameBytes.size)
            req[0] = Protocol.MSG_AUTH_REQUEST
            req[1] = Protocol.PROTOCOL_VERSION.toByte()
            System.arraycopy(idBytes, 0, req, 2, 16)
            System.arraycopy(cn, 0, req, 18, 16)
            req[34] = mode.toByte()
            req[35] = nameBytes.size.toByte()
            System.arraycopy(nameBytes, 0, req, 36, nameBytes.size)
            try { sock.send(DatagramPacket(req, req.size, dest, destPort)) } catch (_: Exception) {}

            // AUTH_CHALLENGE: tipo, número do PC (16), o nosso de volta (16)
            if (waitFor(Protocol.MSG_AUTH_CHALLENGE, 33, 700) { Auth.sameBytes(buf, 17, cn, 16) } < 0) continue
            val sn = buf.copyOfRange(1, 17)

            val proof = ByteArray(50)
            proof[0] = Protocol.MSG_AUTH_PROOF
            proof[1] = mode.toByte()
            System.arraycopy(idBytes, 0, proof, 2, 16)
            System.arraycopy(Auth.hmac(key, Auth.label("BG-AUTH"), cn, sn, idBytes), 0, proof, 18, 32)
            try { sock.send(DatagramPacket(proof, proof.size, dest, destPort)) } catch (_: Exception) {}

            // AUTH_RESULT: tipo, status (0 = ok), prova do PC (32), [chave do celular cifrada (32), só no 1º acesso]
            val n = waitFor(Protocol.MSG_AUTH_RESULT, 2, 700) { true }
            if (n < 0) continue
            if (buf[1].toInt() != 0) {
                onAuthFailed(
                    if (mode == 0) "O PC não reconhece mais este celular (foi removido da lista de autorizados). Leia o QR code de novo."
                    else "Esse QR code não vale mais (o PC gerou um novo). Leia o QR code que aparece agora no PC."
                )
                return null
            }
            if (n < 34 || !Auth.sameBytes(buf, 2, Auth.hmac(key, Auth.label("BG-OK"), cn, sn), 32)) {
                onError("O PC respondeu, mas não provou que é o seu PC. Conexão cancelada por segurança.")
                return null
            }
            if (mode == 1) {
                if (n < 66) { onError("Resposta incompleta do PC no primeiro acesso. Tente de novo."); return null }
                val pad = Auth.hmac(key, Auth.label("BG-KDEV"), cn, sn)
                val kdev = ByteArray(32) { i -> (buf[34 + i].toInt() xor pad[i].toInt()).toByte() }
                onPaired(Auth.toHex(kdev))
            }
            host = dest
            port = destPort
            connectedTo = Rendezvous.epText(java.net.InetSocketAddress(dest, destPort))
            return Auth.hmac(key, Auth.label("BG-SESSION"), cn, sn)
        }
        if (running) onError(lastRendezvousError ?: "O PC não respondeu. Confira se o Base Gamer está aberto no PC e atualizado.")
        return null
    }

    private fun controlLoop() {
        val sock = socket ?: return
        val dest = host ?: return
        if (signer == null) return
        val msg = ByteArray(Protocol.CONTROL_MESSAGE_SIZE + Protocol.MAC_TRAILER_SIZE)
        val packet = DatagramPacket(msg, msg.size, dest, port)
        var lastHello = 0L
        var lastPing = 0L
        var lastKeyRequest = 0L

        fun send(type: Byte, timeUs: Long = 0) {
            java.util.Arrays.fill(msg, 0)
            msg[0] = type
            if (type == Protocol.MSG_HELLO) {
                var f = 0
                if (audioEnabled) f = f or Protocol.HELLO_FLAG_AUDIO
                if (hevcEnabled) f = f or Protocol.HELLO_FLAG_HEVC
                if (cursorWanted) f = f or Protocol.HELLO_FLAG_CURSOR
                if (slowWifi) f = f or Protocol.HELLO_FLAG_SLOW_WIFI
                msg[1] = f.toByte()
            }
            Protocol.put64(msg, 8, timeUs)
            packet.length = signer!!.sign(msg, Protocol.CONTROL_MESSAGE_SIZE)
            try { packet.address = host; packet.port = port; sock.send(packet) } catch (_: Exception) {}
        }

        var lastAudioFlag = audioEnabled
        var lastHevcFlag = hevcEnabled
        var lastCursorFlag = cursorWanted
        var lastSlowFlag = slowWifi
        var lastInfoReq = 0L
        var lastReport = Protocol.nowUs()
        val rep = ByteArray(Protocol.REPORT_MESSAGE_SIZE + Protocol.MAC_TRAILER_SIZE)
        val repPacket = DatagramPacket(rep, rep.size, dest, port)
        while (running) {
            val now = Protocol.nowUs()
            // HELLO a cada 1 s, ou na hora se o "som no celular" mudou
            if (now - lastHello >= 1_000_000 || audioEnabled != lastAudioFlag || hevcEnabled != lastHevcFlag ||
                cursorWanted != lastCursorFlag || slowWifi != lastSlowFlag) {
                send(Protocol.MSG_HELLO); lastHello = now; lastAudioFlag = audioEnabled; lastHevcFlag = hevcEnabled
                lastCursorFlag = cursorWanted
                lastSlowFlag = slowWifi
            }
            if (now - lastPing >= 500_000) { send(Protocol.MSG_PING, Protocol.nowUs()); lastPing = now }
            if (now - lastReport >= 250_000) {
                lastReport = now
                java.util.Arrays.fill(rep, 0)
                rep[0] = Protocol.MSG_REPORT
                synchronized(reportLock) {
                    Protocol.put16(rep, 2, repLost.coerceAtMost(65535))
                    Protocol.put32(rep, 4, repReceived)
                    Protocol.put32(rep, 8, if (repNetCount > 0) (repNetSum / repNetCount).toInt() else 0)
                    Protocol.put32(rep, 12, if (repNetCount > 0) repNetMin.toInt() else 0)
                    Protocol.put32(rep, 16, repNetMax.toInt())
                    repLost = 0; repReceived = 0; repNetSum = 0; repNetCount = 0
                    repNetMin = Long.MAX_VALUE; repNetMax = 0
                }
                repPacket.length = signer!!.sign(rep, Protocol.REPORT_MESSAGE_SIZE)
                try { repPacket.address = host; repPacket.port = port; sock.send(repPacket) } catch (_: Exception) {}
            }
            // Dados do PC para o resumo: pede até chegar e depois a cada 30 s (o encoder pode mudar).
            if (now - lastInfoReq >= (if (hostInfo == null) 2_000_000L else 30_000_000L)) {
                lastInfoReq = now
                sendLib(Protocol.MSG_HOST_INFO_REQUEST, "")
            }
            if (keyframeNeeded && now - lastKeyRequest >= 250_000) {
                send(Protocol.MSG_KEYFRAME_REQUEST)
                stats.keyframeRequests.incrementAndGet()
                lastKeyRequest = now
            }
            try { Thread.sleep(20) } catch (_: InterruptedException) { break }
        }
    }

    /**
     * Envia o estado do controle:
     *  - botões e gatilhos: na hora em que mudam;
     *  - analógicos: no máximo a cada 8 ms (125/s), sempre com a posição mais recente do dedo.
     *    O sensor de toque lê ~240 vezes/s; mandar tudo isso disputava o Wi-Fi com o vídeo.
     *  - repetição: a cada 30 ms com algo pressionado (250 ms parado), para nada ficar "preso" se um pacote se perder.
     */
    private fun inputLoop() {
        try { android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY) } catch (_: Exception) {}
        val sock = socket ?: return
        val dest = host ?: return
        if (signer == null) return
        val msg = ByteArray(Protocol.INPUT_MESSAGE_SIZE + Protocol.MAC_TRAILER_SIZE)
        val packet = DatagramPacket(msg, msg.size, dest, port)
        var seq = 0
        var lastSentUs = 0L
        var lastSent = GamepadState()
        while (running) {
            val state = waitForInputToSend(lastSent, lastSentUs) ?: break

            java.util.Arrays.fill(msg, 0)
            msg[0] = Protocol.MSG_INPUT
            Protocol.put16(msg, 2, state.buttons)
            Protocol.put32(msg, 4, ++seq)
            msg[8] = state.leftTrigger.toByte()
            msg[9] = state.rightTrigger.toByte()
            Protocol.put16(msg, 12, state.lx)
            Protocol.put16(msg, 14, state.ly)
            Protocol.put16(msg, 16, state.rx)
            Protocol.put16(msg, 18, state.ry)
            packet.length = signer!!.sign(msg, Protocol.INPUT_MESSAGE_SIZE)
            try { packet.address = host; packet.port = port; sock.send(packet); inputsSent.incrementAndGet() } catch (_: Exception) {}
            lastSent = state
            lastSentUs = Protocol.nowUs()
        }
    }

    /** Espera até ser hora de enviar e devolve o estado a enviar (null = parando). */
    private fun waitForInputToSend(lastSent: GamepadState, lastSentUs: Long): GamepadState? {
        return synchronized(inputLock) {
            while (running) {
                val now = Protocol.nowUs()
                val elapsed = now - lastSentUs
                val waitUs: Long
                if (inputDirty) {
                    val s = inputState
                    val axesOnly = s.buttons == lastSent.buttons &&
                        s.leftTrigger == lastSent.leftTrigger && s.rightTrigger == lastSent.rightTrigger
                    waitUs = if (axesOnly) AXIS_INTERVAL_US - elapsed else 0L
                } else {
                    val repeatUs = if (inputState.isNeutral) 250_000L else 30_000L
                    waitUs = repeatUs - elapsed
                }
                if (waitUs <= 0) {
                    inputDirty = false
                    return inputState
                }
                try {
                    inputLock.wait(maxOf(1L, waitUs / 1000))
                } catch (_: InterruptedException) {
                    return null
                }
            }
            null
        }
    }

    /**
     * Envia o mouse: movimento no máximo a cada 4 ms (somando o que o dedo andou), botões na hora.
     * Com botão apertado repete o estado a cada 100 ms; ao soltar repete 2 vezes (nada fica "preso").
     */
    private fun mouseLoop() {
        try { android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY) } catch (_: Exception) {}
        val sock = socket ?: return
        val msg = ByteArray(Protocol.MOUSE_MESSAGE_SIZE + Protocol.MAC_TRAILER_SIZE)
        val packet = DatagramPacket(msg, msg.size)
        var seq = 0
        var lastSentUs = 0L
        var lastButtons = 0
        var releaseRepeats = 0
        while (running) {
            var buttons: Int; var dx: Int; var dy: Int; var wh: Int; var hw: Int
            var abs: Boolean; var ax: Int; var ay: Int
            synchronized(mouseLock) {
                while (running) {
                    val now = Protocol.nowUs()
                    val elapsed = now - lastSentUs
                    val waitUs = when {
                        mDirty && mButtons != lastButtons -> 0L
                        mDirty -> 4_000L - elapsed
                        mButtons != 0 -> 100_000L - elapsed
                        releaseRepeats > 0 -> 40_000L - elapsed
                        else -> 1_000_000L
                    }
                    if (waitUs <= 0) break
                    try { mouseLock.wait(maxOf(1L, waitUs / 1000)) } catch (_: InterruptedException) { return }
                }
                buttons = mButtons; dx = mDx; dy = mDy; wh = mWheel; hw = mHwheel; abs = mAbs; ax = mAx; ay = mAy
                mDx = 0; mDy = 0; mWheel = 0; mHwheel = 0; mAbs = false; mDirty = false
            }
            if (!running) break
            if (buttons == 0 && lastButtons != 0) releaseRepeats = 2
            else if (buttons == 0 && dx == 0 && dy == 0 && wh == 0 && hw == 0 && !abs) releaseRepeats--
            lastButtons = buttons
            fun clamp16(v: Int) = v.coerceIn(-32768, 32767)
            java.util.Arrays.fill(msg, 0)
            msg[0] = Protocol.MSG_MOUSE
            msg[1] = buttons.toByte()
            msg[2] = (if (abs) 1 else 0).toByte()
            Protocol.put32(msg, 4, ++seq)
            Protocol.put16(msg, 8, clamp16(dx)); Protocol.put16(msg, 10, clamp16(dy))
            Protocol.put16(msg, 12, clamp16(wh)); Protocol.put16(msg, 14, clamp16(hw))
            Protocol.put16(msg, 16, ax.coerceIn(0, 65535)); Protocol.put16(msg, 18, ay.coerceIn(0, 65535))
            val sig = signer ?: continue
            packet.length = sig.sign(msg, Protocol.MOUSE_MESSAGE_SIZE)
            try { packet.address = host; packet.port = port; sock.send(packet); inputsSent.incrementAndGet() } catch (_: Exception) {}
            lastSentUs = Protocol.nowUs()
        }
    }

    /** Envia os eventos de teclado: na hora e de novo após 30, 100 e 250 ms (o PC ignora os repetidos). */
    private fun keyLoop() {
        val sock = socket ?: return
        val msg = ByteArray(10 + 16 * 5 + Protocol.MAC_TRAILER_SIZE)
        val packet = DatagramPacket(msg, msg.size)
        val resendAt = longArrayOf(30_000L, 100_000L, 250_000L)
        var lastNewUs = 0L
        var resends = resendAt.size
        while (running) {
            val events: List<Long>
            synchronized(keyLock) {
                while (running) {
                    if (keyDirty) { keyDirty = false; lastNewUs = Protocol.nowUs(); resends = 0; break }
                    if (resends < resendAt.size) {
                        val wait = lastNewUs + resendAt[resends] - Protocol.nowUs()
                        if (wait <= 0) { resends++; break }
                        try { keyLock.wait(maxOf(1L, wait / 1000)) } catch (_: InterruptedException) { return }
                    } else {
                        try { keyLock.wait(1000) } catch (_: InterruptedException) { return }
                    }
                }
                events = keyEvents.toList()
            }
            if (!running || events.isEmpty()) continue
            java.util.Arrays.fill(msg, 0)
            msg[0] = Protocol.MSG_KEYBOARD
            msg[1] = events.size.toByte()
            for ((i, e) in events.withIndex()) {
                val o = 10 + i * 5
                Protocol.put16(msg, o, (e ushr 32).toInt())
                msg[o + 2] = (e ushr 16).toByte()
                Protocol.put16(msg, o + 3, (e and 0xFFFF).toInt())
            }
            val body = 10 + events.size * 5
            val cipher = inputCipher ?: continue
            cipher.encrypt(msg, 2, 10, events.size * 5)  // [tipo][n][nonce 8][eventos cifrados]
            val sig = signer ?: continue
            packet.length = sig.sign(msg, body)
            try { packet.address = host; packet.port = port; sock.send(packet) } catch (_: Exception) {}
        }
    }

    private fun onPong(buf: ByteArray) {
        val now = Protocol.nowUs()
        val sentUs = Protocol.i64(buf, 8)
        val hostUs = Protocol.i64(buf, 16)
        val rtt = now - sentUs
        if (rtt < 0 || rtt > 2_000_000) return
        stats.addPing(rtt)
        if (rtt <= bestRttUs || now - bestRttSinceUs > 10_000_000) {
            bestRttUs = rtt
            bestRttSinceUs = now
            // O PC respondeu mais ou menos no meio da viagem de ida e volta.
            decoder.clockOffsetUs = hostUs - (sentUs + rtt / 2)
        }
    }

    companion object {
        private const val TAG = "BaseGamer"
        private const val AXIS_INTERVAL_US = 8_000L
        /** Quadros até este tamanho saem do PC numa rajada só (sem pacing): 40 pacotes de 1200 bytes. */
        private const val PACING_FREE_BYTES = 40 * Protocol.MAX_PAYLOAD
    }
}
