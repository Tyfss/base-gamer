package com.basegamer.client

import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress

/**
 * "Acorda" o PC pela rede de casa (Wake-on-LAN): manda o "pacote mágico" (6x 0xFF + 16x o endereço físico da
 * placa de rede) para todo mundo na rede. A placa do PC, mesmo suspenso, reconhece e liga o PC.
 * Só funciona na mesma rede do PC e com o Wake-on-LAN ativado (veja AJUDA E DICAS).
 */
object WakeOnLan {
    fun send(macs: List<String>, knownIps: List<String>): Boolean {
        val targets = mutableSetOf("255.255.255.255")
        // Também o "broadcast" da sub-rede de cada IP conhecido do PC (ex.: 192.168.1.255).
        for (ip in knownIps) {
            val p = ip.split('.')
            if (p.size == 4) targets.add("${p[0]}.${p[1]}.${p[2]}.255")
        }
        var sent = false
        try {
            DatagramSocket().use { s ->
                s.broadcast = true
                for (mac in macs) {
                    val m = mac.split(':').mapNotNull { it.toIntOrNull(16)?.toByte() }
                    if (m.size != 6) continue
                    val pkt = ByteArray(6 + 16 * 6)
                    for (i in 0 until 6) pkt[i] = 0xFF.toByte()
                    for (r in 0 until 16) for (i in 0 until 6) pkt[6 + r * 6 + i] = m[i]
                    repeat(3) {
                        for (t in targets) for (port in intArrayOf(9, 7)) {
                            try {
                                s.send(DatagramPacket(pkt, pkt.size, InetAddress.getByName(t), port))
                                sent = true
                            } catch (_: Exception) {}
                        }
                    }
                }
            }
        } catch (_: Exception) {}
        return sent
    }
}
