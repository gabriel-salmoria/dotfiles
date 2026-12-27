package com.voidrose.wllink

import android.app.Activity
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.widget.Toast

/**
 * Optional "Save As…" trampoline triggered from a received-file notification action.
 * Opens Android's native document picker so the user can copy the file into any folder.
 */
class SaveAsActivity : Activity() {
    private var srcUri: Uri? = null
    private val REQ_SAVE = 202

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        @Suppress("DEPRECATION")
        srcUri = intent?.getParcelableExtra("src_uri")
        val name = intent?.getStringExtra("name") ?: "file"
        val mime = intent?.getStringExtra("mime") ?: "*/*"
        if (srcUri == null) { finish(); return }

        val pick = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = mime
            putExtra(Intent.EXTRA_TITLE, name)
        }
        @Suppress("DEPRECATION")
        startActivityForResult(pick, REQ_SAVE)
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        val dst = data?.data
        val src = srcUri
        if (requestCode == REQ_SAVE && resultCode == RESULT_OK && src != null && dst != null) {
            try {
                contentResolver.openInputStream(src)?.use { inp ->
                    contentResolver.openOutputStream(dst)?.use { out ->
                        inp.copyTo(out, 64 * 1024)
                    }
                }
                Toast.makeText(this, "Saved file", Toast.LENGTH_SHORT).show()
            } catch (_: Exception) {
                Toast.makeText(this, "Save failed", Toast.LENGTH_SHORT).show()
            }
        }
        finish()
    }
}
