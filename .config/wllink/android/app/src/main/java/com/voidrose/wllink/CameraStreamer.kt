package com.voidrose.wllink

import android.annotation.SuppressLint
import android.content.Context
import android.hardware.camera2.*
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import android.util.Range
import android.view.OrientationEventListener
import android.view.Surface
import java.nio.ByteBuffer
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

data class CamConfig(
    val width: Int = 1280,
    val height: Int = 720,
    val fps: Int = 30,
    val lens: Int = 0,     // 0=Back, 1=Front
    val torch: Boolean = false,
    val bitrateKbps: Int = 3500
)

class CameraStreamer(
    private val context: Context,
    private val onFrame: (buf: ByteBuffer, offset: Int, len: Int, ptsUs: Int, isKey: Boolean, rotIdx: Int) -> Unit
) {
    companion object {
        fun initialRotationIdx(context: Context, lens: Int): Int {
            return try {
                val cm = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
                val target = if (lens == 1) CameraCharacteristics.LENS_FACING_FRONT
                             else CameraCharacteristics.LENS_FACING_BACK
                val id = cm.cameraIdList.firstOrNull {
                    cm.getCameraCharacteristics(it).get(CameraCharacteristics.LENS_FACING) == target
                } ?: cm.cameraIdList.firstOrNull() ?: return if (lens == 1) 3 else 1
                val chars = cm.getCameraCharacteristics(id)
                val front = chars.get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_FRONT
                val sensor = chars.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: if (front) 270 else 90
                ((sensor % 360) / 90) and 3
            } catch (_: Exception) {
                if (lens == 1) 3 else 1
            }
        }

        fun setStandbyTorch(context: Context, enable: Boolean) {
            try {
                val cm = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
                val id = cm.cameraIdList.firstOrNull { cid ->
                    val c = cm.getCameraCharacteristics(cid)
                    c.get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_BACK &&
                        c.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true
                } ?: return
                cm.setTorchMode(id, enable)
            } catch (_: Exception) {}
        }
    }

    private val active = AtomicBoolean(false)
    private var thread: HandlerThread? = null
    private var handler: Handler? = null
    private var codec: MediaCodec? = null
    private var inputSurface: Surface? = null
    private var cameraDevice: CameraDevice? = null
    private var captureSession: CameraCaptureSession? = null
    private var drainThread: Thread? = null
    private var currentCfg = CamConfig()
    private var csdBytes: ByteArray? = null

    /* Live physical orientation tracking (snapped to 0/90/180/270 with hysteresis) -> upright webcam in any grip */
    private var orientListener: OrientationEventListener? = null
    private val deviceOrientDeg = AtomicInteger(0)
    @Volatile private var sensorOrientDeg = 90
    @Volatile private var isFrontFacing = false

    fun isActive(): Boolean = active.get()
    fun config(): CamConfig = currentCfg

    private fun currentRotIdx(): Int {
        val dev = deviceOrientDeg.get()
        val rotDeg = if (isFrontFacing) {
            (sensorOrientDeg - dev + 360) % 360
        } else {
            (sensorOrientDeg + dev) % 360
        }
        return (rotDeg / 90) and 3
    }

    private fun startOrientationTracker() {
        stopOrientationTracker()
        val ol = object : OrientationEventListener(context.applicationContext) {
            override fun onOrientationChanged(orientation: Int) {
                if (orientation == ORIENTATION_UNKNOWN) return
                val cur = deviceOrientDeg.get()
                /* ±20 deg hysteresis around 45/135/225/315 boundaries prevents jitter while tilting */
                var delta = orientation - cur
                while (delta > 180) delta -= 360
                while (delta < -180) delta += 360
                if (kotlin.math.abs(delta) >= 65) {
                    val snapped = (((orientation + 45) / 90) * 90) % 360
                    deviceOrientDeg.set(snapped)
                }
            }
        }
        if (ol.canDetectOrientation()) {
            ol.enable()
            orientListener = ol
        }
    }

    private fun stopOrientationTracker() {
        try { orientListener?.disable() } catch (_: Exception) {}
        orientListener = null
    }

    @SuppressLint("MissingPermission")
    @Synchronized
    fun start(cfg: CamConfig): Boolean {
        stop()
        currentCfg = cfg
        csdBytes = null

        val camMgr = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val targetFacing = if (cfg.lens == 1) CameraCharacteristics.LENS_FACING_FRONT
                           else CameraCharacteristics.LENS_FACING_BACK
        val camId = camMgr.cameraIdList.firstOrNull { id ->
            camMgr.getCameraCharacteristics(id)
                .get(CameraCharacteristics.LENS_FACING) == targetFacing
        } ?: camMgr.cameraIdList.firstOrNull() ?: return false

        val chars = camMgr.getCameraCharacteristics(camId)
        isFrontFacing = (chars.get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_FRONT)
        sensorOrientDeg = chars.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: if (isFrontFacing) 270 else 90
        startOrientationTracker()

        val fmt = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, cfg.width, cfg.height).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, cfg.bitrateKbps * 1000)
            setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR)
            setInteger(MediaFormat.KEY_FRAME_RATE, cfg.fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)
            setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
            setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
            if (Build.VERSION.SDK_INT >= 30) setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            setInteger(MediaFormat.KEY_PRIORITY, 0)
        }

        val mc = try {
            MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC).apply {
                configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            }
        } catch (e: Exception) {
            Log.e("wllink-cam", "MediaCodec configure failed", e)
            stopOrientationTracker()
            return false
        }

        val surf = mc.createInputSurface()
        mc.start()
        codec = mc
        inputSurface = surf

        val ht = HandlerThread("wllink-cam2").apply { start() }
        val h = Handler(ht.looper)
        thread = ht
        handler = h
        active.set(true)

        drainThread = Thread({ drainLoop(mc) }, "wllink-h264-drain").apply { start() }

        try {
            camMgr.openCamera(camId, object : CameraDevice.StateCallback() {
                override fun onOpened(camera: CameraDevice) {
                    if (!active.get()) { camera.close(); return }
                    cameraDevice = camera
                    startPreviewToCodec(camera, surf, cfg, h)
                }
                override fun onDisconnected(camera: CameraDevice) { camera.close(); stop() }
                override fun onError(camera: CameraDevice, error: Int) { camera.close(); stop() }
            }, h)
        } catch (e: Exception) {
            Log.e("wllink-cam", "openCamera failed", e)
            stop()
            return false
        }
        return true
    }

    private fun buildCaptureRequest(camera: CameraDevice, surf: Surface, cfg: CamConfig): CaptureRequest {
        return camera.createCaptureRequest(CameraDevice.TEMPLATE_RECORD).apply {
            addTarget(surf)
            /* Explicit CONTROL_MODE_AUTO + CONTROL_AE_MODE_ON required by Camera2 HALs (incl. HyperOS)
             * for FLASH_MODE_TORCH to ignite reliably! */
            set(CaptureRequest.CONTROL_MODE, CaptureRequest.CONTROL_MODE_AUTO)
            set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
            set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
            set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(cfg.fps, cfg.fps))
            set(
                CaptureRequest.FLASH_MODE,
                if (cfg.torch && cfg.lens == 0) CaptureRequest.FLASH_MODE_TORCH
                else CaptureRequest.FLASH_MODE_OFF
            )
        }.build()
    }

    /* Instant (<15 ms) live torch toggle without closing Camera2 or MediaCodec! */
    @Synchronized
    fun setTorch(enable: Boolean): Boolean {
        val want = enable && currentCfg.lens == 0
        currentCfg = currentCfg.copy(torch = want)
        val cam = cameraDevice
        val sess = captureSession
        val surf = inputSurface
        val h = handler
        if (!active.get() || cam == null || sess == null || surf == null) return false
        return try {
            sess.setRepeatingRequest(buildCaptureRequest(cam, surf, currentCfg), null, h)
            true
        } catch (e: Exception) {
            Log.e("wllink-cam", "setTorch failed", e)
            false
        }
    }

    private fun startPreviewToCodec(camera: CameraDevice, surf: Surface, cfg: CamConfig, h: Handler) {
        try {
            @Suppress("DEPRECATION")
            camera.createCaptureSession(listOf(surf), object : CameraCaptureSession.StateCallback() {
                override fun onConfigured(session: CameraCaptureSession) {
                    if (!active.get()) { session.close(); return }
                    captureSession = session
                    try {
                        session.setRepeatingRequest(buildCaptureRequest(camera, surf, currentCfg), null, h)
                    } catch (e: Exception) {
                        Log.e("wllink-cam", "setRepeatingRequest failed", e)
                    }
                }
                override fun onConfigureFailed(session: CameraCaptureSession) { stop() }
            }, h)
        } catch (e: Exception) {
            Log.e("wllink-cam", "createCaptureSession failed", e)
            stop()
        }
    }

    private fun drainLoop(mc: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        val combined = ByteBuffer.allocateDirect(512 * 1024)
        while (active.get()) {
            val idx = try {
                mc.dequeueOutputBuffer(info, 25_000L)
            } catch (_: Exception) {
                break
            }
            if (idx >= 0) {
                try {
                    val outBuf = mc.getOutputBuffer(idx)
                    if (outBuf != null && info.size > 0) {
                        val isConfig = (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0
                        val isKey = (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0
                        if (isConfig) {
                            val bytes = ByteArray(info.size)
                            outBuf.position(info.offset)
                            outBuf.get(bytes)
                            csdBytes = bytes
                        } else {
                            val csd = csdBytes
                            val pts = (info.presentationTimeUs and 0x7fffffffL).toInt()
                            val rot = currentRotIdx()
                            if (isKey && csd != null && csd.size + info.size <= combined.capacity()) {
                                /* Prepend SPS/PPS before every IDR so hot-joining viewers decode instantly */
                                combined.clear()
                                combined.put(csd)
                                outBuf.position(info.offset)
                                outBuf.limit(info.offset + info.size)
                                combined.put(outBuf)
                                onFrame(combined, 0, csd.size + info.size, pts, true, rot)
                            } else if (outBuf.isDirect) {
                                onFrame(outBuf, info.offset, info.size, pts, isKey, rot)
                            } else if (info.size <= combined.capacity()) {
                                combined.clear()
                                outBuf.position(info.offset)
                                outBuf.limit(info.offset + info.size)
                                combined.put(outBuf)
                                onFrame(combined, 0, info.size, pts, isKey, rot)
                            }
                        }
                    }
                } finally {
                    try { mc.releaseOutputBuffer(idx, false) } catch (_: Exception) {}
                }
            }
        }
    }

    fun requestKeyframe() {
        val mc = codec ?: return
        try {
            val b = Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) }
            mc.setParameters(b)
        } catch (_: Exception) {}
    }

    @Synchronized
    fun stop() {
        active.set(false)
        stopOrientationTracker()
        try { captureSession?.close() } catch (_: Exception) {}
        captureSession = null
        try { cameraDevice?.close() } catch (_: Exception) {}
        cameraDevice = null
        try { codec?.signalEndOfInputStream() } catch (_: Exception) {}
        try { drainThread?.join(500) } catch (_: Exception) {}
        drainThread = null
        try { codec?.stop() } catch (_: Exception) {}
        try { codec?.release() } catch (_: Exception) {}
        codec = null
        try { inputSurface?.release() } catch (_: Exception) {}
        inputSurface = null
        try { thread?.quitSafely() } catch (_: Exception) {}
        thread = null
        handler = null
    }
}
