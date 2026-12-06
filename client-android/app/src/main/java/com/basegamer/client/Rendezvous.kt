package com.basegamer.client

import android.util.Log
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.HttpURLConnection
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.SocketTimeoutException
import java.net.URL

/**
 * Ponto de encontro para jogar fora de casa (funciona mesmo com CGNAT). Espelho de host/src/remote.cpp.
 *
 * 1. O celular descobre o próprio endereço na internet (STUN), usando o MESMO socket do jogo.
 * 2. Deixa um recado no canal secreto deste celular no ntfy.sh: R2 <nonce> <endereços cifrados> <assinatura>
 *    (IPv4 e, se houver, IPv6).
 * 3. O PC (escutando o canal) responde com os endereços dele: P2 <nonce> <endereços cifrados> <assinatura>
 *    (IPv4 público, endereço interno da operadora com porta aberta, IPv6) e começa a mandar pacotes para
 *    o celular para abrir o caminho do lado dele.
 * 4. O celular tenta se autenticar em cada endereço, alternando; vale o primeiro que responder.
 * Os endereços vão cifrados e assinados com a chave deste celular: o ntfy.sh só vê texto embaralhado.
 */
object Rendezvous {
    private const val TAG = "BaseGamer"
    private const val SERVER = "https://ntfy.sh"

    /** [pcs] = endereços em que o PC pode estar (IPv4 público, interno da operadora, IPv6), na ordem a tentar. */
    class Result(val pcs: List<InetSocketAddress>, val error: String?)

    fun topic(deviceKey: ByteArray): String =
        "bg" + Auth.toHex(Auth.hmac(deviceKey, Auth.label("BG-TOPIC"))).substring(0, 24)

    private fun hexBytes(h: String): ByteArray? {
        if (h.length % 2 != 0) return null
        return try {
            ByteArray(h.length / 2) { i -> h.substring(i * 2, i * 2 + 2).toInt(16).toByte() }
        } catch (_: NumberFormatException) {
            null
        }
    }

    /** O celular tem endereço IPv6 de internet (2000::/3) agora? */
    private fun hasGlobalIpv6(): Boolean = try {
        java.net.NetworkInterface.getNetworkInterfaces()?.toList().orEmpty().any { ni ->
            ni.isUp && !ni.isLoopback && ni.inetAddresses.toList().any {
                it is java.net.Inet6Address && (it.address[0].toInt() and 0xE0) == 0x20
            }
        }
    } catch (_: Exception) { false }

    /** Endereço em texto: "ip:porta" (IPv4) ou "[ip]:porta" (IPv6). */
    fun epText(a: InetSocketAddress): String =
        if (a.address is java.net.Inet6Address) "[${a.address.hostAddress?.substringBefore('%')}]:${a.port}"
        else "${a.address.hostAddress}:${a.port}"

    private fun parseEp(t: String): InetSocketAddress? {
        val colon = t.lastIndexOf(':')
        if (colon <= 0) return null
        val port = t.substring(colon + 1).toIntOrNull() ?: return null
        if (port !in 1..65535) return null
        var host = t.substring(0, colon)
        if (host.startsWith("[") && host.endsWith("]")) host = host.substring(1, host.length - 1)
        else if (host.contains(':')) return null
        // Só números (sem nome para resolver): getByName não vai à internet.
        if (!host.all { it.isDigit() || it == '.' || it == ':' || it in 'a'..'f' || it in 'A'..'F' }) return null
        return try { InetSocketAddress(InetAddress.getByName(host), port) } catch (_: Exception) { null }
    }

    /** Máscara para cifrar os endereços (blocos de 32 bytes). */
    private fun pad(key: ByteArray, label: String, nonce: ByteArray, len: Int): ByteArray {
        val out = ByteArray(len)
        var i = 0
        var o = 0
        while (o < len) {
            val b = Auth.hmac(key, Auth.label(label), nonce, byteArrayOf(i.toByte()))
            val n = minOf(32, len - o)
            System.arraycopy(b, 0, out, o, n)
            o += n
            i++
        }
        return out
    }

