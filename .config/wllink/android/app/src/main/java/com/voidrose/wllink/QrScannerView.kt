package com.voidrose.wllink

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.ImageFormat
import android.graphics.Matrix
import android.graphics.SurfaceTexture
import android.hardware.camera2.*
import android.media.ImageReader
import android.os.Handler
import android.os.HandlerThread
import android.util.Size
import android.view.Surface
import android.view.TextureView
import com.google.zxing.*
import com.google.zxing.common.HybridBinarizer
import com.google.zxing.qrcode.QRCodeReader
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.math.abs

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
    private var previewSize = Size(640, 480)
    private var sensorOrientation = 90

    init {
        surfaceTextureListener = object : SurfaceTextureListener {
            override fun onSurfaceTextureAvailable(st: SurfaceTexture, w: Int, h: Int) {
                configureTransform(w, h)
                if (running.get()) openCamera(st)
            }
            override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, w: Int, h: Int) {
                configureTransform(w, h)
            }
            override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
                stopCamera()
                return true
            }
            override fun onSurfaceTextureUpdated(st: SurfaceTexture) {}
        }
    }

    private fun configureTransform(viewW: Int, viewH: Int) {
        if (viewW <= 0 || viewH <= 0) return
        val rot = display?.rotation ?: Surface.ROTATION_0
        val dispDeg = when (rot) {
            Surface.ROTATION_90 -> 90
            Surface.ROTATION_180 -> 180
            Surface.ROTATION_270 -> 270
            else -> 0
        }
        val swapped = ((sensorOrientation - dispDeg + 360) % 180) == 90
        val uprightW = if (swapped) previewSize.height.toFloat() else previewSize.width.toFloat()
        val uprightH = if (swapped) previewSize.width.toFloat() else previewSize.height.toFloat()
        if (uprightW <= 0f || uprightH <= 0f) return

        val matrix = Matrix()
        val cx = viewW * 0.5f
        val cy = viewH * 0.5f
        if (rot == Surface.ROTATION_90 || rot == Surface.ROTATION_270) {
            matrix.postRotate(90f * (rot - 2), cx, cy)
            val lViewRatio = viewH.toFloat() / viewW.toFloat()
            val lBufRatio = previewSize.width.toFloat() / previewSize.height.toFloat()
            val lsx = if (lViewRatio > lBufRatio) 1f else lBufRatio / lViewRatio
            val lsy = if (lViewRatio > lBufRatio) lViewRatio / lBufRatio else 1f
            matrix.postScale(lsx, lsy, cx, cy)
        } else {
            if (rot == Surface.ROTATION_180) matrix.postRotate(180f, cx, cy)
            val viewRatio = viewW.toFloat() / viewH.toFloat()
            val bufRatio = uprightW / uprightH
            val sx = if (viewRatio > bufRatio) 1f else bufRatio / viewRatio
            val sy = if (viewRatio > bufRatio) viewRatio / bufRatio else 1f
            matrix.postScale(sx, sy, cx, cy)
        }
        setTransform(matrix)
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

        val chars = cm.getCameraCharacteristics(camId)
        sensorOrientation = chars.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90
        val map = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
        val choices = map?.getOutputSizes(SurfaceTexture::class.java)
        previewSize = choices
            ?.filter {
                it.width in 640..1280 && it.height in 480..960 &&
                    abs(it.width.toFloat() / it.height.toFloat() - 4f / 3f) < 0.08f
            }
            ?.maxByOrNull { it.width * it.height }
            ?: choices?.filter { it.width <= 1280 && it.height <= 960 }?.maxByOrNull { it.width * it.height }
            ?: Size(640, 480)
        post { configureTransform(width, height) }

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

        st.setDefaultBufferSize(previewSize.width, previewSize.height)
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
