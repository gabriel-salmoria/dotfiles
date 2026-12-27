package com.voidrose.wllink

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.ImageFormat
import android.graphics.SurfaceTexture
import android.hardware.camera2.*
import android.media.ImageReader
import android.os.Handler
import android.os.HandlerThread
import android.view.Surface
import android.view.TextureView
import com.google.zxing.*
import com.google.zxing.common.HybridBinarizer
import com.google.zxing.qrcode.QRCodeReader
import java.util.concurrent.atomic.AtomicBoolean

class QrScannerView(
    context: Context,
    private val onQrScanned: (String) -> Unit
) : TextureView(context) {

    private val running = AtomicBoolean(false)
    private val reader = QRCodeReader()
    private var thread: HandlerThread? = null
    private var handler: Handler? = null
    private var cam: CameraDevice? = null
    private var session: CameraCaptureSession? = null
    private var imgReader: ImageReader? = null
    private var lastScanMs = 0L

    init {
        surfaceTextureListener = object : SurfaceTextureListener {
            override fun onSurfaceTextureAvailable(st: SurfaceTexture, w: Int, h: Int) {
                if (running.get()) openCamera(st)
            }
            override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, w: Int, h: Int) {}
            override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
                stopCamera()
                return true
            }
            override fun onSurfaceTextureUpdated(st: SurfaceTexture) {}
        }
    }

    fun startScanning() {
        if (running.getAndSet(true)) return
        val st = surfaceTexture
        if (isAvailable && st != null) openCamera(st)
    }

    fun stopScanning() {
        running.set(false)
        stopCamera()
    }

    @SuppressLint("MissingPermission")
    private fun openCamera(st: SurfaceTexture) {
        stopCamera()
        val cm = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val camId = cm.cameraIdList.firstOrNull { id ->
            cm.getCameraCharacteristics(id).get(CameraCharacteristics.LENS_FACING) ==
                CameraCharacteristics.LENS_FACING_BACK
        } ?: cm.cameraIdList.firstOrNull() ?: return

        val ht = HandlerThread("wllink-qr").apply { start() }
        val h = Handler(ht.looper)
        thread = ht
        handler = h

        val ir = ImageReader.newInstance(640, 480, ImageFormat.YUV_420_888, 2)
        ir.setOnImageAvailableListener({ r ->
            val img = r.acquireLatestImage() ?: return@setOnImageAvailableListener
            try {
                val now = System.currentTimeMillis()
                if (now - lastScanMs < 150L) return@setOnImageAvailableListener
                lastScanMs = now
                val yPlane = img.planes[0]
                val buf = yPlane.buffer
                val rowStride = yPlane.rowStride
                val w = img.width
                val hPx = img.height
                val yBytes = ByteArray(w * hPx)
                if (rowStride == w) {
                    buf.get(yBytes)
                } else {
                    for (row in 0 until hPx) {
                        buf.position(row * rowStride)
                        buf.get(yBytes, row * w, w)
                    }
                }
                val src = PlanarYUVLuminanceSource(yBytes, w, hPx, 0, 0, w, hPx, false)
                val bmp = BinaryBitmap(HybridBinarizer(src))
                val res = try { reader.decode(bmp) } catch (_: Exception) { null } finally { reader.reset() }
                if (res != null && res.text.startsWith("wllink://")) {
                    running.set(false)
                    post { onQrScanned(res.text) }
                }
            } finally {
                img.close()
            }
        }, h)
        imgReader = ir

        st.setDefaultBufferSize(640, 480)
        val previewSurface = Surface(st)
        try {
            cm.openCamera(camId, object : CameraDevice.StateCallback() {
                override fun onOpened(camera: CameraDevice) {
                    if (!running.get()) { camera.close(); return }
                    cam = camera
                    @Suppress("DEPRECATION")
                    camera.createCaptureSession(listOf(previewSurface, ir.surface),
                        object : CameraCaptureSession.StateCallback() {
                            override fun onConfigured(s: CameraCaptureSession) {
                                if (!running.get()) { s.close(); return }
                                session = s
                                val req = camera.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW).apply {
                                    addTarget(previewSurface)
                                    addTarget(ir.surface)
                                    set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE)
                                }
                                s.setRepeatingRequest(req.build(), null, h)
                            }
                            override fun onConfigureFailed(s: CameraCaptureSession) {}
                        }, h)
                }
                override fun onDisconnected(camera: CameraDevice) { camera.close() }
                override fun onError(camera: CameraDevice, error: Int) { camera.close() }
            }, h)
        } catch (_: Exception) {}
    }

    private fun stopCamera() {
        try { session?.close() } catch (_: Exception) {}
        session = null
        try { cam?.close() } catch (_: Exception) {}
        cam = null
        try { imgReader?.close() } catch (_: Exception) {}
        imgReader = null
        try { thread?.quitSafely() } catch (_: Exception) {}
        thread = null
        handler = null
    }
}
