package com.voidrose.wllink

import android.app.Activity
import android.content.ClipboardManager
import android.content.Intent
import android.os.Bundle
import android.widget.Toast
import androidx.core.content.ContextCompat

/**
 * 1-frame transparent trampoline invoked from the "Clip -> Arch" Quick Settings tile.
 * Android 10+ requires active window focus to read ClipboardManager.getPrimaryClip();
 * reading in onWindowFocusChanged(true) works reliably on Android 13/14/15 & HyperOS.
 */
class SendClipActivity : Activity() {
    private var sent = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!hasFocus || sent) return
        sent = true
        val cm = getSystemService(ClipboardManager::class.java)
        val txt = try {
            cm.primaryClip?.getItemAt(0)?.coerceToText(this)?.toString()
        } catch (_: Exception) {
            null
        }
        if (!txt.isNullOrEmpty()) {
            val i = Intent(this, LinkService::class.java).apply {
                action = LinkService.ACTION_SEND_CLIP
                putExtra("text", txt)
            }
            if (LinkService.instance != null && LinkService.uiState.connected) {
                startService(i)
            } else {
                ContextCompat.startForegroundService(this, i)
            }
            Toast.makeText(this, "Sending clipboard…", Toast.LENGTH_SHORT).show()
        } else {
            Toast.makeText(this, "Clipboard empty", Toast.LENGTH_SHORT).show()
        }
        finish()
    }
}
