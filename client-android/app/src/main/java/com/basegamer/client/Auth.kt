package com.basegamer.client

import android.content.Context
import android.os.Build
import java.security.SecureRandom
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

/**
 * Segurança da conexão (protocolo v8). Espelho de host/src/net.cpp (handleAuthRequest / handleAuthProof).
 *
 * Duas chaves:
 *  - chave de pareamento: vem no QR code do PC; serve só para o PRIMEIRO acesso;
 *  - chave do celular: o PC cria uma só para este celular no primeiro acesso; é a usada daí em diante.
 *    Remover o celular na lista do PC invalida só ela.
 *
 * Cada conexão: o celular manda um número aleatório, o PC manda outro, e os dois provam que conhecem a
 * chave sem enviá-la (HMAC-SHA256). Dali sai uma chave de sessão que assina todo comando do celular.
 */
object Auth {
    const val KEY_SIZE = 32
    private val random = SecureRandom()

    fun randomBytes(n: Int) = ByteArray(n).also { random.nextBytes(it) }

    fun hmac(key: ByteArray, vararg parts: ByteArray): ByteArray {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(key, "HmacSHA256"))
        for (p in parts) mac.update(p)
        return mac.doFinal()
    }

    fun label(s: String) = s.toByteArray(Charsets.US_ASCII)

    fun toHex(b: ByteArray) = b.joinToString("") { "%02x".format(it.toInt() and 0xFF) }

    fun fromHex(s: String?): ByteArray? {
        if (s == null || s.length != KEY_SIZE * 2) return null
        return try {
            ByteArray(KEY_SIZE) { i -> s.substring(i * 2, i * 2 + 2).toInt(16).toByte() }
        } catch (_: NumberFormatException) {
            null
        }
    }

    /** Comparação que não vaza, pelo tempo, quantos bytes batem. */
    fun sameBytes(a: ByteArray, aOff: Int, b: ByteArray, len: Int): Boolean {
        if (a.size < aOff + len || b.size < len) return false
        var diff = 0
        for (i in 0 until len) diff = diff or (a[aOff + i].toInt() xor b[i].toInt())
        return diff == 0
    }

    /** Identidade deste celular: 16 caracteres aleatórios criados uma vez e guardados. */
    fun deviceId(context: Context): String {
        val prefs = context.getSharedPreferences("basegamer", Context.MODE_PRIVATE)
        prefs.getString("device_id", null)?.let { if (it.length == 16) return it }
        val id = toHex(randomBytes(8))
        prefs.edit().putString("device_id", id).apply()
        return id
    }

    /** Nome que aparece na lista do PC, ex.: "Xiaomi 23117RA68G". */
    fun deviceName(): String {
        val maker = Build.MANUFACTURER.replaceFirstChar { it.uppercase() }
        val model = Build.MODEL
        val name = if (model.startsWith(maker, ignoreCase = true)) model else "$maker $model"
        return name.replace(Regex("[|=\\r\\n]"), " ").take(40)
    }
}

/**
 * Decifra o que vem do PC (vídeo, áudio, PONG). Espelho de AeadKey::seal no PC (protocolo v10):
 * AES-256-CTR + HMAC-SHA256 (16 bytes), "encrypt-then-MAC".
 * Pacote: [tipo][contador 8][dados cifrados][etiqueta 16].
 * Fluxo de chave: AES(id do fluxo 4 | contador 8 | nº do bloco LE 4). Etiqueta: HMAC(macKey, tipo|contador|cifrado).
 * Os objetos de cifra são criados uma vez só (no v9, com AES-GCM, reiniciar a cifra custava ~80 µs por pacote).
 * Usado só pela thread de recepção.
 */
class PacketOpener(sessionKey: ByteArray) {
    private val encKey = Auth.hmac(sessionKey, Auth.label("BG-ENC-PC"))
    private val ecb = javax.crypto.Cipher.getInstance("AES/ECB/NoPadding").apply {
        init(javax.crypto.Cipher.ENCRYPT_MODE, javax.crypto.spec.SecretKeySpec(encKey, "AES"))
    }
    private val mac = Mac.getInstance("HmacSHA256").apply {
        init(SecretKeySpec(Auth.hmac(encKey, Auth.label("BG-MAC")), "HmacSHA256"))
    }
    private var blocks = ByteArray(16 * 128)
    private var stream = ByteArray(16 * 128)
    private val tag = ByteArray(32)
    private val aad = ByteArray(13)

    /**
     * Decifra um QUADRO de vídeo inteiro, no lugar (protocolo v11): [buf] tem [len] bytes = cifrado || etiqueta 16.
     * Devolve o tamanho do vídeo decifrado, ou -1 se a etiqueta não bater (quadro falso/corrompido).
     * Custa 2 chamadas de cifra por quadro, em vez de 2 por pacote.
     */
    fun openFrame(buf: ByteArray, len: Int, frameId: Long, flags: Int, captureUs: Long): Int {
        val cLen = len - 16
        if (cLen < 0) return -1
        Protocol.put32(aad, 0, frameId.toInt())
        aad[4] = flags.toByte()
        Protocol.put64(aad, 5, captureUs)
        mac.update(aad, 0, 13)
        mac.update(buf, 0, cLen)
        mac.doFinal(tag, 0)
        if (!Auth.sameBytes(buf, cLen, tag, 16)) return -1
        // v13: AES-CTR padrão, decifrado pelo AES nativo do Android (instrução do processador), no lugar.
        frameIv[0] = 'V'.code.toByte(); frameIv[1] = 'F'.code.toByte(); frameIv[2] = 'R'.code.toByte(); frameIv[3] = 0
        Protocol.put32(frameIv, 4, frameId.toInt())
        for (i in 8 until 16) frameIv[i] = 0
        if (cLen > 0) {
            ctr.init(javax.crypto.Cipher.DECRYPT_MODE, aesKey, javax.crypto.spec.IvParameterSpec(frameIv))
            ctr.doFinal(buf, 0, cLen, buf, 0)
        }
        return cLen
    }
    private val aesKey = javax.crypto.spec.SecretKeySpec(encKey, "AES")
    private val ctr = javax.crypto.Cipher.getInstance("AES/CTR/NoPadding")
    private val frameIv = ByteArray(16)

