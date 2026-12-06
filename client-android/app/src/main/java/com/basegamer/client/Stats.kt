package com.basegamer.client

import java.util.Locale
import java.util.concurrent.atomic.AtomicLong

/** Números mostrados no canto da tela e no resumo da sessão. */
class Stats {
    val bytesReceived = AtomicLong()
    val framesDecoded = AtomicLong()
    val framesLost = AtomicLong()
    /** Correção de erros: pacotes reconstruídos e quadros salvos por ela (sem pedir keyframe). */
    val fecRecovered = AtomicLong()
    val fecFrames = AtomicLong()
    /** Pedaços de som perdidos que foram substituídos pela cópia de reserva. */
    val audioRecovered = AtomicLong()
    /** Pedaços de som tocados um pouco mais rápido para alcançar o atraso (em vez de pular). */
    val audioSpedUp = AtomicLong()
    /** Reserva extra de som atual (cresce com travadas da rede). */
    @Volatile var audioExtraMs = 0L
    @Volatile var audioExtraMaxMs = 0L
    val keyframeRequests = AtomicLong()
    val audioPackets = AtomicLong()
    val audioLost = AtomicLong()      // pacotes de som que não chegaram
    val audioDropped = AtomicLong()   // pedaços de som pulados para não acumular atraso
    // Custo da cifra e ocupação da thread de recepção (para saber se o celular está dando conta).
    val decryptNs = AtomicLong()
    val decryptCount = AtomicLong()   // pacotes de áudio/PONG decifrados
    val frameDecrypts = AtomicLong()  // quadros de vídeo decifrados
    val rxBusyNs = AtomicLong()

    @Volatile var pingUs = -1L
    @Volatile var videoWidth = 0
    @Volatile var videoHeight = 0
    @Volatile var decoderName = "-"
    @Volatile var codecName = "-"
    @Volatile var decoderLowLatency = false
    @Volatile var displayHz = 0f
    @Volatile var audioTrackBufferMs = 0L

    /** true enquanto algum controle da tela está sendo usado (para separar no resumo). */
    @Volatile var inputActive = false

    // ---- janela curta (estatísticas ao vivo, zeradas a cada 0,5 s) ----
    val pc = Accumulator()        // tela do PC -> começou a enviar (captura + encode)
    val network = Accumulator()   // começou a enviar -> último pacote chegou no celular
    val decode = Accumulator()    // entregue ao decoder -> imagem pronta
    val total = Accumulator()     // tela do PC -> imagem pronta no celular
    val audioBuffer = Accumulator() // som esperando para tocar no celular

    // ---- sessão inteira (para o resumo) ----
    var sessionStartUs = Protocol.nowUs()
    private val sPc = Histogram()
    private val sNetwork = Histogram()
    private val sDecode = Histogram()
    private val sTotal = Histogram()
    private val sTotalIdle = Histogram()
    private val sTotalActive = Histogram()
    private val sPing = Histogram()
    private val sAudioBuffer = Histogram()

    fun addPc(us: Long) { pc.add(us); sPc.add(us) }
    fun addNetwork(us: Long) { network.add(us); sNetwork.add(us) }
    fun addDecode(us: Long) { decode.add(us); sDecode.add(us) }
    fun addPing(us: Long) { pingUs = us; sPing.add(us) }
    fun addAudioBuffer(us: Long) { audioBuffer.add(us); sAudioBuffer.add(us) }
    // Aquecimento: os 2 primeiros segundos de vídeo não entram no resumo (relógio ainda calibrando,
    // decoder começando). Quadros lentos (> 50 ms) são contados e o pior é localizado no tempo.
    @Volatile private var firstFrameUs = 0L
    private var warmupIgnored = 0L
    private var slowFrames = 0L
    private var countedFrames = 0L
    private var worstUs = 0L
    private var worstAtSec = 0.0

    @Synchronized fun addTotal(us: Long) {
        total.add(us)
        val now = Protocol.nowUs()
        if (firstFrameUs == 0L) firstFrameUs = now
        if (now - firstFrameUs < WARMUP_US) { warmupIgnored++; return }
        sTotal.add(us)
        (if (inputActive) sTotalActive else sTotalIdle).add(us)
        countedFrames++
        if (us > SLOW_FRAME_US) slowFrames++
        if (us > worstUs) { worstUs = us; worstAtSec = (now - sessionStartUs) / 1e6 }
    }

    data class Summary(val avgMs: Double, val minMs: Double, val maxMs: Double)

    companion object {
        private const val WARMUP_US = 2_000_000L
        private const val SLOW_FRAME_US = 50_000L
    }

    /** Média/mín/máx de um período curto. */
    class Accumulator {
        private var sum = 0L
        private var count = 0
        private var min = Long.MAX_VALUE
        private var max = 0L

        @Synchronized fun add(us: Long) {
            if (us < 0 || us > 2_000_000) return
            sum += us; count++
            if (us < min) min = us
            if (us > max) max = us
        }

        /** Média/mín/máx do período, e zera. */
        @Synchronized fun take(): Summary? {
            if (count == 0) return null
            val r = Summary(sum / 1000.0 / count, min / 1000.0, max / 1000.0)
            sum = 0; count = 0; min = Long.MAX_VALUE; max = 0
            return r
        }
    }

    data class HistSummary(val count: Long, val avgMs: Double, val p95Ms: Double, val minMs: Double, val maxMs: Double)

    /** Guarda a sessão inteira em faixas de 0,5 ms (até 200 ms) para calcular média, p95, mín e máx. */
    class Histogram {
        private val buckets = LongArray(400)
        private var count = 0L
        private var sum = 0L
        private var min = Long.MAX_VALUE
        private var max = 0L

