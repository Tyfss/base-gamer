package com.basegamer.client

import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.SocketTimeoutException

/** Um PC que respondeu na rede de casa. */
data class FoundPc(
    val id: String,
    val name: String,
    val ip: String,
    val port: Int,
    val publicAddr: String? = null, // "ip:porta" de fora de casa, se o PC conseguiu abrir a porta
)

/**
 * Procura PCs com o Base Gamer na rede: manda um "tem alguém aí?" para a rede toda (broadcast)
 * e junta as respostas que chegarem em [timeoutMs].
 * Chamar fora da thread principal (usa a rede).
 */
object Discovery {
    fun scan(timeoutMs: Int = 700, port: Int = Protocol.DEFAULT_PORT): List<FoundPc> {
        val found = LinkedHashMap<String, FoundPc>()
        try {
            DatagramSocket().use { sock ->
                sock.broadcast = true
                sock.soTimeout = 100
                val msg = ByteArray(Protocol.CONTROL_MESSAGE_SIZE)
                msg[0] = Protocol.MSG_DISCOVER
                val target = InetAddress.getByName("255.255.255.255")
                // manda 2 vezes (pacotes de broadcast às vezes se perdem no Wi-Fi)
                repeat(2) { sock.send(DatagramPacket(msg, msg.size, target, port)) }

                val buf = ByteArray(256)
                val packet = DatagramPacket(buf, buf.size)
                val end = System.currentTimeMillis() + timeoutMs
                while (System.currentTimeMillis() < end) {
                    packet.length = buf.size
                    try {
                        sock.receive(packet)
                    } catch (_: SocketTimeoutException) {
                        continue
                    }
                    val len = packet.length
                    if (len < 21 || buf[0] != Protocol.MSG_DISCOVER_REPLY) continue
                    val pcPort = Protocol.u16(buf, 2)
                    val id = String(buf, 4, 16, Charsets.US_ASCII)
                    val nameLen = (buf[20].toInt() and 0xFF).coerceAtMost(len - 21)
                    val name = String(buf, 21, nameLen, Charsets.UTF_8)
                    val ip = packet.address.hostAddress ?: continue
                    var pub: String? = null
                    val pubAt = 21 + nameLen
                    if (len > pubAt) {
                        val pl = (buf[pubAt].toInt() and 0xFF).coerceAtMost(len - pubAt - 1)
                        if (pl > 0) pub = String(buf, pubAt + 1, pl, Charsets.US_ASCII)
                    }
                    found[id] = FoundPc(id, name, ip, pcPort, pub)
                }
            }
        } catch (_: Exception) {
            // sem Wi-Fi / rede bloqueando broadcast: só não acha nada
        }
        return found.values.toList()
    }
}
