package com.basegamer.client

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.os.Process
import android.util.Log
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit

/**
 * Toca o som do PC com o menor atraso possível.
 *  - AudioTrack em modo de baixa latência.
 *  - Pede ao Android uma fila de som pequena (~[TARGET_BUFFER_MS] ms) em vez do padrão.
 *  - Se o atraso acumulado passar do limite, toca um pouco mais rápido para "alcançar" o PC; só pula
 *    pedaços (com entrada suave) quando chega uma rajada grande depois de uma travada da rede.
 *  - Quando o som acaba por travada da rede, aumenta sozinho uma pequena reserva (até [MAX_EXTRA_MS] ms),
 *    que volta a diminuir quando a rede fica estável.
 */
class AudioPlayer(private val stats: Stats) {

    private class Chunk(val rate: Int, val pcm: ShortArray)

    private val queue = ArrayBlockingQueue<Chunk>(64)
    @Volatile private var running = false
    private var thread: Thread? = null
    private var lastSeq = -1L

    /** Reforço de volume aplicado no celular (1 = normal). */
    @Volatile var gain = 1f

    fun start() {
        running = true
        thread = Thread({ playLoop() }, "BG-audio").apply { start() }
    }

    fun stop() {
        running = false
        thread?.join(500)
        thread = null
        queue.clear()
    }

    /** Chamado pela thread de rede para cada pacote AUDIO. */
    fun onPacket(buf: ByteArray, len: Int) {
        if (len < Protocol.AUDIO_HEADER_SIZE) return
        val channels = buf[1].toInt() and 0xFF
        val frames = Protocol.u16(buf, 2)
        val rate = Protocol.u32(buf, 4).toInt()
        val seq = Protocol.u32(buf, 8)
        if (channels != 2 || rate <= 0 || Protocol.AUDIO_HEADER_SIZE + frames * 4 > len) return

        stats.audioPackets.incrementAndGet()
        if (lastSeq >= 0 && seq <= lastSeq && lastSeq - seq < 1000) return  // atrasado/repetido
        if (lastSeq >= 0 && seq > lastSeq + 1 && seq - lastSeq < 1000) {
            // Pedaços perdidos: usa as cópias leves (mono, 16 kHz) que vêm junto com este pacote, se houver.
            var s = lastSeq + 1
            while (s < seq) {
                if (recoverFromCopy(buf, len, Protocol.AUDIO_HEADER_SIZE + frames * 4, s, rate)) stats.audioRecovered.incrementAndGet()
                else stats.audioLost.incrementAndGet()
                s++
            }
        }
        lastSeq = seq

        val pcm = ShortArray(frames * 2)
        ByteBuffer.wrap(buf, Protocol.AUDIO_HEADER_SIZE, frames * 4)
            .order(ByteOrder.LITTLE_ENDIAN).asShortBuffer().get(pcm)
        val g = gain
        if (g != 1f) {
            for (i in pcm.indices) {
                val v = pcm[i] * g
                pcm[i] = (if (v > 32767f) 32767f else if (v < -32768f) -32768f else v).toInt().toShort()
            }
        }
        if (!queue.offer(Chunk(rate, pcm))) stats.audioDropped.incrementAndGet()
    }

    /**
     * Procura a cópia leve do pedaço [want] no fim do pacote ([r] e r vezes: seq u32, n u16, n amostras mono
     * a 16 kHz) e, achando, toca ela no lugar do pedaço perdido (volta para estéreo e para a taxa original).
     */
    private fun recoverFromCopy(buf: ByteArray, len: Int, tailAt: Int, want: Long, rate: Int): Boolean {
        if (tailAt >= len || rate % 16000 != 0) return false
        val step = rate / 16000
        val r = buf[tailAt].toInt() and 0xFF
        var o = tailAt + 1
        for (i in 0 until r) {
            if (o + 6 > len) return false
            val cs = Protocol.u32(buf, o)
            val n = Protocol.u16(buf, o + 4)
            o += 6
            if (o + n * 2 > len) return false
            if (cs == want) {
                val pcm = ShortArray(n * step * 2)
                val g = gain
                for (k in 0 until n) {
                    val lo = buf[o + k * 2].toInt() and 0xFF
                    val hi = buf[o + k * 2 + 1].toInt()
                    var v = ((hi shl 8) or lo).toShort().toFloat() * g
                    if (v > 32767f) v = 32767f else if (v < -32768f) v = -32768f
                    val sv = v.toInt().toShort()
                    for (t in 0 until step) { pcm[(k * step + t) * 2] = sv; pcm[(k * step + t) * 2 + 1] = sv }
                }
                if (!queue.offer(Chunk(rate, pcm))) stats.audioDropped.incrementAndGet()
                return true
            }
            o += n * 2
        }
        return false
    }

