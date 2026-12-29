package com.voidrose.wllink

import android.app.Activity
import android.content.ClipData
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import androidx.core.content.ContextCompat

class ShareActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val uris = ArrayList<Uri>()
        var text: String? = null

        when (intent?.action) {
            Intent.ACTION_SEND -> {
                @Suppress("DEPRECATION")
                val u: Uri? = intent.getParcelableExtra(Intent.EXTRA_STREAM)
                if (u != null) uris.add(u)
                else text = intent.getStringExtra(Intent.EXTRA_TEXT)
            }
            Intent.ACTION_SEND_MULTIPLE -> {
                @Suppress("DEPRECATION")
                val list: ArrayList<Uri>? = intent.getParcelableArrayListExtra(Intent.EXTRA_STREAM)
                if (list != null) uris.addAll(list)
            }
        }

        if (uris.isNotEmpty() || !text.isNullOrEmpty()) {
            val svc = Intent(this, LinkService::class.java).apply {
                action = LinkService.ACTION_SEND_URIS
                if (uris.isNotEmpty()) {
                    putParcelableArrayListExtra("uris", uris)
                    val cd = ClipData.newRawUri("", uris[0])
                    for (i in 1 until uris.size) cd.addItem(ClipData.Item(uris[i]))
                    clipData = cd
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                }
                if (!text.isNullOrEmpty()) putExtra("text", text)
            }
            if (LinkService.instance != null && LinkService.uiState.connected) {
                startService(svc)
            } else {
                ContextCompat.startForegroundService(this, svc)
            }
        }
        finish()
    }
}
