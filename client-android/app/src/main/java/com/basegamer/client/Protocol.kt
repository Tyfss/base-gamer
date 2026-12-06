package com.basegamer.client

/**
 * Protocolo de rede do Base Gamer (versão 10). Espelho de host/src/protocol.h — veja lá a descrição completa.
 * Todos os números são little-endian.
 */
object Protocol {
    const val DEFAULT_PORT = 47800
    const val VIDEO_HEADER_SIZE = 28
    const val MAX_PAYLOAD = 1200
    const val CONTROL_MESSAGE_SIZE = 16

    const val MSG_VIDEO: Byte = 0x01
    /** Paridade da correção de erros do vídeo (veja host/src/protocol.h). */
    const val MSG_VIDEO_FEC: Byte = 0x0E
    const val FEC_HEADER_SIZE = 32
    const val MSG_PONG: Byte = 0x02
    const val MSG_AUDIO: Byte = 0x03
    const val MSG_DISCOVER_REPLY: Byte = 0x04
    const val MSG_DISCOVER: Byte = 0x15
    const val PROTOCOL_VERSION = 13

    // Biblioteca de jogos (v12). Celular -> PC (assinadas) e PC -> celular (cifradas, fluxo "LIB").
    const val MSG_LIB_LIST: Byte = 0x08
    const val MSG_COVER: Byte = 0x09
    const val MSG_LAUNCH_RESULT: Byte = 0x0A
    const val MSG_LIB_REQUEST: Byte = 0x18
    const val MSG_COVER_REQUEST: Byte = 0x19
    const val MSG_LAUNCH: Byte = 0x1A
    const val MSG_CLOSE_GAME: Byte = 0x1B
    const val MSG_FOCUS_GAME: Byte = 0x1C
    const val MSG_KEYS: Byte = 0x1D
    /** Energia do PC: [len]["suspender"|"desligar"|"reiniciar"] (PC 1.6+). */
    const val MSG_POWER: Byte = 0x22
    // Mouse e teclado (veja host/src/protocol.h).
    const val MSG_CURSOR_POS: Byte = 0x0B
    const val MSG_CURSOR_SHAPE: Byte = 0x0C
    const val MSG_MOUSE: Byte = 0x1E
    const val MSG_KEYBOARD: Byte = 0x1F
    const val MSG_CURSOR_SHAPE_REQUEST: Byte = 0x20
    const val MOUSE_MESSAGE_SIZE = 20
    // Dados do PC para o resumo (placa, processador, encoder, formato, Windows), separados por TAB.
    const val MSG_HOST_INFO: Byte = 0x0D
    const val MSG_HOST_INFO_REQUEST: Byte = 0x21
    /** v9: vídeo, áudio e PONG chegam cifrados: [tipo][contador 8][dados cifrados][etiqueta 16]. */
    const val SEAL_OVERHEAD = 8 + 16

    // Segurança (v8): pareamento e assinatura dos comandos. Veja Auth.kt.
    const val MSG_AUTH_CHALLENGE: Byte = 0x05
    const val MSG_AUTH_RESULT: Byte = 0x06
    const val MSG_AUTH_REQUEST: Byte = 0x16
    const val MSG_AUTH_PROOF: Byte = 0x17
    const val NONCE_SIZE = 16
    /** Contador (4) + assinatura (12), no fim de toda mensagem do celular para o PC. */
    const val MAC_TRAILER_SIZE = 16
    const val AUDIO_HEADER_SIZE = 20
    const val MSG_HELLO: Byte = 0x10
    const val MSG_KEYFRAME_REQUEST: Byte = 0x11
    const val MSG_PING: Byte = 0x12
    const val MSG_INPUT: Byte = 0x13
    const val INPUT_MESSAGE_SIZE = 24
    const val MSG_REPORT: Byte = 0x14
    const val REPORT_MESSAGE_SIZE = 24

    const val FLAG_KEYFRAME = 0x01
    const val FLAG_HEVC = 0x02
    const val HELLO_FLAG_AUDIO = 0x01
    const val HELLO_FLAG_HEVC = 0x02
    const val HELLO_FLAG_CURSOR = 0x04
    /** Wi-Fi 2,4 GHz: PC usa o perfil leve (60 fps / até 15 Mbps) e manda os quadros grandes mais devagar. */
    const val HELLO_FLAG_SLOW_WIFI = 0x08

    fun u16(b: ByteArray, o: Int): Int =
        (b[o].toInt() and 0xFF) or ((b[o + 1].toInt() and 0xFF) shl 8)

    fun u32(b: ByteArray, o: Int): Long {
        var v = 0L
        for (i in 3 downTo 0) v = (v shl 8) or (b[o + i].toLong() and 0xFF)
        return v
    }

    fun i64(b: ByteArray, o: Int): Long {
        var v = 0L
        for (i in 7 downTo 0) v = (v shl 8) or (b[o + i].toLong() and 0xFF)
        return v
    }

    fun put16(b: ByteArray, o: Int, value: Int) {
        b[o] = value.toByte(); b[o + 1] = (value shr 8).toByte()
    }

    fun put32(b: ByteArray, o: Int, value: Int) {
        for (i in 0 until 4) b[o + i] = (value ushr (8 * i)).toByte()
    }

    fun put64(b: ByteArray, o: Int, value: Long) {
        for (i in 0 until 8) b[o + i] = (value ushr (8 * i)).toByte()
    }

    /** Relógio monotônico do celular, em microssegundos. */
    fun nowUs(): Long = System.nanoTime() / 1000
}