    /**
     * Pergunta a um servidor STUN de onde a internet vê este socket.
     * [v6] = pelo IPv6 (sem CGNAT: o endereço é do próprio celular); senão IPv4. Mesmo em rede móvel
     * só-IPv6, o Android traduz o IPv4 sozinho (464XLAT).
     */
    fun stun(sock: DatagramSocket, host: String, port: Int, v6: Boolean = false, tries: Int = 3): InetSocketAddress? {
        val ip = try {
            InetAddress.getAllByName(host).firstOrNull {
                if (v6) it is java.net.Inet6Address else it is java.net.Inet4Address
            }
        } catch (_: Exception) { null } ?: return null
        val server = InetSocketAddress(ip, port)
        val req = ByteArray(20)
        req[1] = 0x01
        req[4] = 0x21; req[5] = 0x12; req[6] = 0xA4.toByte(); req[7] = 0x42
        System.arraycopy(Auth.randomBytes(12), 0, req, 8, 12)
        val buf = ByteArray(512)
        val rx = DatagramPacket(buf, buf.size)
        repeat(tries) {
            try { sock.send(DatagramPacket(req, req.size, server)) } catch (_: Exception) { return null }
            val end = System.currentTimeMillis() + 800
            while (System.currentTimeMillis() < end) {
                rx.length = buf.size
                try { sock.receive(rx) } catch (_: SocketTimeoutException) { continue } catch (_: Exception) { return null }
                val n = rx.length
                if (n < 20 || buf[0].toInt() != 0x01 || buf[1].toInt() != 0x01) continue
                if (!Auth.sameBytes(buf, 8, req.copyOfRange(8, 20), 12)) continue
                val len = ((buf[2].toInt() and 0xFF) shl 8) or (buf[3].toInt() and 0xFF)
                var p = 20
                val endp = minOf(n, 20 + len)
                var found: InetSocketAddress? = null
                while (p + 4 <= endp) {
                    val type = ((buf[p].toInt() and 0xFF) shl 8) or (buf[p + 1].toInt() and 0xFF)
                    val alen = ((buf[p + 2].toInt() and 0xFF) shl 8) or (buf[p + 3].toInt() and 0xFF)
                    val v = p + 4
                    if (v + alen > endp) break
                    if ((type == 0x0020 || type == 0x0001) && alen >= 20 && buf[v + 1].toInt() == 0x02) {
                        var pt = ((buf[v + 2].toInt() and 0xFF) shl 8) or (buf[v + 3].toInt() and 0xFF)
                        val a = ByteArray(16) { buf[v + 4 + it] }
                        if (type == 0x0020) {
                            pt = pt xor 0x2112
                            for (k in 0 until 16) a[k] = (a[k].toInt() xor buf[4 + k].toInt()).toByte()
                        }
                        found = InetSocketAddress(InetAddress.getByAddress(a), pt)
                        if (type == 0x0020) return found
                    } else if ((type == 0x0020 || type == 0x0001) && alen >= 8 && buf[v + 1].toInt() == 0x01) {
                        var pt = ((buf[v + 2].toInt() and 0xFF) shl 8) or (buf[v + 3].toInt() and 0xFF)
                        val a = ByteArray(4) { buf[v + 4 + it] }
                        if (type == 0x0020) {
                            pt = pt xor 0x2112
                            a[0] = (a[0].toInt() xor 0x21).toByte(); a[1] = (a[1].toInt() xor 0x12).toByte()
                            a[2] = (a[2].toInt() xor 0xA4).toByte(); a[3] = (a[3].toInt() xor 0x42).toByte()
                        }
                        found = InetSocketAddress(InetAddress.getByAddress(a), pt)
                        if (type == 0x0020) return found
                    }
                    p += 4 + ((alen + 3) and 3.inv())
                }
                if (found != null) return found
            }
        }
        return null
    }

    private fun post(topic: String, body: String): String? {
        val c = URL("$SERVER/$topic").openConnection() as HttpURLConnection
        return try {
            c.requestMethod = "POST"
            c.connectTimeout = 5000
            c.readTimeout = 5000
            c.doOutput = true
            c.outputStream.use { it.write(body.toByteArray()) }
            if (c.responseCode != 200) return null
            val resp = c.inputStream.bufferedReader().readText()
            jsonStr(resp, "id")
        } catch (e: Exception) {
            Log.w(TAG, "ntfy post", e)
            null
        } finally {
            c.disconnect()
        }
    }

    private fun poll(topic: String, sinceId: String): List<String> {
        val c = URL("$SERVER/$topic/json?poll=1&since=$sinceId").openConnection() as HttpURLConnection
        return try {
            c.connectTimeout = 5000
            c.readTimeout = 5000
            if (c.responseCode != 200) return emptyList()
            c.inputStream.bufferedReader().readLines()
        } catch (_: Exception) {
            emptyList()
        } finally {
            c.disconnect()
        }
    }

