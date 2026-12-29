package com.voidrose.wllink

import android.Manifest
import android.app.*
import android.content.*
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.Uri
import android.net.wifi.WifiManager
import android.os.*
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.util.Log
import android.webkit.MimeTypeMap
import android.widget.Toast
import androidx.core.app.NotificationCompat
import androidx.core.content.ContextCompat
import java.io.*
import java.net.*
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.Executors
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

data class ShortcutItem(val id: Int, val label: String)

data class MediaSinkInfo(
    val name: String,
    val volPct: Int,
    val isDefault: Boolean,
    val isBt: Boolean
)

data class MediaAppInfo(
    val name: String,
    val volPct: Int,
    val muted: Boolean,
    val hasStream: Boolean,
    val hasMpris: Boolean,
    val isPlaying: Boolean,
    val pinned: Boolean,
    val canPrev: Boolean,
    val canNext: Boolean,
    val canSeek: Boolean,
    val sinkIdx: Int,
    val posMs: Long,
    val durMs: Long,
    val title: String,
    val artist: String
)

data class MediaState(
    val loaded: Boolean = false,
    val masterVolPct: Int = 50,
    val masterMuted: Boolean = false,
    val sinks: List<MediaSinkInfo> = emptyList(),
    val apps: List<MediaAppInfo> = emptyList(),
    val srcVolPct: Int = 100,
    val srcMuted: Boolean = false,
    val sources: List<MediaSinkInfo> = emptyList(),
    val snapshotMonoMs: Long = 0L
)

data class LinkUiState(
    val connected: Boolean = false,
    val connecting: Boolean = false,
    val reconnecting: Boolean = false,
    val peerName: String = "",
    val transport: String = "none",
    val rttMs: Int = -1,
    val micOn: Boolean = false,
    val micStreaming: Boolean = false,
    val camOn: Boolean = false,
    val camStreaming: Boolean = false,
    val relayOn: Boolean = false,
    val relayStreaming: Boolean = false,
    val camCfg: CamConfig = CamConfig(),
    val shortcuts: List<ShortcutItem> = emptyList(),
    val media: MediaState = MediaState(),
    val lastStatus: String = "",
    val lastPcClip: String = "",
    val pcClipPendingApply: Boolean = false
)

class LinkService : Service() {

    companion object {
        const val CH_ID = "wllink_session"
        const val CH_EVENTS_ID = "wllink_events"
        const val NOTIF_ID = 4201
        const val CLIP_NOTIF_ID = 4202
        const val FILE_NOTIF_BASE = 4300
        const val ACTION_CONNECT = "com.voidrose.wllink.CONNECT"
        const val ACTION_DISCONNECT = "com.voidrose.wllink.DISCONNECT"
        const val ACTION_UNPAIR = "com.voidrose.wllink.UNPAIR"
        const val ACTION_PAIR_URI = "com.voidrose.wllink.PAIR_URI"
        const val ACTION_SEND_URIS = "com.voidrose.wllink.SEND_URIS"
        const val ACTION_SEND_CLIP = "com.voidrose.wllink.SEND_CLIP"
        const val ACTION_COPY_TO_CLIP = "com.voidrose.wllink.COPY_TO_CLIP"

        @Volatile var instance: LinkService? = null
        @Volatile var uiState: LinkUiState = LinkUiState()
        private val listeners = CopyOnWriteArrayList<(LinkUiState) -> Unit>()

        fun addListener(l: (LinkUiState) -> Unit) {
            listeners.add(l)
            l(uiState)
        }
        fun removeListener(l: (LinkUiState) -> Unit) { listeners.remove(l) }

        private fun publish(s: LinkUiState) {
            uiState = s
            for (l in listeners) l(s)
        }
    }

    private lateinit var store: LinkStore
    private lateinit var camStreamer: CameraStreamer
    private val ioExec = Executors.newCachedThreadPool()
    private val sendExec = Executors.newSingleThreadExecutor()
    /* Strict FIFO single-thread key/shortcut queue with 0 idle threads (auto-reclaims after 5s) */
    private val keyExec = ThreadPoolExecutor(0, 1, 5L, TimeUnit.SECONDS, LinkedBlockingQueue())

    @Volatile private var sessionHandle: Long = 0L
    @Volatile private var tcpSocket: Socket? = null
    @Volatile private var tcpPfd: ParcelFileDescriptor? = null
    @Volatile private var udpThread: Thread? = null
    private val running = AtomicBoolean(false)
    private val desiredConnected = AtomicBoolean(false)
    private val reconnecting = AtomicBoolean(false)
    private val mediaWatching = AtomicBoolean(false)
    private var lastClipSha: ByteArray? = null

