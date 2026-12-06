package com.basegamer.client

/**
 * Junta os pacotes UDP de um frame de vídeo. Se chegar pacote de um frame mais novo antes do atual
 * ficar completo, o atual é considerado perdido (não esperamos retransmissão: esperar = atraso).
 */
class FrameAssembler {
    var buffer = ByteArray(512 * 1024)
        private set
    var frameLength = 0
        private set
    var frameKeyframe = false
        private set
    var frameHevc = false
        private set
    var frameCaptureUs = 0L
        private set
    /** Relógio do PC: quando o frame começou a ser enviado. */
    var frameSendUs = 0L
        private set

    /** Fica true quando um frame incompleto foi descartado. Quem lê deve zerar. */
    var lossDetected = false

    private var currentId = -1L
    /** Id do quadro completo mais recente (entra na conferência da etiqueta do quadro). */
    val frameId: Long get() = currentId
    private var count = 0
    private var received = 0
    private var lastSize = 0
    private var got = BooleanArray(512)

    // Correção de erros (FEC): m pacotes de paridade; a paridade j = XOR dos pacotes i com i % m == j.
    private var m = 0
    private var totalLen = -1
    private var parity = ByteArray(64 * Protocol.MAX_PAYLOAD)
    private var gotParity = BooleanArray(64)
    private var parityReceived = 0
    /** Quantos pacotes foram reconstruídos pela correção de erros (quem lê deve zerar). */
    var recoveredPackets = 0
    /** Quadro atual só ficou completo graças à correção de erros. */
    var frameRecovered = false
        private set

    /** Nova sessão com o PC (ele recomeça a contagem dos quadros do zero): esquece o quadro atual. */
    fun reset() {
        currentId = -1
        count = 0
        received = 0
        lossDetected = false
    }

    private fun startFrame(id: Long, packetCount: Int, flags: Int, captureUs: Long, sendUs: Long) {
        if (currentId >= 0 && received < count) lossDetected = true
        currentId = id
        count = packetCount
        received = 0
        lastSize = 0
        m = 0
        totalLen = -1
        parityReceived = 0
        frameRecovered = false
        frameKeyframe = (flags and Protocol.FLAG_KEYFRAME) != 0
        frameHevc = (flags and Protocol.FLAG_HEVC) != 0
        frameCaptureUs = captureUs
        frameSendUs = sendUs
        if (got.size < count) got = BooleanArray(count * 2)
        java.util.Arrays.fill(got, 0, count, false)
        val needed = count * Protocol.MAX_PAYLOAD
        if (buffer.size < needed) buffer = ByteArray(needed * 2)
    }

    /** Confere o id do pacote. Retorna false se o pacote for de um quadro antigo (descartar). */
    private fun acceptId(id: Long, packetCount: Int, flags: Int, captureUs: Long, sendUs: Long): Boolean {
        // Id bem menor que o atual = o programa do PC foi reiniciado e a contagem voltou do zero.
        if (id < currentId && currentId - id > 1000) currentId = -1
        if (id < currentId) return false // pacote atrasado de um frame antigo
        if (id > currentId) startFrame(id, packetCount, flags, captureUs, sendUs)
        return packetCount == count
    }

    /** Adiciona um pacote VIDEO. Retorna true quando um frame ficou completo (dados em [buffer]/[frameLength]). */
    fun add(pkt: ByteArray, len: Int): Boolean {
        if (len < Protocol.VIDEO_HEADER_SIZE) return false
        val flags = pkt[1].toInt() and 0xFF
        val index = Protocol.u16(pkt, 2)
        val packetCount = Protocol.u16(pkt, 4)
        val size = Protocol.u16(pkt, 6)
        val id = Protocol.u32(pkt, 8)
        if (packetCount == 0 || index >= packetCount || size > Protocol.MAX_PAYLOAD ||
            Protocol.VIDEO_HEADER_SIZE + size > len
        ) return false
        if (!acceptId(id, packetCount, flags, Protocol.i64(pkt, 12), Protocol.i64(pkt, 20))) return false
        if (received >= count || got[index]) return false

        System.arraycopy(pkt, Protocol.VIDEO_HEADER_SIZE, buffer, index * Protocol.MAX_PAYLOAD, size)
        got[index] = true
        received++
        if (index == count - 1) lastSize = size
        return finishOrRecover()
    }

    /** Adiciona um pacote de paridade (VIDEO_FEC). Pode completar o quadro reconstruindo o que faltou. */
    fun addParity(pkt: ByteArray, len: Int): Boolean {
        if (len < Protocol.FEC_HEADER_SIZE + Protocol.MAX_PAYLOAD) return false
        val flags = pkt[1].toInt() and 0xFF
        val j = Protocol.u16(pkt, 2)
        val k = Protocol.u16(pkt, 4)
        val mm = Protocol.u16(pkt, 6)
        val id = Protocol.u32(pkt, 8)
        val total = Protocol.u32(pkt, 28).toInt()
        if (k == 0 || mm == 0 || mm > k || j >= mm || total <= 0 || total > k * Protocol.MAX_PAYLOAD) return false
        if (!acceptId(id, k, flags, Protocol.i64(pkt, 12), Protocol.i64(pkt, 20))) return false
        if (received >= count) return false
        if (m == 0) {
            m = mm
            if (parity.size < m * Protocol.MAX_PAYLOAD) parity = ByteArray(m * Protocol.MAX_PAYLOAD * 2)
            if (gotParity.size < m) gotParity = BooleanArray(m * 2)
            java.util.Arrays.fill(gotParity, 0, m, false)
        }
        if (mm != m || gotParity[j]) return false
        totalLen = total
        System.arraycopy(pkt, Protocol.FEC_HEADER_SIZE, parity, j * Protocol.MAX_PAYLOAD, Protocol.MAX_PAYLOAD)
        gotParity[j] = true
        parityReceived++
        return finishOrRecover()
    }

    private fun sizeOf(i: Int): Int =
        if (i < count - 1) Protocol.MAX_PAYLOAD
        else if (lastSize > 0) lastSize
        else totalLen - (count - 1) * Protocol.MAX_PAYLOAD

    private fun finishOrRecover(): Boolean {
        if (received < count && m > 0 && totalLen > 0 && received + parityReceived >= count) {
            // Para cada grupo com exatamente 1 pacote faltando e a paridade dele recebida: reconstrói.
            for (c in 0 until m) {
                if (!gotParity[c]) continue
                var missing = -1
                var nMissing = 0
                var i = c
                while (i < count) {
                    if (!got[i]) { missing = i; nMissing++ }
                    i += m
                }
                if (nMissing != 1) continue
                val dst = missing * Protocol.MAX_PAYLOAD
                System.arraycopy(parity, c * Protocol.MAX_PAYLOAD, buffer, dst, Protocol.MAX_PAYLOAD)
                i = c
                while (i < count) {
                    if (i != missing) {
                        val src = i * Protocol.MAX_PAYLOAD
                        val n = sizeOf(i)
                        for (b in 0 until n) buffer[dst + b] = (buffer[dst + b].toInt() xor buffer[src + b].toInt()).toByte()
                    }
                    i += m
                }
                got[missing] = true
                received++
                recoveredPackets++
                frameRecovered = true
                if (missing == count - 1) lastSize = totalLen - (count - 1) * Protocol.MAX_PAYLOAD
            }
        }
        if (received == count) {
            frameLength = (count - 1) * Protocol.MAX_PAYLOAD + lastSize
            received = count + 1  // marca como entregue: pacotes repetidos do mesmo quadro não o entregam de novo
            return true
        }
        return false
    }
}