    private fun jsonStr(line: String, key: String): String? {
        val k = "\"$key\":\""
        val p = line.indexOf(k)
        if (p < 0) return null
        val s = p + k.length
        val e = line.indexOf('"', s)
        return if (e < 0) null else line.substring(s, e)
    }

    /**
     * Acha o PC pela internet. Bloqueia por até ~10 s; chamar na thread de rede, com o socket do jogo
     * (o endereço descoberto pelo STUN só vale para este socket).
     */
    fun find(sock: DatagramSocket, deviceKey: ByteArray, running: () -> Boolean): Result {
        // 1. Meu endereço na internet (dois servidores: se a porta mudar, o NAT da operadora é do tipo difícil).
        val me = stun(sock, "stun.l.google.com", 19302)
            ?: stun(sock, "stun.cloudflare.com", 3478)
            ?: stun(sock, "stun1.l.google.com", 19302)
        val me2 = if (me != null) stun(sock, "stun.cloudflare.com", 3478) else null
        val symmetric = me != null && me2 != null && me2.port != me.port
        // IPv6: caminho sem CGNAT (só se o celular tiver IPv6 de internet nesta rede).
        val me6 = if (hasGlobalIpv6()) stun(sock, "stun.l.google.com", 19302, v6 = true, tries = 2) else null
        Log.i(TAG, "STUN celular: $me / $me2 (simétrico=$symmetric) / IPv6 $me6")
        if (me == null && me6 == null)
            return Result(emptyList(), "Sem internet (não consegui descobrir o endereço do celular pelo STUN).")

        // 2. Recado assinado e cifrado para o PC, com todos os meus endereços.
        val topic = topic(deviceKey)
        val nonce = Auth.randomBytes(16)
        val plain = listOfNotNull(me, me6).joinToString(",") { epText(it) }.toByteArray(Charsets.US_ASCII)
        val p1 = pad(deviceKey, "BG-RDV2-ENC", nonce, plain.size)
        val enc = ByteArray(plain.size) { i -> (plain[i].toInt() xor p1[i].toInt()).toByte() }
        val mac = Auth.hmac(deviceKey, Auth.label("BG-RDV2"), nonce, enc).copyOf(16)
        val nonceHex = Auth.toHex(nonce)
        val id = post(topic, "R2 $nonceHex ${Auth.toHex(enc)} ${Auth.toHex(mac)}")
            ?: return Result(emptyList(), "Não consegui falar com o ponto de encontro (ntfy.sh). Internet bloqueando?")

        // 3. Espera a resposta do PC (até 8 s).
        val end = System.currentTimeMillis() + 8000
        while (running() && System.currentTimeMillis() < end) {
            for (line in poll(topic, id)) {
                val msg = jsonStr(line, "message") ?: continue
                val parts = msg.split(' ')
                if (parts.size != 4 || parts[0] != "P2" || parts[1] != nonceHex) continue
                val enc2 = hexBytes(parts[2]) ?: continue
                val mac2 = hexBytes(parts[3]) ?: continue
                if (enc2.size > 200) continue
                val expect = Auth.hmac(deviceKey, Auth.label("BG-RDV2-PC"), nonce, enc2)
                if (mac2.size != 16 || !Auth.sameBytes(expect, 0, mac2, 16)) continue
                val p2 = pad(deviceKey, "BG-RDV2-ENC-PC", nonce, enc2.size)
                val text = String(ByteArray(enc2.size) { i -> (enc2[i].toInt() xor p2[i].toInt()).toByte() }, Charsets.US_ASCII)
                var pcs = text.split(',').mapNotNull { parseEp(it) }
                // Sem IPv6 aqui: não adianta tentar o IPv6 do PC.
                if (me6 == null) pcs = pcs.filter { it.address !is java.net.Inet6Address }
                if (me == null) pcs = pcs.filter { it.address is java.net.Inet6Address }
                if (pcs.isEmpty()) continue
                Log.i(TAG, "PC pela internet: $text")
                // Abre o caminho do nosso lado também (o PC já está mandando do lado dele).
                val punch = byteArrayOf(0x07)
                repeat(5) { for (a in pcs) try { sock.send(DatagramPacket(punch, 1, a)) } catch (_: Exception) {} }
                return Result(pcs, null)
            }
            try { Thread.sleep(400) } catch (_: InterruptedException) { break }
        }
        val hint = if (symmetric) " (a rede do celular muda a porta a cada destino — tipo de NAT difícil)" else ""
        return Result(emptyList(), "O PC não respondeu pela internet. Ele está ligado com o Base Gamer aberto e atualizado?$hint")
    }
}
