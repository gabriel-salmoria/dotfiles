package com.voidrose.wllink

import android.app.Activity
import android.app.NotificationManager
import android.content.ClipData
import android.content.ClipboardManager
import android.os.Bundle
import android.widget.Toast

/**
 * 1-frame transparent trampoline invoked from the "Clipboard from Arch" notification.
 * Running briefly in foreground guarantees ClipboardManager.setPrimaryClip succeeds even
 * under Xiaomi MIUI/HyperOS background clipboard restrictions.
 */
class CopyClipActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val txt = intent?.getStringExtra("text") ?: LinkService.uiState.lastPcClip
        if (txt.isNotEmpty()) {
            try {
                val cm = getSystemService(ClipboardManager::class.java)
                cm.setPrimaryClip(ClipData.newPlainText("wllink", txt))
                Toast.makeText(this, "Copied to clipboard", Toast.LENGTH_SHORT).show()
            } catch (_: Exception) {}
        }
        getSystemService(NotificationManager::class.java).cancel(LinkService.CLIP_NOTIF_ID)
        finish()
    }
}
