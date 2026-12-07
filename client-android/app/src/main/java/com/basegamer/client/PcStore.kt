package com.basegamer.client

import android.content.Context
import android.net.Uri
import org.json.JSONArray
import org.json.JSONObject

/** Um PC salvo (adicionado pelo QR code ou ao conectar pela primeira vez). */
data class SavedPc(
    val id: String,          // identidade do PC (16 caracteres), igual no QR e na descoberta
    val name: String,
    val port: Int,
    val ips: List<String>,   // IPs conhecidos (o atual é descoberto na hora, se estiver na mesma rede)
    val pairKey: String? = null,   // chave do QR code (só até o primeiro acesso dar certo)
    val deviceKey: String? = null, // chave própria deste celular, entregue pelo PC no primeiro acesso
    val publicAddr: String? = null, // "ip:porta" para jogar fora de casa (vem do QR e é atualizado pela rede de casa)
    val macs: List<String> = emptyList(), // placas de rede do PC, para ligar com Wake-on-LAN (PC 1.6+)
    val ip6s: List<String> = emptyList(), // IPv6 do PC: para tentar ligar de fora de casa (PC 1.6+)
) {
    /** Sem nenhuma chave: precisa ler o QR code (PCs salvos antes da versão com segurança). */
    val needsQr: Boolean get() = Auth.fromHex(deviceKey) == null && Auth.fromHex(pairKey) == null
}

/** Lista de PCs salvos no celular. */
class PcStore(context: Context) {
    private val prefs = context.getSharedPreferences("basegamer", Context.MODE_PRIVATE)

    fun all(): List<SavedPc> {
        val raw = prefs.getString("saved_pcs", null) ?: return emptyList()
        return try {
            val arr = JSONArray(raw)
            (0 until arr.length()).map { i ->
                val o = arr.getJSONObject(i)
                val ipsArr = o.optJSONArray("ips") ?: JSONArray()
                SavedPc(
                    id = o.getString("id"),
                    name = o.optString("name", "PC"),
                    port = o.optInt("port", Protocol.DEFAULT_PORT),
                    ips = (0 until ipsArr.length()).map { ipsArr.getString(it) },
                    pairKey = o.optString("pairKey", "").ifEmpty { null },
                    deviceKey = o.optString("deviceKey", "").ifEmpty { null },
                    publicAddr = o.optString("publicAddr", "").ifEmpty { null },
                    macs = o.optString("macs", "").split(',').filter { it.length == 17 },
                    ip6s = o.optString("ip6s", "").split(',').filter { it.contains(':') },
                )
            }
        } catch (_: Exception) {
            emptyList()
        }
    }

    /** Salva (ou atualiza, se já existir um com o mesmo id). */
    fun save(pc: SavedPc) {
        val list = all().filter { it.id != pc.id } + pc
        write(list)
    }

    fun remove(id: String) = write(all().filter { it.id != id })

    fun get(id: String): SavedPc? = all().firstOrNull { it.id == id }

    /** Primeiro acesso deu certo: guarda a chave do celular e descarta a do QR code. */
    fun setDeviceKey(id: String, keyHex: String) {
        val pc = get(id) ?: return
        save(pc.copy(deviceKey = keyHex, pairKey = null))
    }

    /** Guarda as placas de rede do PC (para ligar ele depois com Wake-on-LAN). */
    fun setWake(id: String, macs: List<String>, ip6s: List<String>) {
        val pc = get(id) ?: return
        if (pc.macs != macs || pc.ip6s != ip6s) save(pc.copy(macs = macs, ip6s = ip6s))
    }

    /** O PC recusou (celular removido lá, ou QR code trocado): apaga as chaves; precisa ler o QR de novo. */
    fun clearKeys(id: String) {
        val pc = get(id) ?: return
        save(pc.copy(deviceKey = null, pairKey = null))
    }

    private fun write(list: List<SavedPc>) {
        val arr = JSONArray()
        for (pc in list) {
            arr.put(JSONObject().apply {
                put("id", pc.id)
                put("name", pc.name)
                put("port", pc.port)
                put("ips", JSONArray(pc.ips))
                pc.pairKey?.let { put("pairKey", it) }
                pc.deviceKey?.let { put("deviceKey", it) }
                pc.publicAddr?.let { put("publicAddr", it) }
                if (pc.macs.isNotEmpty()) put("macs", pc.macs.joinToString(","))
                if (pc.ip6s.isNotEmpty()) put("ip6s", pc.ip6s.joinToString(","))
            })
        }
        prefs.edit().putString("saved_pcs", arr.toString()).apply()
    }

    companion object {
        /** Lê o conteúdo do QR code do PC: basegamer://pc?v=1&id=..&name=..&port=..&ips=a,b&key=.. */
        fun parseQr(text: String): SavedPc? {
            return try {
                val uri = Uri.parse(text)
                if (uri.scheme != "basegamer" || uri.host != "pc") return null
                val id = uri.getQueryParameter("id") ?: return null
                if (id.length != 16) return null
                val key = uri.getQueryParameter("key")?.lowercase()
                if (Auth.fromHex(key) == null) return null  // QR de uma versão antiga do programa do PC
                SavedPc(
                    id = id,
                    name = uri.getQueryParameter("name") ?: "PC",
                    port = uri.getQueryParameter("port")?.toIntOrNull() ?: Protocol.DEFAULT_PORT,
                    ips = (uri.getQueryParameter("ips") ?: "").split(',').map { it.trim() }.filter { it.isNotEmpty() },
                    pairKey = key,
                    publicAddr = uri.getQueryParameter("pub")?.takeIf { it.contains(':') },
                )
            } catch (_: Exception) {
                null
            }
        }
    }
}