    private var wifiLock: WifiManager.WifiLock? = null
    private var wakeLock: PowerManager.WakeLock? = null
    private var netCb: ConnectivityManager.NetworkCallback? = null
    private val mainHandler = Handler(Looper.getMainLooper())
    private var backoffMs = 1000L
    private val trackpadActive = AtomicBoolean(false)
    @Volatile private var lastInputTxMs = 0L
    private val trackpadKeepalivePkt = byteArrayOf(NativeBridge.IN_KEEPALIVE.toByte())
    private val TRACKPAD_WARM_TTL_MS = 120_000L  /* Keep Wi-Fi radio warm for 2 min after last touch while Trackpad is open */
    private val TRACKPAD_KEEPALIVE_MS = 150L     /* < 200ms MediaTek fast-PSM idle timeout (~180 B/s only when foreground & idle) */
    private val trackpadKeepaliveRunnable = object : Runnable {
        override fun run() {
            if (!trackpadActive.get() || !uiState.connected || uiState.transport != "wifi") return
            val h = sessionHandle
            if (h == 0L) return
            val now = SystemClock.elapsedRealtime()
            val idle = now - lastInputTxMs
            if (idle >= TRACKPAD_WARM_TTL_MS) return
            if (idle >= TRACKPAD_KEEPALIVE_MS - 15L) {
                ioExec.execute {
                    if (sessionHandle == h && trackpadActive.get()) {
                        NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, trackpadKeepalivePkt)
                    }
                }
            }
            mainHandler.postDelayed(this, TRACKPAD_KEEPALIVE_MS)
        }
    }
    private val reconnectRunnable = Runnable {
        if (desiredConnected.get() && !uiState.connected && !uiState.connecting) {
            val saved = store.getPairedHost()
            if (saved != null) connectSmartAsync(saved, false)
        }
    }

    private val nextFileId = AtomicInteger(1)
    private data class RxFile(
        val id: Int,
        val name: String,
        val totalSize: Long,
        val uri: Uri,
        val out: OutputStream,
        val sha: MessageDigest = MessageDigest.getInstance("SHA-256"),
        var written: Long = 0L
    )
    private var rxFile: RxFile? = null

    private data class TxFile(
        val id: Int,
        val uri: Uri,
        val name: String,
        val totalSize: Long
    )
    private val txLock = Any()
    private val txQueue = ArrayDeque<TxFile>()
    private var activeTx: TxFile? = null
    private var txBatchDone = 0
    private var txBatchTotal = 0
    private val pendingShareLock = Any()
    private val streamLock = Any()
    private val pendingShareUris = ArrayList<Uri>()
    private var pendingShareText: String? = null
    private var pendingClipPng: ByteArray? = null

    override fun onCreate() {
        super.onCreate()
        instance = this
        store = LinkStore(this)
        camStreamer = CameraStreamer(this) { buf, off, len, pts, key, rot ->
            val h = sessionHandle
            if (h != 0L) NativeBridge.nativeVideoSendFrame(h, buf, off, len, pts, key, rot)
        }
        ensureNotifChannel()
        val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
        if (wm != null) {
            val mode = if (Build.VERSION.SDK_INT >= 29) WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                       else @Suppress("DEPRECATION") WifiManager.WIFI_MODE_FULL_HIGH_PERF
            wifiLock = wm.createWifiLock(mode, "wllink:lowlat").apply { setReferenceCounted(false) }
        }
        val pm = getSystemService(PowerManager::class.java)
        wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "wllink:stream").apply {
            setReferenceCounted(false)
        }
        registerWifiCallback()
    }

    private fun registerWifiCallback() {
        try {
            val cm = getSystemService(ConnectivityManager::class.java)
            val req = NetworkRequest.Builder()
                .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                .build()
            val cb = object : ConnectivityManager.NetworkCallback() {
                override fun onAvailable(network: Network) {
                    if (desiredConnected.get() && !uiState.connected && !uiState.connecting) {
                        backoffMs = 1000L
                        mainHandler.removeCallbacks(reconnectRunnable)
                        mainHandler.postDelayed(reconnectRunnable, 250L)
                    }
                }
            }
            cm.registerNetworkCallback(req, cb)
            netCb = cb
        } catch (_: Exception) {}
    }

    private fun syncPowerLocks(streaming: Boolean) {
        try {
            if (streaming) {
                if (wakeLock?.isHeld == false) wakeLock?.acquire(4 * 60 * 60 * 1000L)
            } else {
                if (wakeLock?.isHeld == true) wakeLock?.release()
            }
            /* Only hold low-latency Wi-Fi lock while Trackpad is foregrounded or a media stream is active!
             * Background/locked idle keeps TCP alive with normal Wi-Fi power management (zero extra drain). */
            val needLowLatWifi = uiState.connected && uiState.transport == "wifi" &&
                (streaming || trackpadActive.get())
            if (needLowLatWifi) {
                if (wifiLock?.isHeld == false) wifiLock?.acquire()
            } else {
                if (wifiLock?.isHeld == true) wifiLock?.release()
            }
        } catch (_: Exception) {}
    }

    private fun scheduleReconnect() {
        if (!desiredConnected.get() || store.getPairedHost() == null) return
        if (!reconnecting.compareAndSet(false, true)) return
        val delay = backoffMs
        backoffMs = (backoffMs * 2L).coerceAtMost(10_000L)
        mainHandler.removeCallbacks(reconnectRunnable)
        mainHandler.postDelayed({
            reconnecting.set(false)
            reconnectRunnable.run()
        }, delay)
    }

    override fun onBind(intent: Intent?): IBinder? = null

    private fun stopServiceCleanly(statusMsg: String, unpair: Boolean, notifyPeer: Boolean) {
        desiredConnected.set(false)
        mainHandler.removeCallbacksAndMessages(null)
        reconnecting.set(false)
        val h = sessionHandle
        if (notifyPeer && h != 0L) {
            val op = if (unpair) NativeBridge.CTRL_UNPAIR else NativeBridge.CTRL_DISCONNECT
            try {
                NativeBridge.nativeSendReliable(h, NativeBridge.CH_CONTROL, 0, byteArrayOf(op.toByte()))
            } catch (_: Exception) {}
        }
        if (unpair) {
            store.clearPairedHost()
        }
        disconnectInternal(statusMsg, keepFg = false)
        try {
            if (Build.VERSION.SDK_INT >= 24) stopForeground(STOP_FOREGROUND_REMOVE)
            else @Suppress("DEPRECATION") stopForeground(true)
        } catch (_: Exception) {}
        try { getSystemService(NotificationManager::class.java).cancel(NOTIF_ID) } catch (_: Exception) {}
        stopSelf()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_DISCONNECT -> {
                ioExec.execute { stopServiceCleanly("Disconnected", unpair = false, notifyPeer = true) }
                return START_NOT_STICKY
            }
            ACTION_UNPAIR -> {
                ioExec.execute { stopServiceCleanly("Unpaired", unpair = true, notifyPeer = true) }
                return START_NOT_STICKY
            }
        }
        if (!uiState.connected) startFg("Connecting…")
        when (intent?.action) {
            ACTION_PAIR_URI -> {
                val uri = intent.getStringExtra("uri") ?: return START_STICKY
                val parsed = NativeBridge.nativeParseQrUri(uri)
                if (parsed != null && parsed.size == 4) {
                    val host = parsed[0]
                    val port = parsed[1].toIntOrNull() ?: NativeBridge.DEFAULT_PORT
                    val pubB64 = parsed[2]
                    val pin = parsed[3]
                    val pub = NativeBridge.nativeB64DecodePub(pubB64)
                    if (pub != null) {
                        desiredConnected.set(true)
                        backoffMs = 1000L
                        connectAsync(host, port, pub, pubB64, pin, true)
                    } else {
                        stopServiceCleanly("Invalid QR key", unpair = false, notifyPeer = false)
                    }
                } else {
                    stopServiceCleanly("Invalid QR code", unpair = false, notifyPeer = false)
                }
            }
            ACTION_CONNECT -> {
                val forceUsb = intent.getBooleanExtra("usb_only", false)
                val saved = store.getPairedHost()
                if (saved != null) {
                    desiredConnected.set(true)
                    backoffMs = 1000L
                    connectSmartAsync(saved, forceUsb)
                } else {
                    stopServiceCleanly("Not paired yet", unpair = false, notifyPeer = false)
                }
            }
            ACTION_SEND_URIS -> {
                @Suppress("DEPRECATION")
                val uris: ArrayList<Uri>? = intent.getParcelableArrayListExtra("uris")
                val text = intent.getStringExtra("text")
                if (uiState.connected && sessionHandle != 0L) {
                    if (!text.isNullOrEmpty()) sendClipboardText(text, force = true)
                    if (uris != null) {
                        for (u in uris) sendFileUri(u)
                    }
                } else {
                    val saved = store.getPairedHost()
                    if (saved != null) {
                        synchronized(pendingShareLock) {
                            if (!text.isNullOrEmpty()) pendingShareText = text
                            if (uris != null) pendingShareUris.addAll(uris)
                        }
                        if (!uiState.connecting) {
                            desiredConnected.set(true)
                            backoffMs = 1000L
                            connectSmartAsync(saved, false)
                        }
                    } else {
                        stopServiceCleanly("Not paired yet", unpair = false, notifyPeer = false)
                    }
                }
            }
            ACTION_SEND_CLIP -> {
                val text = intent.getStringExtra("text")
                if (uiState.connected && sessionHandle != 0L) {
                    if (!text.isNullOrEmpty()) sendClipboardText(text, force = true)
                    else sendCurrentClipboard()
                } else {
                    val saved = store.getPairedHost()
                    if (saved != null) {
                        synchronized(pendingShareLock) {
                            if (!text.isNullOrEmpty()) pendingShareText = text
                        }
                        if (!uiState.connecting) {
                            desiredConnected.set(true)
                            backoffMs = 1000L
                            connectSmartAsync(saved, false)
                        }
                    } else {
                        stopServiceCleanly("Not paired yet", unpair = false, notifyPeer = false)
                    }
                }
            }
            ACTION_COPY_TO_CLIP -> {
                @Suppress("DEPRECATION")
                val uri: Uri? = intent.getParcelableExtra("uri")
                val text = intent.getStringExtra("text")
                if (uri != null) {
                    ioExec.execute {
                        val png = decodeUriToPngBytes(uri)
                        if (png == null || png.isEmpty()) {
                            showShortToast("Could not read image")
                            return@execute
                        }
                        if (uiState.connected && sessionHandle != 0L) {
                            sendClipboardBytes(NativeBridge.CLIP_PNG, png, "Image", force = true, showToast = true)
                        } else {
                            val saved = store.getPairedHost()
                            if (saved != null) {
                                synchronized(pendingShareLock) { pendingClipPng = png }
                                if (!uiState.connecting) {
                                    desiredConnected.set(true)
                                    backoffMs = 1000L
                                    connectSmartAsync(saved, false)
                                }
                            } else {
                                showShortToast("Not paired yet")
                                stopServiceCleanly("Not paired yet", unpair = false, notifyPeer = false)
                            }
                        }
                    }
                } else if (!text.isNullOrEmpty()) {
                    if (uiState.connected && sessionHandle != 0L) {
                        sendClipboardText(text, force = true, showToast = true)
                    } else {
                        val saved = store.getPairedHost()
                        if (saved != null) {
                            synchronized(pendingShareLock) { pendingShareText = text }
                            if (!uiState.connecting) {
                                desiredConnected.set(true)
                                backoffMs = 1000L
                                connectSmartAsync(saved, false)
                            }
                        } else {
                            showShortToast("Not paired yet")
                            stopServiceCleanly("Not paired yet", unpair = false, notifyPeer = false)
                        }
                    }
                }
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        desiredConnected.set(false)
        mainHandler.removeCallbacksAndMessages(null)
        try {
            netCb?.let { getSystemService(ConnectivityManager::class.java).unregisterNetworkCallback(it) }
        } catch (_: Exception) {}
        netCb = null
        disconnectInternal("Stopped", keepFg = false)
        syncPowerLocks(false)
        ioExec.shutdownNow()
        sendExec.shutdownNow()
        keyExec.shutdownNow()
        instance = null
        super.onDestroy()
    }

    private fun ensureNotifChannel() {
        val nm = getSystemService(NotificationManager::class.java)
        val ch = NotificationChannel(CH_ID, "wllink connection", NotificationManager.IMPORTANCE_LOW)
        ch.setShowBadge(false)
        nm.createNotificationChannel(ch)

        val evCh = NotificationChannel(CH_EVENTS_ID, "Files & Clipboard", NotificationManager.IMPORTANCE_DEFAULT)
        evCh.setShowBadge(true)
        nm.createNotificationChannel(evCh)
    }

    private fun humanSize(bytes: Long): String = when {
        bytes < 1024L -> "$bytes B"
        bytes < 1024L * 1024L -> String.format("%.1f KB", bytes / 1024.0)
        bytes < 1024L * 1024L * 1024L -> String.format("%.1f MB", bytes / (1024.0 * 1024.0))
        else -> String.format("%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0))
    }

    private fun guessMime(name: String): String {
        val ext = name.substringAfterLast('.', "").lowercase()
        if (ext.isEmpty()) return "*/*"
        return MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext) ?: "*/*"
    }

    private fun postFileReceivedNotif(fid: Int, name: String, uri: Uri, bytes: Long) {
        val mime = guessMime(name)
        val viewIntent = Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(uri, mime)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        val openPi = PendingIntent.getActivity(
            this, FILE_NOTIF_BASE + (fid and 0xff), viewIntent,
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
        val saveAsIntent = Intent(this, SaveAsActivity::class.java).apply {
            putExtra("src_uri", uri)
            putExtra("name", name)
            putExtra("mime", mime)
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        val saveAsPi = PendingIntent.getActivity(
            this, FILE_NOTIF_BASE + 500 + (fid and 0xff), saveAsIntent,
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
        val notif = NotificationCompat.Builder(this, CH_EVENTS_ID)
            .setSmallIcon(R.drawable.ic_tile_clip)
            .setContentTitle(name)
            .setContentText("Saved to Downloads/wllink · ${humanSize(bytes)}")
            .setAutoCancel(true)
            .setContentIntent(openPi)
            .addAction(0, "Open", openPi)
            .addAction(0, "Save As…", saveAsPi)
            .build()
        getSystemService(NotificationManager::class.java).notify(FILE_NOTIF_BASE + (fid and 0xff), notif)
    }

    private fun postClipReceivedNotif(text: String) {
        val preview = text.replace(Regex("\\s+"), " ").trim().let {
            if (it.length > 72) it.take(71) + "…" else it
        }
        val copyIntent = Intent(this, CopyClipActivity::class.java).apply {
            putExtra("text", text)
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        val copyPi = PendingIntent.getActivity(
            this, CLIP_NOTIF_ID, copyIntent,
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
        val host = uiState.peerName.ifEmpty { "Arch" }
        val notif = NotificationCompat.Builder(this, CH_EVENTS_ID)
            .setSmallIcon(R.drawable.ic_tile_clip)
            .setContentTitle("Clipboard from $host")
            .setContentText(preview.ifEmpty { "Tap to copy" })
            .setAutoCancel(true)
            .setContentIntent(copyPi)
            .addAction(0, "Copy", copyPi)
            .build()
        getSystemService(NotificationManager::class.java).notify(CLIP_NOTIF_ID, notif)
    }

    private fun startFg(text: String, extraTypes: Int = 0) {
        val pi = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
        val discPi = PendingIntent.getService(
            this, 1, Intent(this, LinkService::class.java).setAction(ACTION_DISCONNECT),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
        val unpairPi = PendingIntent.getService(
            this, 2, Intent(this, LinkService::class.java).setAction(ACTION_UNPAIR),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
        val notif = NotificationCompat.Builder(this, CH_ID)
            .setSmallIcon(R.drawable.ic_tile_clip)
            .setContentTitle("wllink")
            .setContentText(text)
            .setOngoing(true)
            .setContentIntent(pi)
            .addAction(0, "Disconnect", discPi)
            .addAction(0, "Unpair", unpairPi)
            .build()
        if (Build.VERSION.SDK_INT >= 30) {
            val baseTypes = ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE or
                ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK
            val types = baseTypes or
                (if (uiState.micStreaming) ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE else 0) or
                (if (uiState.camStreaming) ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA else 0) or
                extraTypes
            try {
                startForeground(NOTIF_ID, notif, types)
            } catch (_: SecurityException) {
                try {
                    startForeground(NOTIF_ID, notif, baseTypes)
                } catch (_: Exception) {}
            }
        } else {
            startForeground(NOTIF_ID, notif)
        }
    }

    private fun refreshFgNotif() {
        val st = uiState
        if (!st.connected) return
        val streams = mutableListOf<String>()
        if (st.micOn) streams.add(if (st.micStreaming) "Mic" else "Mic (standby)")
        if (st.camOn) streams.add(if (st.camStreaming) "Camera" else "Camera (standby)")
        if (st.relayOn) streams.add(if (st.relayStreaming) "Relay" else "Relay (standby)")
        val tr = if (st.transport == "usb") "USB" else "Wi-Fi"
        val txt = if (streams.isNotEmpty()) "${streams.joinToString(" · ")} · $tr"
                  else "Connected · $tr"
        startFg(txt)
    }

    private fun hasPerm(perm: String): Boolean =
        ContextCompat.checkSelfPermission(this, perm) == PackageManager.PERMISSION_GRANTED

    private fun updateStatus(msg: String) {
        publish(uiState.copy(lastStatus = msg))
    }

    /* ---------- Smart Connect (USB loopback -> Saved LAN IP -> UDP Beacon Discovery) ---------- */

    private fun connectSmartAsync(saved: PairedHost, usbOnly: Boolean) {
        ioExec.execute {
            disconnectInternal("", keepFg = true)
            publish(uiState.copy(connecting = true, reconnecting = false, lastStatus = "Connecting…"))
            // 1. Try 1-cable USB loopback first (50ms timeout -> instant when plugged in!)
            if (tryConnectBlocking("127.0.0.1", saved.port, saved.pubKey, saved.pubB64, "000000", false, true)) {
                return@execute
            }
            if (usbOnly) {
                stopServiceCleanly("USB not active (adb reverse)", unpair = false, notifyPeer = false)
                return@execute
            }
            // 2. Try saved LAN IP
            if (tryConnectBlocking(saved.host, saved.port, saved.pubKey, saved.pubB64, "000000", false, false)) {
                return@execute
            }
            // 3. LAN UDP discovery probe ("WLQ1") in case laptop IP changed on DHCP
            val disc = discoverHostOnLan(saved.pubKey, saved.port)
            if (disc != null) {
                store.updateHostAddress(disc.first, disc.second)
                if (tryConnectBlocking(disc.first, disc.second, saved.pubKey, saved.pubB64, "000000", false, false)) {
                    return@execute
                }
            }
            if (!desiredConnected.get()) return@execute
            publish(uiState.copy(connecting = false, reconnecting = true, lastStatus = "Reconnecting…"))
            startFg("Reconnecting…")
            scheduleReconnect()
        }
    }

    fun connectAsync(host: String, port: Int, pub: ByteArray, pubB64: String, pin: String, saveOnSuccess: Boolean) {
        ioExec.execute {
            disconnectInternal("", keepFg = true)
            publish(uiState.copy(connecting = true, reconnecting = false, lastStatus = "Pairing…"))
            // Try USB first if pairing over cable, else LAN host
            val isUsb = (host == "127.0.0.1")
            var ok = tryConnectBlocking(host, port, pub, pubB64, pin, saveOnSuccess, isUsb)
            if (!ok && !isUsb) {
                ok = tryConnectBlocking("127.0.0.1", port, pub, pubB64, pin, saveOnSuccess, true)
            }
            if (!ok) {
                stopServiceCleanly("Handshake failed", unpair = false, notifyPeer = false)
            }
        }
    }

    private fun discoverHostOnLan(expectedPub: ByteArray, port: Int): Pair<String, Int>? {
        return try {
            DatagramSocket().use { sock ->
                sock.broadcast = true
                sock.soTimeout = 700
                val probe = "WLQ1".toByteArray()
                val dst = InetAddress.getByName("255.255.255.255")
                sock.send(DatagramPacket(probe, probe.size, dst, port))

                val buf = ByteArray(64)
                val rx = DatagramPacket(buf, buf.size)
                val deadline = System.currentTimeMillis() + 900
                while (System.currentTimeMillis() < deadline) {
                    sock.receive(rx)
                    if (rx.length == 16 && buf[0] == 'W'.code.toByte() && buf[1] == 'L'.code.toByte() &&
                        buf[2] == 'L'.code.toByte() && buf[3] == 'K'.code.toByte()
                    ) {
                        var match = true
                        for (i in 0 until 8) {
                            if (buf[8 + i] != expectedPub[i]) { match = false; break }
                        }
                        if (match) {
                            val rport = (buf[6].toInt() and 0xff) or ((buf[7].toInt() and 0xff) shl 8)
                            return Pair(rx.address.hostAddress ?: continue, rport)
                        }
                    }
                }
                null
            }
        } catch (_: Exception) {
            null
        }
    }

    private fun tryConnectBlocking(
        host: String,
        port: Int,
        serverPub: ByteArray,
        serverPubB64: String,
        pin: String,
        saveOnSuccess: Boolean,
        isUsb: Boolean
    ): Boolean {
        val sock = Socket()
        var handle = 0L
        try {
            sock.connect(InetSocketAddress(host, port), if (isUsb) 250 else 1800)
            sock.tcpNoDelay = true
            sock.keepAlive = true
            sock.soTimeout = 4000

            handle = NativeBridge.nativeCreateSession()
            val localKp = store.getOrCreateKeypair()
            val devName = Build.MODEL ?: "Android"
            val msg1 = NativeBridge.nativeHandshakeMsg1(handle, localKp, serverPub, pin, devName)
                ?: throw IOException("msg1 failed")

            val out = sock.getOutputStream()
            val inp = DataInputStream(sock.getInputStream())
            writeU32Le(out, msg1.size)
            out.write(msg1)
            out.flush()

            val m2Len = readU32Le(inp)
            if (m2Len <= 0 || m2Len > 512) throw IOException("bad msg2 len")
            val msg2 = ByteArray(m2Len)
            inp.readFully(msg2)

            val serverName = NativeBridge.nativeHandshakeMsg2(handle, msg2)
                ?: throw IOException("msg2 auth failed")

            /* 30s TCP read timeout matches 10s idle ping cadence (detects half-open Wi-Fi sockets cleanly) */
            sock.soTimeout = 30000
            val pfd = ParcelFileDescriptor.fromSocket(sock)
            val localUdpPort = NativeBridge.nativeAttachTransport(handle, pfd.fd, isUsb, host, port)
            if (localUdpPort < 0) {
                pfd.close()
                throw IOException("attach transport failed")
            }

            if (saveOnSuccess) {
                store.savePairedHost(if (isUsb) host else host, port, serverPubB64, serverName.ifEmpty { "Arch" })
            }

            tcpSocket = sock
            tcpPfd = pfd
            sessionHandle = handle
            running.set(true)
            backoffMs = 1000L
            reconnecting.set(false)
            syncPowerLocks(false)

            val tr = if (isUsb) "usb" else "wifi"
            publish(
                LinkUiState(
                    connected = true,
                    connecting = false,
                    peerName = serverName.ifEmpty { "Arch" },
                    transport = tr,
                    rttMs = if (isUsb) 1 else -1,
                    camCfg = uiState.camCfg,
                    shortcuts = uiState.shortcuts,
                    lastStatus = "Connected via ${if (isUsb) "USB" else "Wi-Fi"}"
                )
            )
            startFg("Connected to ${serverName.ifEmpty { "Arch" }} (${if (isUsb) "USB" else "Wi-Fi"})")

            // Announce UDP bind port on Wi-Fi + send phone battery/name HELLO
            if (!isUsb && localUdpPort > 0) {
                val bindPkt = byteArrayOf(
                    NativeBridge.CTRL_UDP_BIND.toByte(),
                    (localUdpPort and 0xff).toByte(),
                    ((localUdpPort ushr 8) and 0xff).toByte()
                )
                NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, bindPkt)
            }
            sendHello(handle)
            sendCamCfgPacket(handle, uiState.camCfg)
            if (mediaWatching.get()) {
                NativeBridge.nativeSendReliable(
                    handle, NativeBridge.CH_MEDIA, 0,
                    byteArrayOf(NativeBridge.MEDIA_WATCH.toByte(), 1)
                )
            }
            flushPendingShares()

            // Spawn zero-wakeup eventfd UDP reader thread for low-latency PC->Phone AudioRelay on Wi-Fi
            if (!isUsb && localUdpPort > 0) {
                val t = Thread({ udpReaderLoop(handle) }, "wllink-udp-rx")
                udpThread = t
                t.start()
            }
            // Spawn periodic battery & RTT heartbeat
            ioExec.execute { heartbeatLoop(handle) }
            // Run TCP reader loop on this worker thread
            tcpReaderLoop(handle, inp)
            return true
        } catch (e: Exception) {
            Log.d("wllink", "connect($host:$port) failed: ${e.message}")
            try { sock.close() } catch (_: Exception) {}
            if (handle != 0L && handle != sessionHandle) {
                NativeBridge.nativeDestroySession(handle)
            }
            return false
        }
    }

    private fun udpReaderLoop(handle: Long) {
        while (running.get() && sessionHandle == handle) {
            val r = NativeBridge.nativeUdpPumpOnce(handle)
            if (r < 0) break
        }
    }

    private fun heartbeatLoop(handle: Long) {
        var tick = 0
        while (running.get() && sessionHandle == handle) {
            try { Thread.sleep(10000) } catch (_: InterruptedException) { break }
            if (!running.get() || sessionHandle != handle) break
            val us = System.nanoTime() / 1000L
            val ping = ByteBuffer.allocate(9).order(ByteOrder.LITTLE_ENDIAN)
                .put(NativeBridge.CTRL_PING.toByte()).putLong(us).array()
            if (!NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, ping)) break
            if (++tick % 3 == 0) sendHello(handle)
        }
    }

    private fun tcpReaderLoop(handle: Long, inp: DataInputStream) {
        try {
            while (running.get() && sessionHandle == handle) {
                val bodyLen = readU32Le(inp)
                if (bodyLen < 26 || bodyLen > 65600) break
                val body = ByteArray(bodyLen)
                inp.readFully(body)
                val dec = NativeBridge.nativeTcpDecrypt(handle, body) ?: break
                if (dec.size < 2) continue
                val ch = dec[0].toInt() and 0xff
                val plain = if (dec.size > 2) dec.copyOfRange(2, dec.size) else ByteArray(0)
                onChannelPacket(handle, ch, plain)
            }
        } catch (_: Exception) {
        } finally {
            if (sessionHandle == handle) {
                if (desiredConnected.get()) {
                    disconnectInternal("Reconnecting…", keepFg = true)
                    scheduleReconnect()
                } else {
                    stopServiceCleanly(uiState.lastStatus.ifEmpty { "Disconnected" }, unpair = false, notifyPeer = false)
                }
            }
        }
    }

    private fun onChannelPacket(handle: Long, ch: Int, plain: ByteArray) {
        when (ch) {
            NativeBridge.CH_CONTROL -> handleControl(handle, plain)
            NativeBridge.CH_CLIPBOARD -> handleClipboard(plain)
            NativeBridge.CH_FILE -> handleFilePacket(handle, plain)
            NativeBridge.CH_MEDIA -> handleMediaPacket(plain)
        }
    }

    private fun handleMediaPacket(plain: ByteArray) {
        if (plain.size < 5) return
        if ((plain[0].toInt() and 0xff) != NativeBridge.MEDIA_STATE) return
        var pos = 1
        val masterVol = plain[pos++].toInt() and 0xff
        val masterMuted = plain[pos++].toInt() != 0
        val nsinks = plain[pos++].toInt() and 0xff
        val sinks = ArrayList<MediaSinkInfo>(nsinks)
        fun readStr(): String {
            if (pos >= plain.size) return ""
            val l = plain[pos++].toInt() and 0xff
            if (pos + l > plain.size) { pos = plain.size; return "" }
            val s = String(plain, pos, l, Charsets.UTF_8)
            pos += l
            return s
        }
        fun readU32(): Long {
            if (pos + 4 > plain.size) { pos = plain.size; return 0L }
            val v = (plain[pos].toLong() and 0xffL) or
                ((plain[pos + 1].toLong() and 0xffL) shl 8) or
                ((plain[pos + 2].toLong() and 0xffL) shl 16) or
                ((plain[pos + 3].toLong() and 0xffL) shl 24)
            pos += 4
            return v
        }
        for (i in 0 until nsinks) {
            if (pos + 2 > plain.size) break
            val fl = plain[pos++].toInt() and 0xff
            val v = plain[pos++].toInt() and 0xff
            val name = readStr()
            sinks.add(MediaSinkInfo(name, v, (fl and 1) != 0, (fl and 2) != 0))
        }
        if (pos >= plain.size) return
        val napps = plain[pos++].toInt() and 0xff
        val apps = ArrayList<MediaAppInfo>(napps)
        for (i in 0 until napps) {
            if (pos + 11 > plain.size) break
            val fl = plain[pos++].toInt() and 0xff
            val v = plain[pos++].toInt() and 0xff
            val si = plain[pos++].toInt() and 0xff
            val posMs = readU32()
            val durMs = readU32()
            val name = readStr()
            val title = readStr()
            val artist = readStr()
            apps.add(
                MediaAppInfo(
                    name = name,
                    volPct = v,
                    muted = (fl and 1) != 0,
                    hasStream = (fl and 2) != 0,
                    hasMpris = (fl and 4) != 0,
                    isPlaying = (fl and 8) != 0,
                    pinned = (fl and 16) != 0,
                    canPrev = (fl and 32) != 0,
                    canNext = (fl and 64) != 0,
                    canSeek = (fl and 128) != 0,
                    sinkIdx = if (si == 255) -1 else si,
                    posMs = posMs,
                    durMs = durMs,
                    title = title,
                    artist = artist
                )
            )
        }
        var srcVol = 100
        var srcMuted = false
        val sources = ArrayList<MediaSinkInfo>()
        if (pos + 3 <= plain.size) {
            srcVol = plain[pos++].toInt() and 0xff
            srcMuted = plain[pos++].toInt() != 0
            val nsrc = plain[pos++].toInt() and 0xff
            for (i in 0 until nsrc) {
                if (pos + 2 > plain.size) break
                val fl = plain[pos++].toInt() and 0xff
                val v = plain[pos++].toInt() and 0xff
                val name = readStr()
                sources.add(MediaSinkInfo(name, v, (fl and 1) != 0, (fl and 2) != 0))
            }
        }
        val monoNow = SystemClock.elapsedRealtime()
        publish(
            uiState.copy(
                media = MediaState(
                    loaded = true,
                    masterVolPct = masterVol,
                    masterMuted = masterMuted,
                    sinks = sinks,
                    apps = apps,
                    srcVolPct = srcVol,
                    srcMuted = srcMuted,
                    sources = sources,
                    snapshotMonoMs = monoNow
                )
            )
        )
    }

    private fun handleControl(handle: Long, plain: ByteArray) {
        if (plain.isEmpty()) return
        when (plain[0].toInt() and 0xff) {
            NativeBridge.CTRL_PING -> {
                val pong = plain.copyOf()
                pong[0] = NativeBridge.CTRL_PONG.toByte()
                NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pong)
            }
            NativeBridge.CTRL_PONG -> {
                if (plain.size >= 9) {
                    val sentUs = ByteBuffer.wrap(plain, 1, 8).order(ByteOrder.LITTLE_ENDIAN).long
                    val nowUs = System.nanoTime() / 1000L
                    if (nowUs >= sentUs) {
                        val rtt = ((nowUs - sentUs) / 1000L).toInt()
                        publish(uiState.copy(rttMs = rtt))
                    }
                }
            }
            NativeBridge.CTRL_HELLO -> {
                if (plain.size > 5) {
                    val name = String(plain, 5, plain.size - 5, Charsets.UTF_8).trim()
                    if (name.isNotEmpty()) publish(uiState.copy(peerName = name))
                }
            }
            NativeBridge.CTRL_STREAM_CMD -> {
                if (plain.size >= 3) {
                    val sid = plain[1].toInt() and 0xff
                    val en = plain[2].toInt() != 0
                    when (sid) {
                        NativeBridge.STREAM_MIC -> setMicInternal(handle, en, false)
                        NativeBridge.STREAM_AUDIO_RELAY -> setRelayInternal(handle, en, false)
                        NativeBridge.STREAM_CAM -> {
                            var cfg = uiState.camCfg
                            if (en && plain.size >= 13) {
                                val bb = ByteBuffer.wrap(plain, 3, 10).order(ByteOrder.LITTLE_ENDIAN)
                                val w = bb.short.toInt() and 0xffff
                                val h = bb.short.toInt() and 0xffff
                                val fps = bb.get().toInt() and 0xff
                                val lens = bb.get().toInt() and 0xff
                                val torch = bb.get().toInt() != 0
                                bb.get() // rotation
                                val br = bb.short.toInt() and 0xffff
                                cfg = CamConfig(
                                    width = if (w in 320..1920) w else 1280,
                                    height = if (h in 240..1080) h else 720,
                                    fps = if (fps == 60) 60 else 30,
                                    lens = if (lens == 1) 1 else 0,
                                    torch = torch,
                                    bitrateKbps = if (br > 500) br else 5000
                                )
                            }
                            setCamInternal(handle, en, cfg, false)
                        }
                    }
                }
            }
            NativeBridge.CTRL_CAM_PLI -> {
                camStreamer.requestKeyframe()
            }
            NativeBridge.CTRL_STREAM_DEMAND -> {
                if (plain.size >= 3) {
                    val sid = plain[1].toInt() and 0xff
                    val active = plain[2].toInt() != 0
                    when (sid) {
                        NativeBridge.STREAM_MIC -> setMicDemand(handle, active)
                        NativeBridge.STREAM_AUDIO_RELAY -> setRelayDemand(handle, active)
                        NativeBridge.STREAM_CAM -> setCamDemand(handle, active)
                    }
                }
            }
            NativeBridge.CTRL_SHORTCUTS -> {
                if (plain.size >= 2) {
                    val count = plain[1].toInt() and 0xff
                    val list = ArrayList<ShortcutItem>(count)
                    var pos = 2
                    for (i in 0 until count) {
                        if (pos + 2 > plain.size) break
                        val id = plain[pos].toInt() and 0xff
                        val ll = plain[pos + 1].toInt() and 0xff
                        pos += 2
                        if (pos + ll > plain.size) break
                        val lbl = String(plain, pos, ll, Charsets.UTF_8)
                        pos += ll
                        list.add(ShortcutItem(id, lbl))
                    }
                    publish(uiState.copy(shortcuts = list))
                }
            }
            NativeBridge.CTRL_CAM_CFG -> {
                if (plain.size >= 11) {
                    val bb = ByteBuffer.wrap(plain, 1, 10).order(ByteOrder.LITTLE_ENDIAN)
                    val w = bb.short.toInt() and 0xffff
                    val h = bb.short.toInt() and 0xffff
                    val fps = bb.get().toInt() and 0xff
                    val lens = bb.get().toInt() and 0xff
                    val torch = bb.get().toInt() != 0
                    bb.get() // rotation
                    val br = bb.short.toInt() and 0xffff
                    val cfg = CamConfig(
                        width = if (w in 320..1920) w else 1280,
                        height = if (h in 240..1080) h else 720,
                        fps = if (fps == 60) 60 else 30,
                        lens = if (lens == 1) 1 else 0,
                        torch = if (lens == 1) false else torch,
                        bitrateKbps = if (br > 500) br else 3500
                    )
                    synchronized(streamLock) {
                        publish(uiState.copy(camCfg = cfg))
                        if (uiState.camOn) {
                            if (uiState.camStreaming) {
                                camStreamer.setTorch(cfg.torch && cfg.lens == 0)
                            } else {
                                CameraStreamer.setStandbyTorch(this, cfg.torch && cfg.lens == 0)
                            }
                        }
                    }
                }
            }
            NativeBridge.CTRL_DISCONNECT -> {
                stopServiceCleanly("Disconnected by PC", unpair = false, notifyPeer = false)
            }
            NativeBridge.CTRL_UNPAIR -> {
                stopServiceCleanly("Unpaired by PC", unpair = true, notifyPeer = false)
            }
        }
    }

    private fun handleClipboard(plain: ByteArray) {
        if (plain.size < 33) return
        val kind = plain[0].toInt() and 0xff
        if (kind != NativeBridge.CLIP_UTF8) return
        val sha = plain.copyOfRange(1, 33)
        val text = String(plain, 33, plain.size - 33, Charsets.UTF_8)
        lastClipSha = sha
        publish(uiState.copy(lastPcClip = text, pcClipPendingApply = true, lastStatus = "Clipboard received"))
        Handler(Looper.getMainLooper()).post {
            try {
                val cm = getSystemService(ClipboardManager::class.java)
                cm.setPrimaryClip(ClipData.newPlainText("wllink", text))
            } catch (_: Exception) {}
        }
        postClipReceivedNotif(text)
    }

    fun applyPendingPcClip() {
        val txt = uiState.lastPcClip
        if (txt.isEmpty()) return
        try {
            val cm = getSystemService(ClipboardManager::class.java)
            cm.setPrimaryClip(ClipData.newPlainText("wllink", txt))
            publish(uiState.copy(pcClipPendingApply = false))
        } catch (_: Exception) {}
    }

    /* ---------- File Transfer (Receive to Download/wllink & Send with SHA-256) ---------- */

    private fun handleFilePacket(handle: Long, plain: ByteArray) {
        if (plain.size < 5) return
        val op = plain[0].toInt() and 0xff
        val fid = ByteBuffer.wrap(plain, 1, 4).order(ByteOrder.LITTLE_ENDIAN).int

        when (op) {
            NativeBridge.FILE_OFFER -> {
                if (plain.size < 15) return
                val bb = ByteBuffer.wrap(plain, 5, plain.size - 5).order(ByteOrder.LITTLE_ENDIAN)
                val totalSz = bb.long
                val nameLen = bb.short.toInt() and 0xffff
                if (15 + nameLen > plain.size) return
                val name = String(plain, 15, nameLen, Charsets.UTF_8)
                    .replace('/', '_').replace("..", "_").ifEmpty { "file.bin" }

                closeRxFile(delete = true)
                try {
                    val cv = ContentValues().apply {
                        put(MediaStore.Downloads.DISPLAY_NAME, name)
                        if (Build.VERSION.SDK_INT >= 29) {
                            put(MediaStore.Downloads.RELATIVE_PATH, "${Environment.DIRECTORY_DOWNLOADS}/wllink")
                        }
                    }
                    val uri = contentResolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, cv)
                        ?: return
                    val os = contentResolver.openOutputStream(uri) ?: return
                    rxFile = RxFile(fid, name, totalSz, uri, os)

                    val acc = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
                        .put(NativeBridge.FILE_ACCEPT.toByte()).putInt(fid).array()
                    NativeBridge.nativeSendReliable(handle, NativeBridge.CH_FILE, 0, acc)
                    updateStatus("Receiving $name…")
                } catch (e: Exception) {
                    Log.e("wllink", "FILE_OFFER failed", e)
                }
            }
            NativeBridge.FILE_CHUNK -> {
                val rf = rxFile ?: return
                if (rf.id != fid || plain.size <= 13) return
                val chunk = plain.copyOfRange(13, plain.size)
                rf.out.write(chunk)
                rf.sha.update(chunk)
                rf.written += chunk.size
            }
            NativeBridge.FILE_DONE -> {
                val rf = rxFile ?: return
                if (rf.id != fid || plain.size < 37) return
                val expected = plain.copyOfRange(5, 37)
                val actual = rf.sha.digest()
                val ok = expected.contentEquals(actual)
                val savedUri = rf.uri
                val savedName = rf.name
                val savedBytes = rf.written
                closeRxFile(delete = !ok)
                if (ok) {
                    updateStatus("Saved $savedName")
                    postFileReceivedNotif(fid, savedName, savedUri, savedBytes)
                } else {
                    updateStatus("Corrupted file $savedName")
                }
            }
            NativeBridge.FILE_CANCEL -> {
                if (rxFile?.id == fid) closeRxFile(delete = true)
                var nextToOffer: TxFile? = null
                synchronized(txLock) {
                    if (activeTx?.id == fid) {
                        activeTx = null
                        nextToOffer = startNextTxLocked()
                    } else {
                        txQueue.removeAll { it.id == fid }
                    }
                }
                nextToOffer?.let { sendFileOffer(handle, it) }
            }
            NativeBridge.FILE_ACCEPT -> {
                val tx = synchronized(txLock) {
                    if (activeTx?.id == fid) activeTx else null
                } ?: return
                sendExec.execute { streamTxFile(handle, tx) }
            }
        }
    }

    private fun closeRxFile(delete: Boolean) {
        val rf = rxFile ?: return
        rxFile = null
        try { rf.out.flush(); rf.out.close() } catch (_: Exception) {}
        if (delete) {
            try { contentResolver.delete(rf.uri, null, null) } catch (_: Exception) {}
        }
    }

    private fun startNextTxLocked(): TxFile? {
        if (activeTx != null) return null
        val next = txQueue.removeFirstOrNull()
        if (next == null) {
            txBatchDone = 0
            txBatchTotal = 0
            return null
        }
        activeTx = next
        return next
    }

    private fun sendFileOffer(handle: Long, tx: TxFile) {
        val nameBytes = tx.name.toByteArray(Charsets.UTF_8)
        val offer = ByteBuffer.allocate(15 + nameBytes.size).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.FILE_OFFER.toByte())
            .putInt(tx.id)
            .putLong(tx.totalSize)
            .putShort(nameBytes.size.toShort())
            .put(nameBytes).array()
        if (!NativeBridge.nativeSendReliable(handle, NativeBridge.CH_FILE, 0, offer)) {
            synchronized(txLock) {
                if (activeTx?.id == tx.id) activeTx = null
            }
            return
        }
        val (idx, tot) = synchronized(txLock) { Pair(txBatchDone + 1, txBatchTotal) }
        updateStatus(if (tot > 1) "Sending $idx/$tot: ${tx.name}…" else "Sending ${tx.name}…")
    }

    fun sendFileUri(uri: Uri) {
        val handle = sessionHandle
        if (handle == 0L || !uiState.connected) {
            updateStatus("Not connected")
            return
        }
        sendExec.execute {
            try {
                var name = "shared_file"
                var size = -1L
                contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)?.use { c ->
                    if (c.moveToFirst()) {
                        name = c.getString(0) ?: name
                        size = c.getLong(1)
                    }
                }
                if (size < 0) {
                    contentResolver.openAssetFileDescriptor(uri, "r")?.use { size = it.length }
                }
                if (size < 0) return@execute

                val fid = nextFileId.getAndIncrement()
                val tx = TxFile(fid, uri, name, size)
                val toStart = synchronized(txLock) {
                    txQueue.addLast(tx)
                    txBatchTotal++
                    startNextTxLocked()
                }
                toStart?.let { sendFileOffer(handle, it) }
            } catch (e: Exception) {
                Log.e("wllink", "sendFileUri failed", e)
            }
        }
    }

    private fun streamTxFile(handle: Long, tx: TxFile) {
        var sentOk = false
        try {
            val sha = MessageDigest.getInstance("SHA-256")
            contentResolver.openInputStream(tx.uri)?.use { inp ->
                val buf = ByteArray(48 * 1024)
                var off = 0L
                while (running.get() && sessionHandle == handle) {
                    val n = inp.read(buf)
                    if (n <= 0) break
                    sha.update(buf, 0, n)
                    val pkt = ByteBuffer.allocate(13 + n).order(ByteOrder.LITTLE_ENDIAN)
                        .put(NativeBridge.FILE_CHUNK.toByte())
                        .putInt(tx.id)
                        .putLong(off)
                        .put(buf, 0, n).array()
                    if (!NativeBridge.nativeSendReliable(handle, NativeBridge.CH_FILE, 0, pkt)) return
                    off += n
                }
            }
            val done = ByteBuffer.allocate(37).order(ByteOrder.LITTLE_ENDIAN)
                .put(NativeBridge.FILE_DONE.toByte())
                .putInt(tx.id)
                .put(sha.digest()).array()
            if (NativeBridge.nativeSendReliable(handle, NativeBridge.CH_FILE, 0, done)) {
                sentOk = true
            }
        } catch (e: Exception) {
            Log.e("wllink", "streamTxFile failed", e)
        } finally {
            var next: TxFile? = null
            var batchDone = 0
            var batchTot = 0
            synchronized(txLock) {
                if (activeTx?.id == tx.id) activeTx = null
                if (sentOk) txBatchDone++
                batchDone = txBatchDone
                batchTot = txBatchTotal
                next = startNextTxLocked()
            }
            if (next != null) {
                sendFileOffer(handle, next!!)
            } else if (sentOk) {
                updateStatus(if (batchTot > 1) "Sent $batchDone files" else "Sent ${tx.name}")
            }
        }
    }

    /* ---------- Public Controls for UI / Trackpad / Tile ---------- */

    fun sendCurrentClipboard() {
        Handler(Looper.getMainLooper()).post {
            val cm = getSystemService(ClipboardManager::class.java)
            val txt = cm.primaryClip?.getItemAt(0)?.coerceToText(this)?.toString()
            if (!txt.isNullOrEmpty()) sendClipboardText(txt, force = true)
            else updateStatus("Clipboard empty")
        }
    }

    private fun showShortToast(msg: String) {
        mainHandler.post {
            try { Toast.makeText(applicationContext, msg, Toast.LENGTH_SHORT).show() } catch (_: Exception) {}
        }
    }

    private fun decodeUriToPngBytes(uri: Uri): ByteArray? {
        try {
            val maxRaw = 25 * 1024 * 1024
            val baos = ByteArrayOutputStream()
            contentResolver.openInputStream(uri)?.use { ins ->
                val buf = ByteArray(16384)
                var total = 0
                while (true) {
                    val n = ins.read(buf)
                    if (n <= 0) break
                    total += n
                    if (total > maxRaw) return null
                    baos.write(buf, 0, n)
                }
            } ?: return null
            val raw = baos.toByteArray()
            if (raw.isEmpty()) return null

            val maxClip = 10 * 1024 * 1024
            val isPng = raw.size >= 8 &&
                raw[0] == 0x89.toByte() && raw[1] == 0x50.toByte() &&
                raw[2] == 0x4E.toByte() && raw[3] == 0x47.toByte() &&
                raw[4] == 0x0D.toByte() && raw[5] == 0x0A.toByte() &&
                raw[6] == 0x1A.toByte() && raw[7] == 0x0A.toByte()
            if (isPng && raw.size <= maxClip) return raw

            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(raw, 0, raw.size, bounds)
            var sample = 1
            var maxDim = maxOf(bounds.outWidth, bounds.outHeight)
            while (maxDim / sample > 2560) sample *= 2

            val opts = BitmapFactory.Options().apply { inSampleSize = sample }
            var bmp = BitmapFactory.decodeByteArray(raw, 0, raw.size, opts) ?: return null
            try {
                for (attempt in 0 until 3) {
                    val out = ByteArrayOutputStream()
                    bmp.compress(Bitmap.CompressFormat.PNG, 100, out)
                    val png = out.toByteArray()
                    if (png.size <= maxClip) return png
                    val nw = (bmp.width * 3) / 4
                    val nh = (bmp.height * 3) / 4
                    if (nw < 64 || nh < 64) return null
                    val scaled = Bitmap.createScaledBitmap(bmp, nw, nh, true)
                    if (scaled !== bmp) bmp.recycle()
                    bmp = scaled
                }
            } finally {
                if (!bmp.isRecycled) bmp.recycle()
            }
            return null
        } catch (e: Exception) {
            Log.e("wllink", "decodeUriToPngBytes failed", e)
            return null
        }
    }

    fun sendClipboardBytes(kind: Int, raw: ByteArray, label: String, force: Boolean = true, showToast: Boolean = false) {
        val handle = sessionHandle
        if (handle == 0L || !uiState.connected) return
        if (raw.isEmpty() || raw.size > 10 * 1024 * 1024) return
        val sha = MessageDigest.getInstance("SHA-256").digest(raw)
        if (!force && lastClipSha != null && lastClipSha.contentEquals(sha)) return
        lastClipSha = sha

        ioExec.execute {
            val ok = if (raw.size + 33 <= 60000) {
                val pkt = ByteArray(33 + raw.size)
                pkt[0] = kind.toByte()
                System.arraycopy(sha, 0, pkt, 1, 32)
                System.arraycopy(raw, 0, pkt, 33, raw.size)
                NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CLIPBOARD, 0, pkt)
            } else {
                val chunkSz = 57344
                var off = 0
                var allOk = true
                while (off < raw.size) {
                    val take = minOf(chunkSz, raw.size - off)
                    val pkt = ByteArray(10 + take)
                    pkt[0] = NativeBridge.CLIP_CHUNK.toByte()
                    pkt[1] = kind.toByte()
                    pkt[2] = (raw.size and 0xff).toByte()
                    pkt[3] = ((raw.size ushr 8) and 0xff).toByte()
                    pkt[4] = ((raw.size ushr 16) and 0xff).toByte()
                    pkt[5] = ((raw.size ushr 24) and 0xff).toByte()
                    pkt[6] = (off and 0xff).toByte()
                    pkt[7] = ((off ushr 8) and 0xff).toByte()
                    pkt[8] = ((off ushr 16) and 0xff).toByte()
                    pkt[9] = ((off ushr 24) and 0xff).toByte()
                    System.arraycopy(raw, off, pkt, 10, take)
                    if (!NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CLIPBOARD, 0, pkt)) {
                        allOk = false
                        break
                    }
                    off += take
                }
                allOk
            }
            if (ok) {
                val peer = uiState.peerName.ifEmpty { "Arch" }
                updateStatus("Copied $label to $peer")
                if (showToast) showShortToast("Copied $label to $peer")
            } else if (showToast) {
                showShortToast("Failed to copy to clipboard")
            }
        }
    }

    fun sendClipboardText(text: String, force: Boolean = false, showToast: Boolean = false) {
        val raw = text.toByteArray(Charsets.UTF_8)
        sendClipboardBytes(NativeBridge.CLIP_UTF8, raw, "text", force = force, showToast = showToast)
    }

    fun setTrackpadActive(active: Boolean) {
        val prev = trackpadActive.getAndSet(active)
        if (!active) {
            mainHandler.removeCallbacks(trackpadKeepaliveRunnable)
            syncPowerLocks(uiState.micStreaming || uiState.camStreaming || uiState.relayStreaming)
            return
        }
        if (!uiState.connected || uiState.transport != "wifi") return
        syncPowerLocks(uiState.micStreaming || uiState.camStreaming || uiState.relayStreaming)
        val now = SystemClock.elapsedRealtime()
        if (prev && now - lastInputTxMs >= TRACKPAD_WARM_TTL_MS) return
        if (!prev) lastInputTxMs = now
        val h = sessionHandle
        if (h != 0L && !prev) {
            ioExec.execute { NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, trackpadKeepalivePkt) }
        }
        mainHandler.removeCallbacks(trackpadKeepaliveRunnable)
        mainHandler.postDelayed(trackpadKeepaliveRunnable, TRACKPAD_KEEPALIVE_MS)
    }

    fun setMediaWatch(active: Boolean) {
        val prev = mediaWatching.getAndSet(active)
        val h = sessionHandle
        if (h == 0L || !uiState.connected) return
        if (active == prev && (!active || uiState.media.loaded)) return
        val pkt = byteArrayOf(NativeBridge.MEDIA_WATCH.toByte(), if (active) 1 else 0)
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun setMasterVolume(pct: Int) {
        val h = sessionHandle; if (h == 0L) return
        val clamped = pct.coerceIn(0, 150)
        val pkt = byteArrayOf(NativeBridge.MEDIA_SINK_VOL.toByte(), clamped.toByte())
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun setMasterMute(muted: Boolean) {
        val h = sessionHandle; if (h == 0L) return
        val pkt = byteArrayOf(NativeBridge.MEDIA_SINK_MUTE.toByte(), if (muted) 1 else 0)
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun selectOutputSink(sinkIdx: Int) {
        val h = sessionHandle; if (h == 0L) return
        val pkt = byteArrayOf(NativeBridge.MEDIA_SET_SINK.toByte(), (sinkIdx and 0xff).toByte())
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun setAppVolume(appIdx: Int, pct: Int) {
        val h = sessionHandle; if (h == 0L) return
        val clamped = pct.coerceIn(0, 150)
        val pkt = byteArrayOf(NativeBridge.MEDIA_APP_VOL.toByte(), (appIdx and 0xff).toByte(), clamped.toByte())
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun setAppMute(appIdx: Int, muted: Boolean) {
        val h = sessionHandle; if (h == 0L) return
        val pkt = byteArrayOf(NativeBridge.MEDIA_APP_MUTE.toByte(), (appIdx and 0xff).toByte(), if (muted) 1 else 0)
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun setAppRoute(appIdx: Int, sinkIdx: Int) {
        val h = sessionHandle; if (h == 0L) return
        val si = if (sinkIdx < 0) 255 else (sinkIdx and 0xff)
        val pkt = byteArrayOf(NativeBridge.MEDIA_APP_ROUTE.toByte(), (appIdx and 0xff).toByte(), si.toByte())
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun sendMediaPlayerCmd(appIdx: Int, cmd: Int) {
        val h = sessionHandle; if (h == 0L) return
        val pkt = byteArrayOf(NativeBridge.MEDIA_PLAYER_CMD.toByte(), (appIdx and 0xff).toByte(), (cmd and 0xff).toByte())
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun seekMediaPlayer(appIdx: Int, posMs: Long) {
        val h = sessionHandle; if (h == 0L) return
        val clamped = posMs.coerceIn(0L, 0xFFFFFFFFL).toInt()
        val pkt = ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.MEDIA_PLAYER_SEEK.toByte())
            .put((appIdx and 0xff).toByte())
            .putInt(clamped).array()
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun setInputVolume(pct: Int) {
        val h = sessionHandle; if (h == 0L) return
        val clamped = pct.coerceIn(0, 150)
        val pkt = byteArrayOf(NativeBridge.MEDIA_SRC_VOL.toByte(), clamped.toByte())
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun setInputMute(muted: Boolean) {
        val h = sessionHandle; if (h == 0L) return
        val pkt = byteArrayOf(NativeBridge.MEDIA_SRC_MUTE.toByte(), if (muted) 1 else 0)
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun selectInputSource(srcIdx: Int) {
        val h = sessionHandle; if (h == 0L) return
        val pkt = byteArrayOf(NativeBridge.MEDIA_SET_SRC.toByte(), (srcIdx and 0xff).toByte())
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_MEDIA, 0, pkt) }
    }

    fun onTrackpadTouchDown() {
        val now = SystemClock.elapsedRealtime()
        val prev = lastInputTxMs
        lastInputTxMs = now
        val h = sessionHandle
        if (h != 0L && uiState.connected && uiState.transport == "wifi") {
            if (now - prev >= TRACKPAD_KEEPALIVE_MS) {
                NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, trackpadKeepalivePkt)
            }
            if (trackpadActive.get()) {
                mainHandler.removeCallbacks(trackpadKeepaliveRunnable)
                mainHandler.postDelayed(trackpadKeepaliveRunnable, TRACKPAD_KEEPALIVE_MS)
            }
        }
    }

    private fun markInputTx() {
        val now = SystemClock.elapsedRealtime()
        val wasExpired = (now - lastInputTxMs) >= TRACKPAD_WARM_TTL_MS
        lastInputTxMs = now
        if (wasExpired && trackpadActive.get() && uiState.connected && uiState.transport == "wifi") {
            mainHandler.removeCallbacks(trackpadKeepaliveRunnable)
            mainHandler.postDelayed(trackpadKeepaliveRunnable, TRACKPAD_KEEPALIVE_MS)
        }
    }

    fun sendPointerMove(dxPx: Float, dyPx: Float) {
        val h = sessionHandle; if (h == 0L) return
        markInputTx()
        val dx16 = (dxPx * 16f).toInt().coerceIn(-32767, 32767).toShort()
        val dy16 = (dyPx * 16f).toInt().coerceIn(-32767, 32767).toShort()
        val pkt = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.IN_PTR_MOVE.toByte()).putShort(dx16).putShort(dy16).array()
        NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, pkt)
    }

    fun sendPointerButton(btn: Int, pressed: Boolean) {
        val h = sessionHandle; if (h == 0L) return
        markInputTx()
        val pkt = ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.IN_PTR_BTN.toByte()).putInt(btn).put(if (pressed) 1 else 0).array()
        NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, pkt)
    }

    fun sendPointerScroll(dxPx: Float, dyPx: Float) {
        val h = sessionHandle; if (h == 0L) return
        markInputTx()
        val dx16 = (dxPx * 16f).toInt().coerceIn(-32767, 32767).toShort()
        val dy16 = (dyPx * 16f).toInt().coerceIn(-32767, 32767).toShort()
        val pkt = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.IN_PTR_SCROLL.toByte()).putShort(dx16).putShort(dy16).array()
        NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, pkt)
    }

    private fun sendEvdevNow(h: Long, keycode: Int, pressed: Boolean) {
        val pkt = ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.IN_KEY_EVDEV.toByte()).putInt(keycode).put(if (pressed) 1 else 0).array()
        NativeBridge.nativeSendReliable(h, NativeBridge.CH_INPUT, 0, pkt)
    }

    fun sendKeyEvdev(keycode: Int, pressed: Boolean) {
        val h = sessionHandle; if (h == 0L) return
        markInputTx()
        keyExec.execute { sendEvdevNow(h, keycode, pressed) }
    }

    fun sendKeyCombo(mods: IntArray, keycode: Int) {
        val h = sessionHandle; if (h == 0L) return
        markInputTx()
        val mCopy = mods.copyOf()
        keyExec.execute {
            for (m in mCopy) sendEvdevNow(h, m, true)
            sendEvdevNow(h, keycode, true)
            sendEvdevNow(h, keycode, false)
            for (i in mCopy.size - 1 downTo 0) sendEvdevNow(h, mCopy[i], false)
        }
    }

    fun sendTextWithMods(mods: IntArray, text: String) {
        val h = sessionHandle; if (h == 0L || text.isEmpty()) return
        markInputTx()
        val mCopy = mods.copyOf()
        val raw = text.toByteArray(Charsets.UTF_8)
        val pkt = ByteArray(1 + raw.size)
        pkt[0] = NativeBridge.IN_KEY_UTF8.toByte()
        System.arraycopy(raw, 0, pkt, 1, raw.size)
        keyExec.execute {
            for (m in mCopy) sendEvdevNow(h, m, true)
            NativeBridge.nativeSendReliable(h, NativeBridge.CH_INPUT, 0, pkt)
            for (i in mCopy.size - 1 downTo 0) sendEvdevNow(h, mCopy[i], false)
        }
    }

    fun sendKeyUtf8(text: String) {
        sendTextWithMods(IntArray(0), text)
    }

    fun sendWorkspaceStep(delta: Int) {
        val h = sessionHandle; if (h == 0L) return
        markInputTx()
        val pkt = byteArrayOf(NativeBridge.IN_WS_STEP.toByte(), delta.coerceIn(-1, 1).toByte())
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_INPUT, 0, pkt) }
    }

    fun sendShortcut(id: Int) {
        val h = sessionHandle; if (h == 0L) return
        markInputTx()
        val pkt = byteArrayOf(NativeBridge.IN_SHORTCUT.toByte(), (id and 0xff).toByte())
        keyExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_INPUT, 0, pkt) }
    }

    fun toggleMic(enable: Boolean) {
        val h = sessionHandle; if (h == 0L) return
        ioExec.execute { setMicInternal(h, enable, true) }
    }

    fun toggleRelay(enable: Boolean) {
        val h = sessionHandle; if (h == 0L) return
        ioExec.execute { setRelayInternal(h, enable, true) }
    }

    fun toggleCam(enable: Boolean, cfg: CamConfig = uiState.camCfg) {
        val h = sessionHandle; if (h == 0L) return
        ioExec.execute { setCamInternal(h, enable, cfg, true) }
    }

    private fun sendCamCfgPacket(handle: Long, cfg: CamConfig) {
        val clean = if (cfg.lens == 1) cfg.copy(torch = false) else cfg
        val rot = CameraStreamer.initialRotationIdx(this, clean.lens).toByte()
        val pkt = ByteBuffer.allocate(11).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.CTRL_CAM_CFG.toByte())
            .putShort(clean.width.toShort())
            .putShort(clean.height.toShort())
            .put(clean.fps.toByte())
            .put(clean.lens.toByte())
            .put(if (clean.torch) 1 else 0)
            .put(rot)
            .putShort(clean.bitrateKbps.toShort()).array()
        NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
    }

    fun updateCamConfig(cfg: CamConfig) {
        val clean = if (cfg.lens == 1) cfg.copy(torch = false) else cfg
        val h = sessionHandle
        if (uiState.camOn && h != 0L) {
            ioExec.execute { setCamInternal(h, true, clean, true) }
        } else {
            publish(uiState.copy(camCfg = clean))
            if (h != 0L && uiState.connected) {
                ioExec.execute { sendCamCfgPacket(h, clean) }
            }
        }
    }

    private fun flushPendingShares() {
        val uris: List<Uri>
        val txt: String?
        val png: ByteArray?
        synchronized(pendingShareLock) {
            uris = ArrayList(pendingShareUris)
            pendingShareUris.clear()
            txt = pendingShareText
            pendingShareText = null
            png = pendingClipPng
            pendingClipPng = null
        }
        if (png != null) sendClipboardBytes(NativeBridge.CLIP_PNG, png, "Image", force = true, showToast = true)
        if (!txt.isNullOrEmpty()) sendClipboardText(txt, force = true, showToast = true)
        for (u in uris) sendFileUri(u)
    }

    private fun setMicInternal(handle: Long, enable: Boolean, notifyPeer: Boolean) {
        synchronized(streamLock) {
            if (enable) {
                if (!hasPerm(Manifest.permission.RECORD_AUDIO)) {
                    publish(uiState.copy(micOn = false, micStreaming = false, lastStatus = "Mic permission required"))
                    val pkt = byteArrayOf(NativeBridge.CTRL_STREAM_CMD.toByte(), NativeBridge.STREAM_MIC.toByte(), 0)
                    NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
                    return
                }
                /* Standby until a Linux app actually records from Phone Mic (CTRL_STREAM_DEMAND=1) */
                publish(uiState.copy(micOn = true))
                refreshFgNotif()
                if (notifyPeer) {
                    val pkt = byteArrayOf(NativeBridge.CTRL_STREAM_CMD.toByte(), NativeBridge.STREAM_MIC.toByte(), 1)
                    NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
                }
            } else {
                NativeBridge.nativeMicStop(handle)
                publish(uiState.copy(micOn = false, micStreaming = false))
                syncPowerLocks(uiState.camStreaming || uiState.relayStreaming)
                refreshFgNotif()
                if (notifyPeer) {
                    val pkt = byteArrayOf(NativeBridge.CTRL_STREAM_CMD.toByte(), NativeBridge.STREAM_MIC.toByte(), 0)
                    NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
                }
            }
        }
    }

    private fun setMicDemand(handle: Long, active: Boolean) {
        synchronized(streamLock) {
            if (sessionHandle != handle) return
            if (active) {
                if (!uiState.micOn || uiState.micStreaming) return
                if (Build.VERSION.SDK_INT >= 30) {
                    startFg("Starting Phone Mic…", ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE)
                }
                val ok = NativeBridge.nativeMicStart(handle)
                if (ok) {
                    publish(uiState.copy(micStreaming = true))
                    syncPowerLocks(true)
                    refreshFgNotif()
                } else {
                    publish(uiState.copy(micOn = false, micStreaming = false, lastStatus = "Mic permission required"))
                    syncPowerLocks(uiState.camStreaming || uiState.relayStreaming)
                    refreshFgNotif()
                    val pkt = byteArrayOf(NativeBridge.CTRL_STREAM_CMD.toByte(), NativeBridge.STREAM_MIC.toByte(), 0)
                    NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
                }
            } else {
                if (!uiState.micStreaming) return
                NativeBridge.nativeMicStop(handle)
                publish(uiState.copy(micStreaming = false))
                syncPowerLocks(uiState.camStreaming || uiState.relayStreaming)
                refreshFgNotif()
            }
        }
    }

    private fun setRelayInternal(handle: Long, enable: Boolean, notifyPeer: Boolean) {
        synchronized(streamLock) {
            if (enable) {
                /* Standby until PC actually plays non-silent audio (CTRL_STREAM_DEMAND=1) */
                publish(uiState.copy(relayOn = true))
                refreshFgNotif()
                if (notifyPeer) {
                    val pkt = byteArrayOf(NativeBridge.CTRL_STREAM_CMD.toByte(), NativeBridge.STREAM_AUDIO_RELAY.toByte(), 1)
                    NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
                }
            } else {
                NativeBridge.nativeRelayStop(handle)
                publish(uiState.copy(relayOn = false, relayStreaming = false))
                syncPowerLocks(uiState.micStreaming || uiState.camStreaming)
                refreshFgNotif()
                if (notifyPeer) {
                    val pkt = byteArrayOf(NativeBridge.CTRL_STREAM_CMD.toByte(), NativeBridge.STREAM_AUDIO_RELAY.toByte(), 0)
                    NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
                }
            }
        }
    }

    private fun setRelayDemand(handle: Long, active: Boolean) {
        synchronized(streamLock) {
            if (sessionHandle != handle) return
            if (active) {
                if (!uiState.relayOn || uiState.relayStreaming) return
                val ok = NativeBridge.nativeRelayStart(handle)
                if (ok) {
                    publish(uiState.copy(relayStreaming = true))
                    syncPowerLocks(true)
                    refreshFgNotif()
                } else {
                    publish(uiState.copy(relayOn = false, relayStreaming = false, lastStatus = "Audio Relay failed"))
                    syncPowerLocks(uiState.micStreaming || uiState.camStreaming)
                    refreshFgNotif()
                    val pkt = byteArrayOf(NativeBridge.CTRL_STREAM_CMD.toByte(), NativeBridge.STREAM_AUDIO_RELAY.toByte(), 0)
                    NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
                }
            } else {
                if (!uiState.relayStreaming) return
                NativeBridge.nativeRelayStop(handle)
                publish(uiState.copy(relayStreaming = false))
                syncPowerLocks(uiState.micStreaming || uiState.camStreaming)
                refreshFgNotif()
            }
        }
    }

    private fun sendCamCmdPacket(handle: Long, active: Boolean, clean: CamConfig) {
        val rot = CameraStreamer.initialRotationIdx(this, clean.lens).toByte()
        val pkt = ByteBuffer.allocate(13).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.CTRL_STREAM_CMD.toByte())
            .put(NativeBridge.STREAM_CAM.toByte())
            .put(if (active) 1 else 0)
            .putShort(clean.width.toShort())
            .putShort(clean.height.toShort())
            .put(clean.fps.toByte())
            .put(clean.lens.toByte())
            .put(if (clean.torch) 1 else 0)
            .put(rot)
            .putShort(clean.bitrateKbps.toShort()).array()
        NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
    }

    private fun setCamInternal(handle: Long, enable: Boolean, cfg: CamConfig, notifyPeer: Boolean) {
        synchronized(streamLock) {
            val prev = uiState.camCfg
            val wasOn = uiState.camOn
            val clean = if (cfg.lens == 1) cfg.copy(torch = false) else cfg
            if (enable) {
                if (!hasPerm(Manifest.permission.CAMERA)) {
                    publish(uiState.copy(camOn = false, camStreaming = false, camCfg = clean, lastStatus = "Camera permission required"))
                    sendCamCmdPacket(handle, false, clean)
                    return
                }
                val torchOnly = wasOn &&
                    clean.width == prev.width && clean.height == prev.height &&
                    clean.fps == prev.fps && clean.lens == prev.lens
                if (uiState.camStreaming) {
                    if (torchOnly) {
                        /* Instant <15 ms torch update via Camera2 setRepeatingRequest (zero video interruption!) */
                        camStreamer.setTorch(clean.torch && clean.lens == 0)
                        publish(uiState.copy(camOn = true, camStreaming = true, camCfg = clean))
                        if (notifyPeer) sendCamCfgPacket(handle, clean)
                        return
                    }
                    /* Already streaming to an active consumer -> apply new lens/res/fps live! */
                    if (Build.VERSION.SDK_INT >= 30) {
                        startFg("Updating Phone Camera…", ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA)
                    }
                    CameraStreamer.setStandbyTorch(this, false)
                    val ok = camStreamer.start(clean)
                    if (!ok) {
                        publish(uiState.copy(camOn = false, camStreaming = false, camCfg = clean, lastStatus = "Camera busy or permission required"))
                        syncPowerLocks(uiState.micStreaming || uiState.relayStreaming)
                        refreshFgNotif()
                        sendCamCmdPacket(handle, false, clean)
                        return
                    }
                    publish(uiState.copy(camOn = true, camStreaming = true, camCfg = clean))
                } else {
                    /* Standby until a Linux app opens /dev/videoN (CTRL_STREAM_DEMAND=1) */
                    publish(uiState.copy(camOn = true, camStreaming = false, camCfg = clean))
                    CameraStreamer.setStandbyTorch(this, clean.torch && clean.lens == 0)
                }
                refreshFgNotif()
                if (notifyPeer) {
                    if (torchOnly) sendCamCfgPacket(handle, clean)
                    else sendCamCmdPacket(handle, true, clean)
                }
            } else {
                camStreamer.stop()
                CameraStreamer.setStandbyTorch(this, false)
                publish(uiState.copy(camOn = false, camStreaming = false, camCfg = clean))
                syncPowerLocks(uiState.micStreaming || uiState.relayStreaming)
                refreshFgNotif()
                if (notifyPeer) sendCamCmdPacket(handle, false, clean)
            }
        }
    }

    private fun setCamDemand(handle: Long, active: Boolean) {
        synchronized(streamLock) {
            if (sessionHandle != handle) return
            if (active) {
                if (!uiState.camOn || uiState.camStreaming) return
                val cfg = uiState.camCfg
                if (Build.VERSION.SDK_INT >= 30) {
                    startFg("Starting Phone Camera…", ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA)
                }
                CameraStreamer.setStandbyTorch(this, false)
                val ok = camStreamer.start(cfg)
                if (ok) {
                    publish(uiState.copy(camStreaming = true))
                    syncPowerLocks(true)
                    refreshFgNotif()
                } else {
                    publish(uiState.copy(camOn = false, camStreaming = false, lastStatus = "Camera busy or permission required"))
                    syncPowerLocks(uiState.micStreaming || uiState.relayStreaming)
                    refreshFgNotif()
                    sendCamCmdPacket(handle, false, cfg)
                }
            } else {
                if (!uiState.camStreaming) return
                camStreamer.stop()
                if (uiState.camOn && uiState.camCfg.torch && uiState.camCfg.lens == 0) {
                    CameraStreamer.setStandbyTorch(this, true)
                }
                publish(uiState.copy(camStreaming = false))
                syncPowerLocks(uiState.micStreaming || uiState.relayStreaming)
                refreshFgNotif()
            }
        }
    }

    private fun sendHello(handle: Long) {
        val bm = getSystemService(BatteryManager::class.java)
        val pct = bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY).coerceIn(0, 100)
        val chg = if (bm.isCharging) 1 else 0
        val name = (Build.MODEL ?: "Android").toByteArray(Charsets.UTF_8)
        val pkt = ByteBuffer.allocate(5 + name.size).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.CTRL_HELLO.toByte())
            .put(pct.toByte())
            .put(chg.toByte())
            .putShort((0x1f or NativeBridge.CAP_SHORTCUTS or NativeBridge.CAP_MEDIA).toShort())
            .put(name).array()
        NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
    }

    @Synchronized
    private fun disconnectInternal(statusMsg: String, keepFg: Boolean = false) {
        running.set(false)
        mainHandler.removeCallbacks(trackpadKeepaliveRunnable)
        camStreamer.stop()
        CameraStreamer.setStandbyTorch(this, false)
        syncPowerLocks(false)
        closeRxFile(delete = true)
        synchronized(txLock) {
            txQueue.clear()
            activeTx = null
            txBatchDone = 0
            txBatchTotal = 0
        }
        val h = sessionHandle
        sessionHandle = 0L
        if (h != 0L) NativeBridge.nativeWakeUdp(h)
        val ut = udpThread
        udpThread = null
        if (ut != null && ut !== Thread.currentThread()) {
            try { ut.join(300) } catch (_: Exception) {}
        }
        try { tcpSocket?.close() } catch (_: Exception) {}
        tcpSocket = null
        try { tcpPfd?.close() } catch (_: Exception) {}
        tcpPfd = null
        if (h != 0L) NativeBridge.nativeDestroySession(h)
        publish(
            LinkUiState(
                connected = false,
                connecting = false,
                reconnecting = keepFg && desiredConnected.get(),
                camCfg = uiState.camCfg,
                shortcuts = uiState.shortcuts,
                lastStatus = statusMsg
            )
        )
        if (keepFg && desiredConnected.get()) {
            startFg(statusMsg.ifEmpty { "Reconnecting…" })
        }
    }

    private fun writeU32Le(out: OutputStream, v: Int) {
        out.write(byteArrayOf((v and 0xff).toByte(), ((v ushr 8) and 0xff).toByte(),
                              ((v ushr 16) and 0xff).toByte(), ((v ushr 24) and 0xff).toByte()))
    }

    private fun readU32Le(inp: DataInputStream): Int {
        val b = ByteArray(4)
        inp.readFully(b)
        return (b[0].toInt() and 0xff) or ((b[1].toInt() and 0xff) shl 8) or
               ((b[2].toInt() and 0xff) shl 16) or ((b[3].toInt() and 0xff) shl 24)
    }
}
