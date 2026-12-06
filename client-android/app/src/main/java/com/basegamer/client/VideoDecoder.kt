package com.basegamer.client

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.os.Process
import android.util.Log
import android.view.Surface
import java.nio.ByteBuffer
import java.util.concurrent.ConcurrentHashMap

/**
 * Decodifica H.264 com o decodificador de hardware do celular, configurado para o menor atraso possível:
 * cada frame é exibido assim que sai do decoder, sem fila.
 */
class VideoDecoder(
    private val surface: Surface,
    private val stats: Stats,
    private val onVideoSize: (Int, Int) -> Unit,
) {
    private var codec: MediaCodec? = null
    private var outputThread: Thread? = null
    @Volatile private var running = false

    /** Momento (relógio do celular) em que cada frame entrou no decoder, indexado pelo timestamp do frame. */
    private val submitTimes = ConcurrentHashMap<Long, Long>()

    /** Diferença entre o relógio do PC e o do celular (µs). Long.MIN_VALUE = ainda desconhecida. */
    @Volatile var clockOffsetUs = Long.MIN_VALUE

    /**
     * Entrega um frame completo ao decoder. Retorna false se o frame não pôde ser usado
     * (aí quem chamou deve pedir um keyframe ao PC).
     */
    fun submit(data: ByteArray, length: Int, keyframe: Boolean, captureUs: Long, hevc: Boolean = false): Boolean {
        // O PC trocou de formato (H.264 <-> HEVC): recomeça o decoder no keyframe do formato novo.
        if (codec != null && hevc != currentHevc) {
            if (!keyframe) return false
            release()
        }
        // O PC trocou de tela/resolução (ex.: monitor desligado, passou para outra tela): a configuração do
        // vídeo (SPS) muda. Recomeça o decoder para não depender de cada celular aceitar a troca no meio.
        if (codec != null && keyframe) {
            val sps = spsOf(data, length, hevc)
            if (sps != null && currentSps != null && !sps.contentEquals(currentSps)) {
                Log.i(TAG, "Vídeo mudou de configuração (resolução?): reiniciando o decoder")
                release()
            }
        }
        if (codec == null) {
            if (!keyframe) return false
            if (!start(data, length, hevc)) return false
        }
        val c = codec ?: return false
        return try {
            val index = c.dequeueInputBuffer(10_000) // espera no máximo 10 ms
            if (index < 0) return false
            val input = c.getInputBuffer(index) ?: return false
            input.clear()
            input.put(data, 0, length)
            if (submitTimes.size > 120) submitTimes.clear() // segurança: nunca cresce sem limite
            submitTimes[captureUs] = Protocol.nowUs()
            c.queueInputBuffer(index, 0, length, captureUs, 0)
            true
        } catch (e: Exception) {
            Log.e(TAG, "Erro ao enviar frame ao decoder", e)
            false
        }
    }

    /**
     * Escolhe o decoder H.264: de preferência um de hardware que declare suporte a "baixa latência".
     * Retorna o nome do decoder e se ele tem baixa latência.
     */
    private var currentHevc = false

    private fun pickDecoder(mime: String): Pair<String?, Boolean> {
        var best: String? = null
        var bestScore = -1
        var bestLowLatency = false
        for (info in MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos) {
            if (info.isEncoder) continue
            if (info.supportedTypes.none { it.equals(mime, ignoreCase = true) }) continue
            val name = info.name
            val hardware = if (Build.VERSION.SDK_INT >= 29) info.isHardwareAccelerated
            else !name.startsWith("OMX.google.") && !name.startsWith("c2.android.")
            val lowLatency = Build.VERSION.SDK_INT >= 30 && try {
                info.getCapabilitiesForType(mime)
                    .isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)
            } catch (_: Exception) { false }
            // Evita versões "secure" (para vídeo protegido), que são mais lentas de iniciar.
            if (name.endsWith(".secure")) continue
            val score = (if (hardware) 2 else 0) + (if (lowLatency) 1 else 0)
            if (score > bestScore) {
                best = name; bestScore = score; bestLowLatency = lowLatency
            }
        }
        return Pair(best, bestLowLatency)
    }

    private fun start(keyframe: ByteArray, length: Int, hevc: Boolean): Boolean {
        val mime = if (hevc) MediaFormat.MIMETYPE_VIDEO_HEVC else MediaFormat.MIMETYPE_VIDEO_AVC
        val format = MediaFormat.createVideoFormat(mime, 1920, 1080)
        format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 2 * 1024 * 1024)

        // A configuração do vídeo vem dentro do primeiro keyframe.
        val nals = splitNals(keyframe, length, hevc)
        currentSps = nals.firstOrNull { it.type == (if (hevc) 33 else 7) }?.bytes
        if (hevc) {
            // HEVC: VPS (32) + SPS (33) + PPS (34) juntos em csd-0
            val cfg = nals.filter { it.type in 32..34 }
            if (cfg.isNotEmpty()) {
                val total = cfg.sumOf { it.bytes.size }
                val bb = ByteBuffer.allocate(total)
                cfg.forEach { bb.put(it.bytes) }
                bb.flip()
                format.setByteBuffer("csd-0", bb)
            }
        } else {
            // H.264: SPS (7) em csd-0 e PPS (8) em csd-1
            nals.firstOrNull { it.type == 7 }?.let { format.setByteBuffer("csd-0", ByteBuffer.wrap(it.bytes)) }
            nals.firstOrNull { it.type == 8 }?.let { format.setByteBuffer("csd-1", ByteBuffer.wrap(it.bytes)) }
        }

        // Pedidos de baixa latência. Decoders que não entendem uma chave simplesmente a ignoram.
        if (Build.VERSION.SDK_INT >= 30) format.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
        format.setInteger("vendor.qti-ext-dec-low-latency.enable", 1) // Snapdragon (seu Redmi 5G)
        format.setInteger("vendor.qti-ext-dec-picture-order.enable", 1)
        format.setInteger(MediaFormat.KEY_PRIORITY, 0) // 0 = tempo real
        format.setInteger(MediaFormat.KEY_OPERATING_RATE, Short.MAX_VALUE.toInt())

        return try {
            val (name, lowLatency) = pickDecoder(mime)
            val c = if (name != null) MediaCodec.createByCodecName(name)
            else MediaCodec.createDecoderByType(mime)
            stats.decoderName = c.name
            stats.codecName = if (hevc) "HEVC" else "H.264"
            currentHevc = hevc
            stats.decoderLowLatency = lowLatency
            c.configure(format, surface, null, 0)
            c.start()
            codec = c
            running = true
            outputThread = Thread({ outputLoop(c) }, "BG-decoder-output").apply { start() }
            Log.i(TAG, "Decoder iniciado: ${c.name} (baixa latência declarada: $lowLatency)")
            true
        } catch (e: Exception) {
            Log.e(TAG, "Falha ao iniciar o decoder", e)
            false
        }
    }

    private fun outputLoop(c: MediaCodec) {
        try { Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY) } catch (_: Exception) {}
        val info = MediaCodec.BufferInfo()
        while (running) {
            try {
                val index = c.dequeueOutputBuffer(info, 10_000)
                if (index >= 0) {
                    c.releaseOutputBuffer(index, true) // mostra na tela imediatamente
                    val now = Protocol.nowUs()
                    stats.framesDecoded.incrementAndGet()
                    submitTimes.remove(info.presentationTimeUs)?.let { stats.addDecode(now - it) }
                    val offset = clockOffsetUs
                    if (offset != Long.MIN_VALUE) stats.addTotal(now + offset - info.presentationTimeUs)
                } else if (index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    val f = c.outputFormat
                    var w = f.getInteger(MediaFormat.KEY_WIDTH)
                    var h = f.getInteger(MediaFormat.KEY_HEIGHT)
                    if (f.containsKey("crop-right") && f.containsKey("crop-left")) {
                        w = f.getInteger("crop-right") - f.getInteger("crop-left") + 1
                    }
                    if (f.containsKey("crop-bottom") && f.containsKey("crop-top")) {
                        h = f.getInteger("crop-bottom") - f.getInteger("crop-top") + 1
                    }
                    stats.videoWidth = w
                    stats.videoHeight = h
                    onVideoSize(w, h)
                }
            } catch (e: IllegalStateException) {
                break // decoder foi parado
            }
        }
    }

    fun release() {
        running = false
        outputThread?.join(500)
        outputThread = null
        codec?.let {
            try { it.stop() } catch (_: Exception) {}
            try { it.release() } catch (_: Exception) {}
        }
        codec = null
        submitTimes.clear()
    }

    private class Nal(val type: Int, val bytes: ByteArray)

    private var currentSps: ByteArray? = null

    private fun spsOf(data: ByteArray, length: Int, hevc: Boolean): ByteArray? =
        splitNals(data, length, hevc).firstOrNull { it.type == (if (hevc) 33 else 7) }?.bytes

    /** Separa o fluxo Annex-B (00 00 01 / 00 00 00 01) em unidades NAL, mantendo o start code. */
    private fun splitNals(data: ByteArray, length: Int, hevc: Boolean): List<Nal> {
        val starts = ArrayList<Int>()
        var i = 0
        while (i + 3 <= length) {
            if (data[i].toInt() == 0 && data[i + 1].toInt() == 0 && data[i + 2].toInt() == 1) {
                val start = if (i > 0 && data[i - 1].toInt() == 0) i - 1 else i
                starts.add(start)
                i += 3
            } else {
                i++
            }
        }
        val result = ArrayList<Nal>()
        for (k in starts.indices) {
            val s = starts[k]
            val e = if (k + 1 < starts.size) starts[k + 1] else length
            var hdr = s
            while (hdr < e && data[hdr].toInt() == 0) hdr++
            hdr++ // pula o byte 01
            if (hdr >= e) continue
            val b = data[hdr].toInt() and 0xFF
            val type = if (hevc) (b shr 1) and 0x3F else b and 0x1F
            result.add(Nal(type, data.copyOfRange(s, e)))
        }
        return result
    }

    companion object {
        private const val TAG = "BaseGamer"

        /** O celular tem decoder HEVC por hardware? (só nesse caso vale a pena pedir HEVC ao PC) */
        fun hasHardwareHevc(): Boolean = try {
            MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.any { info ->
                !info.isEncoder &&
                    info.supportedTypes.any { it.equals(MediaFormat.MIMETYPE_VIDEO_HEVC, ignoreCase = true) } &&
                    (if (Build.VERSION.SDK_INT >= 29) info.isHardwareAccelerated
                    else !info.name.startsWith("OMX.google.") && !info.name.startsWith("c2.android."))
            }
        } catch (_: Exception) { false }
    }
}