    private fun createTrack(rate: Int): AudioTrack {
        val minBuf = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT)
        return AudioTrack.Builder()
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_GAME)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build()
            )
            .setAudioFormat(
                AudioFormat.Builder()
                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                    .setSampleRate(rate)
                    .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                    .build()
            )
            .setBufferSizeInBytes(minBuf)
            .setTransferMode(AudioTrack.MODE_STREAM)
            .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
            .build()
    }

    /** Aplica um "fade in" curto (2 ms) no começo do pedaço: evita o estalo de voltar no meio da onda. */
    private fun fadeIn(pcm: ShortArray, rate: Int) {
        val n = minOf(pcm.size / 2, rate / 500)
        for (i in 0 until n) {
            val g = (i + 1).toFloat() / (n + 1)
            pcm[i * 2] = (pcm[i * 2] * g).toInt().toShort()
            pcm[i * 2 + 1] = (pcm[i * 2 + 1] * g).toInt().toShort()
        }
    }

    /** Toca o pedaço um pouco mais rápido ([keep] = fração mantida, ex. 0,85): alcança o atraso sem corte. */
    private fun compress(pcm: ShortArray, keep: Float): ShortArray {
        val inFrames = pcm.size / 2
        val outFrames = maxOf(1, (inFrames * keep).toInt())
        val out = ShortArray(outFrames * 2)
        val step = (inFrames - 1).toFloat() / maxOf(1, outFrames - 1)
        for (i in 0 until outFrames) {
            val x = i * step
            val a = x.toInt().coerceAtMost(inFrames - 1)
            val b = (a + 1).coerceAtMost(inFrames - 1)
            val f = x - a
            out[i * 2] = (pcm[a * 2] + (pcm[b * 2] - pcm[a * 2]) * f).toInt().toShort()
            out[i * 2 + 1] = (pcm[a * 2 + 1] + (pcm[b * 2 + 1] - pcm[a * 2 + 1]) * f).toInt().toShort()
        }
        return out
    }

    private fun playLoop() {
        try { Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO) } catch (_: Exception) {}
        var track: AudioTrack? = null
        var trackRate = 0
        var written = 0L // frames escritos desde que a trilha foi criada
        var trackBufMs = 20L
        // Reserva extra que se ajusta sozinha: cresce quando o som acaba (a rede travou) e volta a
        // diminuir devagar quando a rede fica estável. No Wi-Fi bom fica em 0 (menor atraso).
        var extraMs = 0L
        var lastUnderruns = 0
        var lastUnderrunAt = System.currentTimeMillis()
        var lastDecayAt = lastUnderrunAt
        var refill = false
        var needFade = false
        held.clear()
        try {
            while (running) {
                val c = try { queue.poll(50, TimeUnit.MILLISECONDS) } catch (_: InterruptedException) { break } ?: continue

                if (track == null || c.rate != trackRate) {
                    track?.let { try { it.stop(); it.release() } catch (_: Exception) {} }
                    track = createTrack(c.rate)
                    // Fila de som menor = menos atraso. O Android ajusta para o mínimo que o aparelho aguenta.
                    try { track.setBufferSizeInFrames(c.rate * TARGET_BUFFER_MS.toInt() / 1000) } catch (_: Exception) {}
                    trackBufMs = track.bufferSizeInFrames * 1000L / c.rate
                    stats.audioTrackBufferMs = trackBufMs
                    track.play()
                    trackRate = c.rate
                    written = 0
                    lastUnderruns = 0
                    Log.i(TAG, "Áudio: ${c.rate} Hz, fila ${trackBufMs} ms")
                }
                val t = track
                val now = System.currentTimeMillis()

                // O som acabou (a rede travou)? Aumenta a reserva e junta um pouco antes de voltar a tocar.
                val underruns = try { t.underrunCount } catch (_: Exception) { 0 }
                if (underruns > lastUnderruns) {
                    lastUnderruns = underruns
                    if (now - lastUnderrunAt > 200) {  // uma travada = um aumento
                        extraMs = minOf(MAX_EXTRA_MS, extraMs + 10)
                        stats.audioExtraMs = extraMs
                        if (extraMs > stats.audioExtraMaxMs) stats.audioExtraMaxMs = extraMs
                    }
                    lastUnderrunAt = now
                    refill = extraMs > 0
                    needFade = true
                } else if (now - lastUnderrunAt > 20_000 && now - lastDecayAt > 10_000 && extraMs > 0) {
                    extraMs -= 5  // rede estável: devolve o atraso aos poucos
                    lastDecayAt = now
                    stats.audioExtraMs = extraMs
                }

                // Quanto som já está esperando para tocar (escrito e ainda não tocado) + o que está na fila.
                // Alguns celulares (ex.: MediaTek) atrasam a posição de reprodução bem além da fila real; como o
                // write() já espera quando a fila do Android enche, o que está lá nunca passa do tamanho dela.
                val head = t.playbackHeadPosition.toLong() and 0xFFFFFFFFL
                val trackFrames = trackBufMs * c.rate / 1000
                val pendingFrames = (written - head).coerceIn(0, trackFrames)
                val queuedFrames = queue.size.toLong() * (c.pcm.size / 2)
                val bufferMs = (pendingFrames + queuedFrames) * 1000 / c.rate
                stats.addAudioBuffer(bufferMs * 1000)

                // Depois de uma travada: junta a reserva antes de voltar a tocar (senão acaba de novo logo).
                if (refill) {
                    held.add(c)
                    val heldMs = held.sumOf { it.pcm.size / 2L } * 1000 / c.rate
                    if (heldMs < extraMs) continue
                    refill = false
                }

                val limit = trackBufMs + SLACK_MS + extraMs
                val chunks = if (held.isEmpty()) listOf(c) else (held + c).also { held.clear() }
                for (ch in chunks) {
                    val over = bufferMs - limit
                    var pcm = ch.pcm
                    if (over > DROP_OVER_MS) {
                        // Muito atrasado (rajada grande depois de uma travada): pula, e entra suave no próximo.
                        stats.audioDropped.incrementAndGet()
                        needFade = true
                        continue
                    } else if (over > 0) {
                        // Um pouco atrasado: toca este pedaço 10–25% mais rápido em vez de cortar.
                        val keep = if (over > 30) 0.75f else 0.9f
                        pcm = compress(pcm, keep)
                        stats.audioSpedUp.incrementAndGet()
                    }
                    if (needFade) {
                        if (pcm === ch.pcm) pcm = pcm.copyOf()
                        fadeIn(pcm, ch.rate)
                        needFade = false
                    }
                    t.write(pcm, 0, pcm.size)
                    written += pcm.size / 2
                }
            }
        } catch (e: Exception) {
            Log.e(TAG, "Erro no áudio", e)
        } finally {
            track?.let { try { it.stop(); it.release() } catch (_: Exception) {} }
        }
    }

    private val held = ArrayList<Chunk>()

    companion object {
        private const val TAG = "BaseGamer"
        private const val TARGET_BUFFER_MS = 20L
        private const val SLACK_MS = 25L
        /** Reserva extra máxima depois de travadas da rede. */
        private const val MAX_EXTRA_MS = 60L
        /** Acima do limite + isso, pula pedaços (rajada grande); abaixo, só acelera. */
        private const val DROP_OVER_MS = 80L
    }
}
