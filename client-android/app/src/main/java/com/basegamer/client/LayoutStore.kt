package com.basegamer.client

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject

/**
 * Ajuste de um botão/analógico num layout. Posição = centro, em fração da tela (0..1),
 * para o layout servir em celulares com tamanhos diferentes. x/y < 0 = posição padrão.
 */
data class ItemCfg(
    var x: Float = -1f,
    var y: Float = -1f,
    var scale: Float = 1f,     // tamanho (1 = padrão)
    var alpha: Float = 1f,     // opacidade (0.15..1)
    var hidden: Boolean = false,
    var floating: Boolean? = null, // só analógicos: nasce onde o dedo encosta?
)

/** Um layout salvo de controles na tela (ex.: "HADES"). */
class ControlLayout(
    var name: String,
    val items: MutableMap<String, ItemCfg> = mutableMapOf(),
) {
    fun cfg(id: String): ItemCfg = items.getOrPut(id) { ItemCfg() }
    fun peek(id: String): ItemCfg? = items[id]

    fun copy(): ControlLayout = ControlLayout(name, items.mapValues { it.value.copy() }.toMutableMap())

    fun toJson(): JSONObject = JSONObject().apply {
        put("name", name)
        val o = JSONObject()
        for ((id, c) in items) {
            o.put(id, JSONObject().apply {
                put("x", c.x.toDouble()); put("y", c.y.toDouble())
                put("s", c.scale.toDouble()); put("a", c.alpha.toDouble())
                put("h", c.hidden)
                c.floating?.let { put("f", it) }
            })
        }
        put("items", o)
    }

    companion object {
        const val DEFAULT_NAME = "PADRÃO"

        /**
         * Layout padrão: tudo na posição original; D-pad, L3 e R3 escondidos (na maioria dos jogos o analógico
         * faz o papel do D-pad, e L3/R3 são pouco usados) — dá para mostrar no editor.
         */
        fun default() = ControlLayout(DEFAULT_NAME).apply {
            cfg("DPAD").hidden = true
            cfg("L3").hidden = true
            cfg("R3").hidden = true
        }

        fun fromJson(j: JSONObject): ControlLayout {
            val l = ControlLayout(j.optString("name", "SEM NOME"))
            val o = j.optJSONObject("items") ?: return l
            for (id in o.keys()) {
                val c = o.getJSONObject(id)
                l.items[id] = ItemCfg(
                    x = c.optDouble("x", -1.0).toFloat(),
                    y = c.optDouble("y", -1.0).toFloat(),
                    scale = c.optDouble("s", 1.0).toFloat(),
                    alpha = c.optDouble("a", 1.0).toFloat(),
                    hidden = c.optBoolean("h", false),
                    floating = if (c.has("f")) c.getBoolean("f") else null,
                )
            }
            return l
        }
    }
}

/** Layouts salvos no celular (por nome) e qual foi usado por último. */
class LayoutStore(context: Context) {
    private val prefs = context.getSharedPreferences("basegamer", Context.MODE_PRIVATE)

    fun all(): List<ControlLayout> {
        val arr = try { JSONArray(prefs.getString("layouts", "[]")) } catch (_: Exception) { JSONArray() }
        return (0 until arr.length()).mapNotNull {
            try { ControlLayout.fromJson(arr.getJSONObject(it)) } catch (_: Exception) { null }
        }
    }

    /** Layout pelo nome; o padrão (ou nome desconhecido) devolve o padrão. */
    fun get(name: String?): ControlLayout =
        all().firstOrNull { it.name == name } ?: ControlLayout.default()

    fun save(layout: ControlLayout) {
        val list = all().filter { it.name != layout.name } + layout
        write(list)
        lastUsed = layout.name
    }

    fun delete(name: String) {
        write(all().filter { it.name != name })
        if (lastUsed == name) lastUsed = ControlLayout.DEFAULT_NAME
    }

    fun rename(old: String, new: String) {
        // Se já existir um layout com o novo nome, o renomeado fica no lugar dele.
        val list = all().filter { it.name != new }.map { if (it.name == old) it.also { l -> l.name = new } else it }
        write(list)
        if (lastUsed == old) lastUsed = new
    }

    var lastUsed: String
        get() = prefs.getString("last_layout", ControlLayout.DEFAULT_NAME) ?: ControlLayout.DEFAULT_NAME
        set(v) { prefs.edit().putString("last_layout", v).apply() }

    private fun write(list: List<ControlLayout>) {
        val arr = JSONArray()
        list.forEach { arr.put(it.toJson()) }
        prefs.edit().putString("layouts", arr.toString()).apply()
    }
}
