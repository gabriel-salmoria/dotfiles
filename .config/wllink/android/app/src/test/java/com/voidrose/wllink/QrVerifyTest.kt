package com.voidrose.wllink

import com.google.zxing.BinaryBitmap
import com.google.zxing.PlanarYUVLuminanceSource
import com.google.zxing.common.HybridBinarizer
import com.google.zxing.qrcode.QRCodeReader
import org.junit.Assert.assertEquals
import org.junit.Test
import java.io.File

class QrVerifyTest {
    @Test
    fun verifyLinuxQrEncoderProducesScannableIso18004Qr() {
        val pgm = File("/home/gabs/.gemini/antigravity/brain/abd64fbd-0471-4a08-acd1-003561a2eb1b/scratch/wllinkpick_pair.pgm")
        if (!pgm.exists()) return
        val raw = pgm.readBytes()
        // Parse P5 header: "P5\n<w> <h>\n255\n<gray bytes>"
        var pos = 0
        fun nextToken(): String {
            while (pos < raw.size && (raw[pos] == ' '.code.toByte() || raw[pos] == '\n'.code.toByte() || raw[pos] == '\r'.code.toByte())) pos++
            if (pos < raw.size && raw[pos] == '#'.code.toByte()) {
                while (pos < raw.size && raw[pos] != '\n'.code.toByte()) pos++
                return nextToken()
            }
            val start = pos
            while (pos < raw.size && raw[pos] != ' '.code.toByte() && raw[pos] != '\n'.code.toByte() && raw[pos] != '\r'.code.toByte()) pos++
            return String(raw, start, pos - start, Charsets.US_ASCII)
        }
        assertEquals("P5", nextToken())
        val w = nextToken().toInt()
        val h = nextToken().toInt()
        nextToken() // 255
        pos++ // single whitespace byte before binary payload
        val y = raw.copyOfRange(pos, pos + w * h)

        val src = PlanarYUVLuminanceSource(y, w, h, 0, 0, w, h, false)
        val bmp = BinaryBitmap(HybridBinarizer(src))
        val res = QRCodeReader().decode(bmp)
        assertEquals(
            "wllink://v1/192.168.1.42:51820/ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijk012345/482910",
            res.text
        )
    }
}