        @Synchronized fun add(us: Long) {
            if (us < 0 || us > 2_000_000) return
            count++; sum += us
            if (us < min) min = us
            if (us > max) max = us
            buckets[(us / 500).toInt().coerceAtMost(buckets.size - 1)]++
        }

        @Synchronized fun summary(): HistSummary? {
            if (count == 0L) return null
            val target = (count * 0.95).toLong().coerceAtLeast(1)
            var acc = 0L
            var p95 = buckets.size * 0.5
            for (i in buckets.indices) {
                acc += buckets[i]
                if (acc >= target) { p95 = (i + 1) * 0.5; break }
            }
            return HistSummary(count, sum / 1000.0 / count, p95, min / 1000.0, max / 1000.0)
        }
    }

    /** Texto do resumo da sessão (mostrado ao sair do jogo e salvo para a tela inicial). */
    fun buildSessionSummary(connection: String, phone: String, pc: String, inputsSent: Long): String {
        val secs = ((Protocol.nowUs() - sessionStartUs) / 1e6).coerceAtLeast(0.001)
        val frames = framesDecoded.get()
        val sb = StringBuilder()
        fun f(x: Double) = String.format(Locale.US, "%.1f", x)
        fun row(label: String, h: HistSummary?) {
            sb.append(String.format(Locale.US, "  %-20s", label))
            if (h == null) sb.append("     -      -      -\n")
            else sb.append(String.format(Locale.US, "%6.1f %6.1f %6.1f\n", h.avgMs, h.p95Ms, h.maxMs))
        }

        val min = (secs / 60).toInt()
        val sec = (secs % 60).toInt()
        sb.append("RESUMO DA SESSÃO — Base Gamer ${MainActivity.VERSION}\n")
        sb.append("Duração: ${min} min ${sec} s")
        if (videoWidth > 0) sb.append("  |  vídeo ${videoWidth}x$videoHeight")
        sb.append('\n')
        sb.append("Conexão: $connection\n")
        sb.append("Celular: $phone\n")
        sb.append("PC: $pc\n")
        sb.append("FPS médio: ${f(frames / secs)}  |  ${f(bytesReceived.get() * 8 / secs / 1e6)} Mbps  |  tela ${String.format(Locale.US, "%.0f", displayHz)} Hz\n")
        val ping = sPing.summary()
        if (ping != null) sb.append("Ping: média ${f(ping.avgMs)} ms (mín ${f(ping.minMs)} / máx ${f(ping.maxMs)})\n")
        sb.append('\n')
        sb.append("TOTAL captura→decodificado (ms)\n")
        sb.append(String.format(Locale.US, "  %-20s%6s %6s %6s\n", "", "média", "p95", "máx"))
        row("Sem tocar", sTotalIdle.summary())
        row("Usando os controles", sTotalActive.summary())
        row("Geral", sTotal.summary())
        sb.append("  (p95 = 95% dos quadros chegaram em até esse tempo; os 2 s iniciais não contam)\n")
        synchronized(this) {
            val pct = if (countedFrames > 0) slowFrames * 100.0 / countedFrames else 0.0
            sb.append("  Quadros acima de 50 ms: $slowFrames (${f(pct)}%)")
            if (worstUs > 0) sb.append("  |  pior: ${f(worstUs / 1000.0)} ms aos ${String.format(Locale.US, "%.0f", worstAtSec)} s")
            sb.append('\n')
        }
        sb.append('\n')
        val pc = sPc.summary(); val net = sNetwork.summary(); val dec = sDecode.summary()
        sb.append("Etapas (média): PC ${pc?.let { f(it.avgMs) } ?: "-"} → Rede ${net?.let { f(it.avgMs) } ?: "-"} → Decoder ${dec?.let { f(it.avgMs) } ?: "-"} ms\n")
        sb.append("Frames: $frames exibidos | ${framesLost.get()} perdidos | ${keyframeRequests.get()} pedidos de keyframe\n")
        if (fecRecovered.get() > 0 || fecFrames.get() > 0)
            sb.append("Correção de erros: ${fecFrames.get()} quadros salvos (${fecRecovered.get()} pacotes reconstruídos)\n")
        val ab = sAudioBuffer.summary()
        if (audioPackets.get() > 0) {
            sb.append("Áudio: buffer médio ${ab?.let { f(it.avgMs) } ?: "-"} ms (p95 ${ab?.let { f(it.p95Ms) } ?: "-"})")
            sb.append(" | fila do Android $audioTrackBufferMs ms | ${audioLost.get()} perdidos | ${audioDropped.get()} pulados" +
                (if (audioRecovered.get() > 0) " | ${audioRecovered.get()} salvos pela reserva" else "") +
                (if (audioSpedUp.get() > 0) " | ${audioSpedUp.get()} acelerados" else "") +
                (if (audioExtraMaxMs > 0) " | reserva extra até $audioExtraMaxMs ms" else "") + "\n")
        } else {
            sb.append("Áudio: nenhum som recebido (desligado no menu ou PC sem som)\n")
        }
        sb.append("Comandos enviados: $inputsSent (média ${String.format(Locale.US, "%.0f", inputsSent / secs)}/s)\n")
        val fd = frameDecrypts.get()
        if (fd > 0) {
            sb.append(String.format(Locale.US, "Cifra: %.2f ms por segundo de jogo | thread de recepção ocupada %.0f%% (cifra %.1f%%)\n",
                decryptNs.get() / 1e6 / secs, rxBusyNs.get() / 1e7 / secs, decryptNs.get() / 1e7 / secs))
        }
        sb.append("Vídeo: $codecName  |  Decoder: $decoderName").append(if (decoderLowLatency) " (baixa latência)" else "")
        return sb.toString()
    }
}