    /** Decifra [buf] (n bytes) em [out] no formato antigo (tipo no byte 0). Devolve o tamanho, ou -1 se inválido. */
    fun open(buf: ByteArray, n: Int, out: ByteArray): Int {
        if (n < 1 + Protocol.SEAL_OVERHEAD) return -1
        val sid = when (buf[0]) {
            Protocol.MSG_VIDEO -> 'V'.code shl 16 or ('I'.code shl 8) or 'D'.code
            Protocol.MSG_AUDIO -> 'A'.code shl 16 or ('U'.code shl 8) or 'D'.code
            Protocol.MSG_PONG -> 'P'.code shl 16 or ('O'.code shl 8) or 'N'.code
            Protocol.MSG_LIB_LIST, Protocol.MSG_COVER, Protocol.MSG_LAUNCH_RESULT,
            Protocol.MSG_CURSOR_POS, Protocol.MSG_CURSOR_SHAPE, Protocol.MSG_HOST_INFO ->
                'L'.code shl 16 or ('I'.code shl 8) or 'B'.code
            else -> return -1
        }
        val cLen = n - 9 - 16
        if (cLen > blocks.size) return -1
        // 1. Confere a etiqueta antes de qualquer coisa.
        mac.update(buf, 0, 9 + cLen)
        mac.doFinal(tag, 0)
        if (!Auth.sameBytes(buf, 9 + cLen, tag, 16)) return -1
        // 2. Fluxo de chave (uma chamada AES para todos os blocos) e XOR.
        val nBlocks = (cLen + 15) / 16
        for (i in 0 until nBlocks) {
            val o = i * 16
            blocks[o] = (sid shr 16).toByte(); blocks[o + 1] = (sid shr 8).toByte(); blocks[o + 2] = sid.toByte(); blocks[o + 3] = 0
            System.arraycopy(buf, 1, blocks, o + 4, 8)
            blocks[o + 12] = i.toByte(); blocks[o + 13] = (i shr 8).toByte(); blocks[o + 14] = 0; blocks[o + 15] = 0
        }
        if (nBlocks > 0) ecb.doFinal(blocks, 0, nBlocks * 16, stream, 0)
        for (j in 0 until cLen) out[1 + j] = (buf[9 + j].toInt() xor stream[j].toInt()).toByte()
        out[0] = buf[0]
        return 1 + cLen
    }
}

/**
 * Cifra o teclado (celular -> PC): o que se digita no PC (ex.: senhas) não passa em claro pela rede.
 * Chave = HMAC(sessão, "BG-ENC-PH"); AES-CTR com IV = 'K','B','D',0 | nonce aleatório 8 | contador 4.
 */
class InputCipher(sessionKey: ByteArray) {
    private val key = javax.crypto.spec.SecretKeySpec(Auth.hmac(sessionKey, Auth.label("BG-ENC-PH")), "AES")
    private val ctr = javax.crypto.Cipher.getInstance("AES/CTR/NoPadding")
    private val rnd = java.security.SecureRandom()
    private val iv = ByteArray(16)

    /** Sorteia o nonce (8 bytes em [out] a partir de [nonceAt]) e cifra out[from, from+len) no lugar. */
    @Synchronized fun encrypt(out: ByteArray, nonceAt: Int, from: Int, len: Int) {
        val nonce = ByteArray(8).also { rnd.nextBytes(it) }
        System.arraycopy(nonce, 0, out, nonceAt, 8)
        iv[0] = 'K'.code.toByte(); iv[1] = 'B'.code.toByte(); iv[2] = 'D'.code.toByte(); iv[3] = 0
        System.arraycopy(nonce, 0, iv, 4, 8)
        for (i in 12 until 16) iv[i] = 0
        ctr.init(javax.crypto.Cipher.ENCRYPT_MODE, key, javax.crypto.spec.IvParameterSpec(iv))
        ctr.doFinal(out, from, len, out, from)
    }
}

/**
 * Assina as mensagens do celular: corpo + contador (4 bytes) + 12 bytes de HMAC(chave de sessão, corpo|contador).
 * O contador só cresce, então o PC rejeita pacotes copiados e reenviados por outra pessoa.
 * Pode ser usado por várias threads ao mesmo tempo.
 */
class MessageSigner(private val sessionKey: ByteArray) {
    private val counter = java.util.concurrent.atomic.AtomicInteger(0)
    private val mac = ThreadLocal.withInitial {
        Mac.getInstance("HmacSHA256").apply { init(SecretKeySpec(sessionKey, "HmacSHA256")) }
    }

    /** [out] precisa ter bodyLen + 16 bytes. Devolve o tamanho total. */
    fun sign(out: ByteArray, bodyLen: Int): Int {
        val c = counter.incrementAndGet()
        Protocol.put32(out, bodyLen, c)
        val m = mac.get()!!
        m.reset()
        m.update(out, 0, bodyLen + 4)
        val tag = m.doFinal()
        System.arraycopy(tag, 0, out, bodyLen + 4, 12)
        return bodyLen + Protocol.MAC_TRAILER_SIZE
    }
}
