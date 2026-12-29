package com.voidrose.wllink

import android.app.Activity
import android.content.ClipData
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import androidx.core.content.ContextCompat

class ShareClipboardActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (intent?.action == Intent.ACTION_SEND) {
            @Suppress("DEPRECATION")
            val uri: Uri? = intent.getParcelableExtra(Intent.EXTRA_STREAM)
            val text: String? = intent.getStringExtra(Intent.EXTRA_TEXT)
            if (uri != null || !text.isNullOrEmpty()) {
                val svc = Intent(this, LinkService::class.java).apply {
                    action = LinkService.ACTION_COPY_TO_CLIP
                    if (uri != null) {
                        putExtra("uri", uri)
                        clipData = ClipData.newRawUri("", uri)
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
        }
        finish()
    }
}
