package com.voidrose.wllink

import android.content.Context
import android.util.Base64

data class PairedHost(
    val host: String,
    val port: Int,
    val pubKey: ByteArray,
    val pubB64: String,
    val name: String
)

class LinkStore(context: Context) {
    private val prefs = context.getSharedPreferences("wllink_store", Context.MODE_PRIVATE)

    fun getOrCreateKeypair(): ByteArray {
        val saved = prefs.getString("local_kp", null)
        if (saved != null) {
            val raw = Base64.decode(saved, Base64.NO_WRAP)
            if (raw.size == 64) return raw
        }
        val kp = NativeBridge.nativeGenerateKeypair()
        prefs.edit().putString("local_kp", Base64.encodeToString(kp, Base64.NO_WRAP)).apply()
        return kp
    }

    fun getPairedHost(): PairedHost? {
        val host = prefs.getString("peer_host", null) ?: return null
        val port = prefs.getInt("peer_port", NativeBridge.DEFAULT_PORT)
        val b64 = prefs.getString("peer_pub", null) ?: return null
        val pub = NativeBridge.nativeB64DecodePub(b64) ?: return null
        val name = prefs.getString("peer_name", "Arch") ?: "Arch"
        return PairedHost(host, port, pub, b64, name)
    }

    fun savePairedHost(host: String, port: Int, pubB64: String, name: String) {
        prefs.edit()
            .putString("peer_host", host)
            .putInt("peer_port", port)
            .putString("peer_pub", pubB64)
            .putString("peer_name", name)
            .apply()
    }

    fun updateHostAddress(host: String, port: Int) {
        prefs.edit().putString("peer_host", host).putInt("peer_port", port).apply()
    }

    fun clearPairedHost() {
        prefs.edit()
            .remove("peer_host")
            .remove("peer_port")
            .remove("peer_pub")
            .remove("peer_name")
            .apply()
    }
}
