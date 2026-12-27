package com.voidrose.wllink

import android.app.*
import android.content.*
import android.content.pm.ServiceInfo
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
import androidx.core.app.NotificationCompat
import java.io.*
import java.net.*
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

data class LinkUiState(
    val connected: Boolean = false,
    val connecting: Boolean = false,
    val reconnecting: Boolean = false,
    val peerName: String = "",
    val transport: String = "none",
    val rttMs: Int = -1,
    val micOn: Boolean = false,
    val camOn: Boolean = false,
    val relayOn: Boolean = false,
    val camCfg: CamConfig = CamConfig(),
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

    @Volatile private var sessionHandle: Long = 0L
    @Volatile private var tcpSocket: Socket? = null
    @Volatile private var tcpPfd: ParcelFileDescriptor? = null
    private val running = AtomicBoolean(false)
    private val desiredConnected = AtomicBoolean(false)
    private val reconnecting = AtomicBoolean(false)
    private var lastClipSha: ByteArray? = null

    private var wifiLock: WifiManager.WifiLock? = null
    private var wakeLock: PowerManager.WakeLock? = null
    private var netCb: ConnectivityManager.NetworkCallback? = null
    private val mainHandler = Handler(Looper.getMainLooper())
    private var backoffMs = 1000L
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
    private val pendingTx = java.util.concurrent.ConcurrentHashMap<Int, TxFile>()
    private val pendingShareLock = Any()
    private val pendingShareUris = ArrayList<Uri>()
    private var pendingShareText: String? = null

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
            val keepWifi = uiState.connected && uiState.transport == "wifi"
            if (keepWifi || streaming) {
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
                (if (uiState.micOn) ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE else 0) or
                (if (uiState.camOn) ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA else 0) or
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
        if (st.micOn) streams.add("Mic")
        if (st.camOn) streams.add("Camera")
        if (st.relayOn) streams.add("Relay")
        val tr = if (st.transport == "usb") "USB" else "Wi-Fi"
        val txt = if (streams.isNotEmpty()) "${streams.joinToString(" · ")} · $tr"
                  else "Connected · $tr"
        startFg(txt)
    }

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

            /* 16s TCP read timeout detects half-open zombie Wi-Fi sockets cleanly (PC pings every 5s) */
            sock.soTimeout = 16000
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
            /* Hold low-latency Wi-Fi lock on Wi-Fi while connected so 120Hz trackpad & clipboard stay < 5ms */
            if (!isUsb) {
                try { if (wifiLock?.isHeld == false) wifiLock?.acquire() } catch (_: Exception) {}
            }

            val tr = if (isUsb) "usb" else "wifi"
            publish(
                LinkUiState(
                    connected = true,
                    connecting = false,
                    peerName = serverName.ifEmpty { "Arch" },
                    transport = tr,
                    rttMs = if (isUsb) 1 else -1,
                    camCfg = uiState.camCfg,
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
            flushPendingShares()

            // Spawn UDP reader loop for low-latency PC->Phone AudioRelay on Wi-Fi
            if (!isUsb && localUdpPort > 0) {
                ioExec.execute { udpReaderLoop(handle) }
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
            try { Thread.sleep(5000) } catch (_: InterruptedException) { break }
            if (!running.get() || sessionHandle != handle) break
            val us = System.nanoTime() / 1000L
            val ping = ByteBuffer.allocate(9).order(ByteOrder.LITTLE_ENDIAN)
                .put(NativeBridge.CTRL_PING.toByte()).putLong(us).array()
            if (!NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, ping)) break
            if (++tick % 6 == 0) sendHello(handle)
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
        }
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
                    publish(uiState.copy(camCfg = cfg))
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
                pendingTx.remove(fid)
            }
            NativeBridge.FILE_ACCEPT -> {
                val tx = pendingTx.remove(fid) ?: return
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
                val nameBytes = name.toByteArray(Charsets.UTF_8)
                val offer = ByteBuffer.allocate(15 + nameBytes.size).order(ByteOrder.LITTLE_ENDIAN)
                    .put(NativeBridge.FILE_OFFER.toByte())
                    .putInt(fid)
                    .putLong(size)
                    .putShort(nameBytes.size.toShort())
                    .put(nameBytes).array()
                pendingTx[fid] = TxFile(fid, uri, name, size)
                NativeBridge.nativeSendReliable(handle, NativeBridge.CH_FILE, 0, offer)
                updateStatus("Sending $name…")
            } catch (e: Exception) {
                Log.e("wllink", "sendFileUri failed", e)
            }
        }
    }

    private fun streamTxFile(handle: Long, tx: TxFile) {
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
            NativeBridge.nativeSendReliable(handle, NativeBridge.CH_FILE, 0, done)
            updateStatus("Sent ${tx.name}")
        } catch (e: Exception) {
            Log.e("wllink", "streamTxFile failed", e)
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

    fun sendClipboardText(text: String, force: Boolean = false) {
        val handle = sessionHandle
        if (handle == 0L || !uiState.connected) return
        val raw = text.toByteArray(Charsets.UTF_8)
        if (raw.size + 33 > 65536) return
        val sha = MessageDigest.getInstance("SHA-256").digest(raw)
        if (!force && lastClipSha != null && lastClipSha.contentEquals(sha)) return
        lastClipSha = sha
        val pkt = ByteArray(33 + raw.size)
        pkt[0] = NativeBridge.CLIP_UTF8.toByte()
        System.arraycopy(sha, 0, pkt, 1, 32)
        System.arraycopy(raw, 0, pkt, 33, raw.size)
        ioExec.execute {
            if (NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CLIPBOARD, 0, pkt)) {
                updateStatus("Clipboard sent")
            }
        }
    }

    fun sendPointerMove(dxPx: Float, dyPx: Float) {
        val h = sessionHandle; if (h == 0L) return
        val dx16 = (dxPx * 16f).toInt().coerceIn(-32767, 32767).toShort()
        val dy16 = (dyPx * 16f).toInt().coerceIn(-32767, 32767).toShort()
        val pkt = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.IN_PTR_MOVE.toByte()).putShort(dx16).putShort(dy16).array()
        NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, pkt)
    }

    fun sendPointerButton(btn: Int, pressed: Boolean) {
        val h = sessionHandle; if (h == 0L) return
        val pkt = ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.IN_PTR_BTN.toByte()).putInt(btn).put(if (pressed) 1 else 0).array()
        NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, pkt)
    }

    fun sendPointerScroll(dxPx: Float, dyPx: Float) {
        val h = sessionHandle; if (h == 0L) return
        val dx16 = (dxPx * 16f).toInt().coerceIn(-32767, 32767).toShort()
        val dy16 = (dyPx * 16f).toInt().coerceIn(-32767, 32767).toShort()
        val pkt = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.IN_PTR_SCROLL.toByte()).putShort(dx16).putShort(dy16).array()
        NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, pkt)
    }

    fun sendKeyEvdev(keycode: Int, pressed: Boolean) {
        val h = sessionHandle; if (h == 0L) return
        val pkt = ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN)
            .put(NativeBridge.IN_KEY_EVDEV.toByte()).putInt(keycode).put(if (pressed) 1 else 0).array()
        NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, pkt)
    }

    fun sendKeyUtf8(text: String) {
        val h = sessionHandle; if (h == 0L || text.isEmpty()) return
        val raw = text.toByteArray(Charsets.UTF_8)
        val pkt = ByteArray(1 + raw.size)
        pkt[0] = NativeBridge.IN_KEY_UTF8.toByte()
        System.arraycopy(raw, 0, pkt, 1, raw.size)
        ioExec.execute { NativeBridge.nativeSendReliable(h, NativeBridge.CH_INPUT, 0, pkt) }
    }

    fun sendWorkspaceStep(delta: Int) {
        val h = sessionHandle; if (h == 0L) return
        val pkt = byteArrayOf(NativeBridge.IN_WS_STEP.toByte(), delta.coerceIn(-1, 1).toByte())
        NativeBridge.nativeSendRealtime(h, NativeBridge.CH_INPUT, 0, pkt)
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

    fun updateCamConfig(cfg: CamConfig) {
        val clean = if (cfg.lens == 1) cfg.copy(torch = false) else cfg
        val h = sessionHandle
        if (uiState.camOn && h != 0L) {
            ioExec.execute { setCamInternal(h, true, clean, true) }
        } else {
            publish(uiState.copy(camCfg = clean))
            if (h != 0L && uiState.connected) {
                ioExec.execute {
                    val pkt = ByteBuffer.allocate(11).order(ByteOrder.LITTLE_ENDIAN)
                        .put(NativeBridge.CTRL_CAM_CFG.toByte())
                        .putShort(clean.width.toShort())
                        .putShort(clean.height.toShort())
                        .put(clean.fps.toByte())
                        .put(clean.lens.toByte())
                        .put(if (clean.torch) 1 else 0)
                        .put(0)
                        .putShort(clean.bitrateKbps.toShort()).array()
                    NativeBridge.nativeSendReliable(h, NativeBridge.CH_CONTROL, 0, pkt)
                }
            }
        }
    }

    private fun flushPendingShares() {
        val uris: List<Uri>
        val txt: String?
        synchronized(pendingShareLock) {
            uris = ArrayList(pendingShareUris)
            pendingShareUris.clear()
            txt = pendingShareText
            pendingShareText = null
        }
        if (!txt.isNullOrEmpty()) sendClipboardText(txt, force = true)
        for (u in uris) sendFileUri(u)
    }

    private fun setMicInternal(handle: Long, enable: Boolean, notifyPeer: Boolean) {
        /* Upgrade FGS type to MICROPHONE *before* opening AAudio capture (required on Android 11+ background!) */
        if (enable && Build.VERSION.SDK_INT >= 30) {
            startFg("Starting Phone Mic…", ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE)
        }
        val ok = if (enable) NativeBridge.nativeMicStart(handle) else { NativeBridge.nativeMicStop(handle); true }
        val active = enable && ok
        val status = if (enable && !ok) "Mic permission required" else uiState.lastStatus
        publish(uiState.copy(micOn = active, lastStatus = status))
        syncPowerLocks(active || uiState.camOn || uiState.relayOn)
        refreshFgNotif()
        /* Send state on user toggle OR NACK back to PC if remote enable failed so UIs stay 100% synced */
        if (notifyPeer || (enable && !ok)) {
            val pkt = byteArrayOf(NativeBridge.CTRL_STREAM_CMD.toByte(), NativeBridge.STREAM_MIC.toByte(), if (active) 1 else 0)
            NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
        }
    }

    private fun setRelayInternal(handle: Long, enable: Boolean, notifyPeer: Boolean) {
        val ok = if (enable) NativeBridge.nativeRelayStart(handle) else { NativeBridge.nativeRelayStop(handle); true }
        val active = enable && ok
        val status = if (enable && !ok) "Audio Relay failed" else uiState.lastStatus
        publish(uiState.copy(relayOn = active, lastStatus = status))
        syncPowerLocks(uiState.micOn || uiState.camOn || active)
        refreshFgNotif()
        if (notifyPeer || (enable && !ok)) {
            val pkt = byteArrayOf(NativeBridge.CTRL_STREAM_CMD.toByte(), NativeBridge.STREAM_AUDIO_RELAY.toByte(), if (active) 1 else 0)
            NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
        }
    }

    private fun setCamInternal(handle: Long, enable: Boolean, cfg: CamConfig, notifyPeer: Boolean) {
        val clean = if (cfg.lens == 1) cfg.copy(torch = false) else cfg
        /* Upgrade FGS type to CAMERA *before* opening Camera2 (required on Android 11+ background!) */
        if (enable && Build.VERSION.SDK_INT >= 30) {
            startFg("Starting Phone Camera…", ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA)
        }
        val ok = if (enable) camStreamer.start(clean) else { camStreamer.stop(); true }
        val active = enable && ok
        val status = if (enable && !ok) "Camera busy or permission required" else uiState.lastStatus
        publish(uiState.copy(camOn = active, camCfg = clean, lastStatus = status))
        syncPowerLocks(uiState.micOn || active || uiState.relayOn)
        refreshFgNotif()
        if (notifyPeer || (enable && !ok)) {
            val pkt = ByteBuffer.allocate(13).order(ByteOrder.LITTLE_ENDIAN)
                .put(NativeBridge.CTRL_STREAM_CMD.toByte())
                .put(NativeBridge.STREAM_CAM.toByte())
                .put(if (active) 1 else 0)
                .putShort(clean.width.toShort())
                .putShort(clean.height.toShort())
                .put(clean.fps.toByte())
                .put(clean.lens.toByte())
                .put(if (clean.torch) 1 else 0)
                .put(0)
                .putShort(clean.bitrateKbps.toShort()).array()
            NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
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
            .putShort(0x1f)
            .put(name).array()
        NativeBridge.nativeSendReliable(handle, NativeBridge.CH_CONTROL, 0, pkt)
    }

    @Synchronized
    private fun disconnectInternal(statusMsg: String, keepFg: Boolean = false) {
        running.set(false)
        camStreamer.stop()
        syncPowerLocks(false)
        closeRxFile(delete = true)
        pendingTx.clear()
        val h = sessionHandle
        sessionHandle = 0L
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
