package com.basegamer.client

import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress

/**
 * "Acorda" o PC (Wake-on-LAN): manda o "pacote mágico" (6x 0xFF + 16x o endereço físico da placa de rede).
 * A placa do PC, mesmo com ele suspenso, reconhece e liga o PC.
 *  - Na rede de casa: para todo mundo da rede (broadcast).
 *  - Pela internet: direto para o IPv6 do PC (só funciona se a internet da casa tiver IPv6 e o roteador deixar
 *    o sinal entrar; o programa do PC pede isso ao roteador).
 */
object WakeOnLan {
    private fun packet(mac: String): ByteArray? {
        val m = mac.split(':').mapNotNull { it.toIntOrNull(16)?.toByte() }
        if (m.size != 6) return null
        val pkt = ByteArray(6 + 16 * 6)
        for (i in 0 until 6) pkt[i] = 0xFF.toByte()
        for (r in 0 until 16) for (i in 0 until 6) pkt[6 + r * 6 + i] = m[i]
        return pkt
    }

    /** Devolve quantos envios deram certo. [lan] = mandar também pela rede de casa (celular no Wi-Fi). */
    fun send(macs: List<String>, knownIps: List<String>, ip6s: List<String>, lan: Boolean): Int {
        val targets = mutableListOf<InetAddress>()
        if (lan) {
            val v4 = mutableSetOf("255.255.255.255")
            for (ip in knownIps) {
                val p = ip.split('.')
                if (p.size == 4) {
                    v4.add("${p[0]}.${p[1]}.${p[2]}.255")  // broadcast da rede (ex.: 192.168.1.255)
                    v4.add(ip)                              // e direto para o IP do PC
                }
            }
            for (t in v4) try { targets.add(InetAddress.getByName(t)) } catch (_: Exception) {}
        }
        for (ip in ip6s) try { targets.add(InetAddress.getByName(ip)) } catch (_: Exception) {}
        var sent = 0
        try {
            DatagramSocket().use { s ->
                s.broadcast = true
                for (mac in macs) {
                    val pkt = packet(mac) ?: continue
                    repeat(3) {
                        for (t in targets) for (port in intArrayOf(9, 7)) {
                            try {
                                s.send(DatagramPacket(pkt, pkt.size, t, port))
                                sent++
                            } catch (_: Exception) {}
                        }
                    }
                }
            }
        } catch (_: Exception) {}
        return sent
    }
}
