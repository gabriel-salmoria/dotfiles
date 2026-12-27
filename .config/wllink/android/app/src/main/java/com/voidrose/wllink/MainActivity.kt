package com.voidrose.wllink

import android.Manifest
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.PowerManager
import android.provider.Settings
import android.text.Editable
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.*
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat

/* Minimal Void Rose capsule switch — exact visual twin of desktop wl_draw_switch */
private class VoidSwitch(
    context: Context,
    private val trackOff: Int,
    private val trackOn: Int,
    private val thumbOff: Int,
    private val thumbOn: Int,
    private val onToggle: (Boolean) -> Unit
) : View(context) {
    var checked: Boolean = false
        set(value) {
            if (field != value) {
                field = value
                invalidate()
            }
        }
    var suppress: Boolean = false

    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val rect = RectF()
    private val wPx = (38f * resources.displayMetrics.density).toInt()
    private val hPx = (22f * resources.displayMetrics.density).toInt()

    init {
        isClickable = true
        isFocusable = true
        setOnClickListener {
            if (!isEnabled) return@setOnClickListener
            checked = !checked
            if (!suppress) onToggle(checked)
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        setMeasuredDimension(wPx, hPx)
    }

    override fun onDraw(canvas: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        val r = h * 0.5f
        rect.set(0f, 0f, w, h)
        paint.color = if (checked) trackOn else trackOff
        paint.alpha = if (isEnabled) 255 else 110
        canvas.drawRoundRect(rect, r, r, paint)

        val pad = h * 0.16f
        val tr = (h - pad * 2f) * 0.5f
        val cx = if (checked) (w - pad - tr) else (pad + tr)
        paint.color = if (checked) thumbOn else thumbOff
        paint.alpha = if (isEnabled) 255 else 130
        canvas.drawCircle(cx, r, tr, paint)
    }
}

class MainActivity : AppCompatActivity() {

    private val bg = 0xFF09090B.toInt()
    private val surfaceHover = 0xFF1C1C22.toInt()
    private val border = 0xFF27272A.toInt()
    private val fg = 0xFFE4E4E7.toInt()
    private val fgBright = 0xFFFAFAFA.toInt()
    private val muted = 0xFF71717A.toInt()
    private val accent = 0xFFF472B6.toInt()
    private val warn = 0xFFFDE68A.toInt()

    private lateinit var store: LinkStore
    private lateinit var hdrTitle: TextView
    private lateinit var hdrMeta: TextView
    private lateinit var hdrBtn: TextView
    private lateinit var contentFrame: FrameLayout
    private lateinit var tabBtns: List<TextView>

    private lateinit var trackpadPage: LinearLayout
    private lateinit var devicesPage: ScrollView
    private lateinit var pairPage: LinearLayout
    private var qrScanner: QrScannerView? = null
    private lateinit var qrBusyNote: TextView

    private lateinit var swMic: VoidSwitch
    private lateinit var swCam: VoidSwitch
    private lateinit var swRelay: VoidSwitch
    private lateinit var swTorch: VoidSwitch
    private lateinit var torchRowView: LinearLayout
    private lateinit var statusLine: TextView
    private lateinit var lensBack: TextView
    private lateinit var lensFront: TextView
    private lateinit var res720: TextView
    private lateinit var res1080: TextView
    private lateinit var fps30: TextView
    private lateinit var fps60: TextView
    private lateinit var unpairBtn: TextView

    private var activeTab = 0
    private var confirmUnpair = false
    private val FILE_PICK_REQ = 101

    private val stateListener: (LinkUiState) -> Unit = { st ->
        runOnUiThread { renderState(st) }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        /* Crisp dark Void Rose system bars & Android 15 edge-to-edge inset safety */
        WindowCompat.setDecorFitsSystemWindows(window, false)
        @Suppress("DEPRECATION")
        window.statusBarColor = bg
        @Suppress("DEPRECATION")
        window.navigationBarColor = bg
        WindowInsetsControllerCompat(window, window.decorView).apply {
            isAppearanceLightStatusBars = false
            isAppearanceLightNavigationBars = false
        }

        store = LinkStore(this)
        requestPerms()

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            layoutParams = ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        ViewCompat.setOnApplyWindowInsetsListener(root) { v, insets ->
            val bars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout()
            )
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            insets
        }

        // Top Header (matches Void Rose desktop popovers)
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(16), dp(14), dp(16), dp(12))
        }
        hdrTitle = text("wllink", 15f, true, fgBright).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        hdrMeta = text("offline", 12f, false, muted).apply {
            setPadding(0, 0, dp(12), 0)
        }
        hdrBtn = pill("Connect", active = false).apply {
            setOnClickListener {
                val st = LinkService.uiState
                if (st.connected || st.connecting || st.reconnecting) {
                    stopOrSignalService(LinkService.ACTION_DISCONNECT)
                } else {
                    startLinkService(Intent(this@MainActivity, LinkService::class.java).setAction(LinkService.ACTION_CONNECT))
                }
            }
        }
        header.addView(hdrTitle)
        header.addView(hdrMeta)
        header.addView(hdrBtn)
        root.addView(header)
        root.addView(hairline())

        // Main content container
        contentFrame = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        trackpadPage = buildTrackpadPage()
        devicesPage = buildDevicesPage()
        pairPage = buildPairPage()
        contentFrame.addView(trackpadPage)
        contentFrame.addView(devicesPage)
        contentFrame.addView(pairPage)
        root.addView(contentFrame)

        root.addView(hairline())

        // Bottom flat tab bar (01_tabs.png: subtle #1c1c22 active fill, zero outer wrapper, zero underline)
        val tabBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            setPadding(dp(12), dp(8), dp(12), dp(10))
        }
        val names = listOf("Trackpad", "Devices", "Pair")
        tabBtns = names.mapIndexed { idx, label ->
            text(label, 12.5f, false, muted).apply {
                gravity = Gravity.CENTER
                setPadding(dp(16), dp(8), dp(16), dp(8))
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                setOnClickListener { selectTab(idx) }
            }.also { tabBar.addView(it) }
        }
        root.addView(tabBar)

        setContentView(root)
        LinkService.addListener(stateListener)

        // Default to Pair tab if unpaired, else auto-connect & open Trackpad
        if (store.getPairedHost() == null) {
            selectTab(2)
        } else {
            selectTab(0)
            if (!LinkService.uiState.connected) {
                startLinkService(Intent(this, LinkService::class.java).setAction(LinkService.ACTION_CONNECT))
            }
        }
    }

    private fun syncQrScanner() {
        val camBusy = LinkService.uiState.camOn
        if (activeTab == 2 && !camBusy && hasPerm(Manifest.permission.CAMERA)) {
            qrBusyNote.visibility = View.GONE
            qrScanner?.visibility = View.VISIBLE
            qrScanner?.startScanning()
        } else {
            qrScanner?.stopScanning()
            if (activeTab == 2 && camBusy) {
                qrScanner?.visibility = View.GONE
                qrBusyNote.visibility = View.VISIBLE
            } else {
                qrBusyNote.visibility = View.GONE
                qrScanner?.visibility = View.VISIBLE
            }
        }
    }

    override fun onResume() {
        super.onResume()
        syncQrScanner()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus && LinkService.uiState.pcClipPendingApply) {
            LinkService.instance?.applyPendingPcClip()
        }
    }

    override fun onPause() {
        qrScanner?.stopScanning()
        super.onPause()
    }

    override fun onDestroy() {
        LinkService.removeListener(stateListener)
        super.onDestroy()
    }

    private fun selectTab(idx: Int) {
        activeTab = idx
        trackpadPage.visibility = if (idx == 0) View.VISIBLE else View.GONE
        devicesPage.visibility = if (idx == 1) View.VISIBLE else View.GONE
        pairPage.visibility = if (idx == 2) View.VISIBLE else View.GONE
        syncQrScanner()

        tabBtns.forEachIndexed { i, tv ->
            val act = (i == idx)
            tv.setTextColor(if (act) fgBright else muted)
            tv.typeface = if (act) Typeface.create(Typeface.MONOSPACE, Typeface.BOLD) else Typeface.MONOSPACE
            tv.background = if (act) roundedBg(surfaceHover, 6) else null
        }
    }

    /* ---------- Tab 1: Trackpad + Quick Keys ---------- */

    private fun buildTrackpadPage(): LinearLayout {
        val page = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        val keyBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(10), dp(8), dp(10), dp(8))
        }
        fun addKey(lbl: String, onClick: () -> Unit) {
            val b = pill(lbl, false).apply {
                setPadding(dp(10), dp(6), dp(10), dp(6))
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply { marginEnd = dp(6) }
                setOnClickListener { onClick() }
            }
            keyBar.addView(b)
        }
        addKey("Esc") { tapKey(NativeBridge.KEY_ESC) }
        addKey("Super") { tapKey(NativeBridge.KEY_LEFTMETA) }
        addKey("Tab") { tapKey(NativeBridge.KEY_TAB) }
        addKey("Ret") { tapKey(NativeBridge.KEY_ENTER) }
        addKey("Clip→") { LinkService.instance?.sendCurrentClipboard() }

        // Hidden-on-rest inline text input for remote typing
        val kbdEdit = EditText(this).apply {
            hint = "type…"
            setHintTextColor(muted)
            setTextColor(fgBright)
            textSize = 12f
            typeface = Typeface.MONOSPACE
            setBackgroundColor(bg)
            setSingleLine(true)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
                override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {
                    if (s == null) return
                    if (count > before) {
                        val added = s.subSequence(start + before, start + count).toString()
                        LinkService.instance?.sendKeyUtf8(added)
                    } else if (before > count) {
                        tapKey(NativeBridge.KEY_BACKSPACE)
                    }
                }
                override fun afterTextChanged(s: Editable?) {
                    if (s != null && s.length > 16) s.clear()
                }
            })
        }
        keyBar.addView(kbdEdit)
        page.addView(keyBar)

        val pad = TrackpadView(this).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        page.addView(pad)
        return page
    }

    private fun tapKey(code: Int) {
        val svc = LinkService.instance ?: return
        svc.sendKeyEvdev(code, true)
        svc.sendKeyEvdev(code, false)
    }

    /* ---------- Tab 2: Devices (Mic / Camera / AudioRelay / Files) ---------- */

    private fun buildDevicesPage(): ScrollView {
        val sv = ScrollView(this)
        val col = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        swMic = makeSwitch { on -> LinkService.instance?.toggleMic(on) }
        swCam = makeSwitch { on -> LinkService.instance?.toggleCam(on) }
        swRelay = makeSwitch { on -> LinkService.instance?.toggleRelay(on) }
        swTorch = makeSwitch { on -> updateCamCfg { it.copy(torch = on) } }

        col.addView(switchRow("Phone Mic", swMic))
        col.addView(switchRow("Phone Camera", swCam))
        col.addView(switchRow("Audio Relay", swRelay))
        col.addView(hairline())

        lensBack = pill("Back", true) { updateCamCfg { it.copy(lens = 0) } }
        lensFront = pill("Front", false) { updateCamCfg { it.copy(lens = 1, torch = false) } }
        col.addView(presetRow("Lens", listOf(lensBack, lensFront)))

        res720 = pill("720p", true) { updateCamCfg { it.copy(width = 1280, height = 720, bitrateKbps = 3500) } }
        res1080 = pill("1080p", false) { updateCamCfg { it.copy(width = 1920, height = 1080, bitrateKbps = 6000) } }
        col.addView(presetRow("Resolution", listOf(res720, res1080)))

        fps30 = pill("30", true) { updateCamCfg { it.copy(fps = 30) } }
        fps60 = pill("60", false) { updateCamCfg { it.copy(fps = 60) } }
        col.addView(presetRow("Frame rate", listOf(fps30, fps60)))

        torchRowView = switchRow("Torch", swTorch)
        col.addView(torchRowView)
        col.addView(hairline())

        col.addView(actionRow("Send File…", "↑") {
            val pick = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = "*/*"
                putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
            }
            @Suppress("DEPRECATION")
            startActivityForResult(pick, FILE_PICK_REQ)
        })
        col.addView(actionRow("Send Clipboard", "→") {
            LinkService.instance?.sendCurrentClipboard()
        })
        col.addView(hairline())

        statusLine = text("", 11.5f, false, muted).apply {
            setPadding(dp(16), dp(12), dp(16), dp(12))
        }
        col.addView(statusLine)

        sv.addView(col)
        return sv
    }

    private fun updateCamCfg(fn: (CamConfig) -> CamConfig) {
        val next = fn(LinkService.uiState.camCfg)
        val svc = LinkService.instance
        if (svc != null) {
            svc.updateCamConfig(next)
        } else {
            val clean = if (next.lens == 1) next.copy(torch = false) else next
            LinkService.uiState = LinkService.uiState.copy(camCfg = clean)
            renderState(LinkService.uiState)
        }
    }

    /* ---------- Tab 3: QR Scanner & USB Connect ---------- */

    private fun buildPairPage(): LinearLayout {
        val page = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(14), dp(16), dp(14))
        }

        val scanner = QrScannerView(this) { uri ->
            startLinkService(Intent(this, LinkService::class.java).apply {
                action = LinkService.ACTION_PAIR_URI
                putExtra("uri", uri)
            })
            selectTab(1)
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(240)).apply {
                bottomMargin = dp(14)
            }
        }
        qrScanner = scanner
        page.addView(scanner)

        qrBusyNote = text("Phone Camera is active.\nTurn it off in Devices to scan a QR code.", 12f, false, muted).apply {
            gravity = Gravity.CENTER
            background = borderedBg(bg, border, 6)
            setPadding(dp(16), dp(24), dp(16), dp(24))
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(240)).apply {
                bottomMargin = dp(14)
            }
            visibility = View.GONE
        }
        page.addView(qrBusyNote)

        val uriInput = EditText(this).apply {
            hint = "wllink://v1/ip:51820/pub/pin"
            setHintTextColor(muted)
            setTextColor(fgBright)
            textSize = 12f
            typeface = Typeface.MONOSPACE
            setPadding(dp(10), dp(10), dp(10), dp(10))
            background = borderedBg(bg, border, 6)
            setSingleLine(true)
        }
        page.addView(uriInput)

        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(12), 0, dp(12))
        }
        val pairBtn = pill("Pair URI", true).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(8) }
            gravity = Gravity.CENTER
            setPadding(dp(12), dp(10), dp(12), dp(10))
            setOnClickListener {
                val u = uriInput.text.toString().trim()
                if (u.startsWith("wllink://")) {
                    startLinkService(Intent(this@MainActivity, LinkService::class.java).apply {
                        action = LinkService.ACTION_PAIR_URI
                        putExtra("uri", u)
                    })
                    selectTab(1)
                }
            }
        }
        val usbBtn = pill("USB Connect", false).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            gravity = Gravity.CENTER
            setPadding(dp(12), dp(10), dp(12), dp(10))
            setOnClickListener {
                startLinkService(Intent(this@MainActivity, LinkService::class.java).apply {
                    action = LinkService.ACTION_CONNECT
                    putExtra("usb_only", true)
                })
                selectTab(0)
            }
        }
        btnRow.addView(pairBtn)
        btnRow.addView(usbBtn)
        page.addView(btnRow)

        val pm = getSystemService(PowerManager::class.java)
        if (!pm.isIgnoringBatteryOptimizations(packageName)) {
            val batBtn = pill("Disable battery throttling (MIUI)", false).apply {
                gravity = Gravity.CENTER
                setPadding(dp(12), dp(10), dp(12), dp(10))
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply { bottomMargin = dp(8) }
                setOnClickListener {
                    try {
                        val intent = Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS).apply {
                            data = Uri.parse("package:$packageName")
                        }
                        startActivity(intent)
                    } catch (_: Exception) {
                        startActivity(Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS))
                    }
                }
            }
            page.addView(batBtn)
        }

        unpairBtn = text("Forget paired PC", 12f, false, muted).apply {
            gravity = Gravity.CENTER
            setPadding(dp(12), dp(12), dp(12), dp(12))
            setOnClickListener {
                if (!confirmUnpair) {
                    confirmUnpair = true
                    text = "Tap again to forget"
                    setTextColor(warn)
                } else {
                    confirmUnpair = false
                    if (LinkService.instance != null) {
                        stopOrSignalService(LinkService.ACTION_UNPAIR)
                    } else {
                        store.clearPairedHost()
                    }
                    text = "Paired PC cleared"
                    setTextColor(muted)
                }
            }
        }
        page.addView(unpairBtn)
        return page
    }

    private fun renderState(st: LinkUiState) {
        hdrTitle.text = if (st.connected && st.peerName.isNotEmpty()) st.peerName else "wllink"
        hdrMeta.text = when {
            st.connected -> {
                val tr = if (st.transport == "usb") "USB" else "Wi-Fi"
                if (st.rttMs >= 0) "$tr · ${st.rttMs}ms" else tr
            }
            st.connecting -> "…"
            st.reconnecting -> "reconnecting"
            else -> "offline"
        }
        val activeOrRetry = st.connected || st.connecting || st.reconnecting
        hdrBtn.text = if (activeOrRetry) "Disconnect" else "Connect"
        hdrBtn.setTextColor(if (activeOrRetry) muted else fgBright)

        swMic.suppress = true;   swMic.checked = st.micOn;         swMic.suppress = false
        swCam.suppress = true;   swCam.checked = st.camOn;         swCam.suppress = false
        swRelay.suppress = true; swRelay.checked = st.relayOn;     swRelay.suppress = false
        swTorch.suppress = true; swTorch.checked = st.camCfg.torch; swTorch.suppress = false
        swMic.isEnabled = st.connected
        swCam.isEnabled = st.connected
        swRelay.isEnabled = st.connected

        val backLens = (st.camCfg.lens == 0)
        torchRowView.visibility = if (backLens) View.VISIBLE else View.GONE

        stylePill(lensBack, backLens)
        stylePill(lensFront, !backLens)
        stylePill(res720, st.camCfg.width < 1920)
        stylePill(res1080, st.camCfg.width >= 1920)
        stylePill(fps30, st.camCfg.fps < 60)
        stylePill(fps60, st.camCfg.fps >= 60)

        statusLine.text = st.lastStatus
        syncQrScanner()
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == FILE_PICK_REQ && resultCode == Activity.RESULT_OK && data != null) {
            val clip = data.clipData
            if (clip != null) {
                for (i in 0 until clip.itemCount) {
                    LinkService.instance?.sendFileUri(clip.getItemAt(i).uri)
                }
            } else {
                data.data?.let { LinkService.instance?.sendFileUri(it) }
            }
        }
    }

    /* ---------- Minimal Void Rose View Primitives ---------- */

    private fun makeSwitch(onToggle: (Boolean) -> Unit): VoidSwitch =
        VoidSwitch(this, trackOff = border, trackOn = accent, thumbOff = muted, thumbOn = fgBright, onToggle = onToggle)

    private fun switchRow(label: String, sw: VoidSwitch): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(16), dp(13), dp(16), dp(13))
        addView(text(label, 13f, false, fg).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        addView(sw)
        setOnClickListener { sw.performClick() }
    }

    private fun presetRow(label: String, pills: List<TextView>): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(16), dp(10), dp(16), dp(10))
        addView(text(label, 13f, false, fg).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        pills.forEachIndexed { idx, p ->
            p.layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { if (idx > 0) marginStart = dp(6) }
            addView(p)
        }
    }

    private fun actionRow(label: String, glyph: String, onClick: () -> Unit): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(16), dp(14), dp(16), dp(14))
        addView(text(label, 13f, false, fg).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        addView(text(glyph, 14f, false, muted))
        setOnClickListener { onClick() }
    }

    private fun pill(label: String, active: Boolean, onClick: (() -> Unit)? = null): TextView =
        text(label, 12f, active, if (active) fgBright else muted).apply {
            setPadding(dp(12), dp(6), dp(12), dp(6))
            stylePill(this, active)
            if (onClick != null) setOnClickListener { onClick() }
        }

    private fun stylePill(tv: TextView, active: Boolean) {
        tv.setTextColor(if (active) fgBright else muted)
        tv.typeface = if (active) Typeface.create(Typeface.MONOSPACE, Typeface.BOLD) else Typeface.MONOSPACE
        tv.background = if (active) roundedBg(surfaceHover, 6) else null
    }

    private fun text(s: String, sp: Float, bold: Boolean, col: Int): TextView = TextView(this).apply {
        text = s
        textSize = sp
        setTextColor(col)
        typeface = if (bold) Typeface.create(Typeface.MONOSPACE, Typeface.BOLD) else Typeface.MONOSPACE
    }

    private fun hairline(): View = View(this).apply {
        setBackgroundColor(border)
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1)
    }

    private fun roundedBg(fill: Int, radDp: Int): GradientDrawable = GradientDrawable().apply {
        setColor(fill)
        cornerRadius = dp(radDp).toFloat()
    }

    private fun borderedBg(fill: Int, stroke: Int, radDp: Int): GradientDrawable = GradientDrawable().apply {
        setColor(fill)
        setStroke(1, stroke)
        cornerRadius = dp(radDp).toFloat()
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()

    private fun hasPerm(p: String): Boolean =
        ContextCompat.checkSelfPermission(this, p) == PackageManager.PERMISSION_GRANTED

    private fun requestPerms() {
        val want = mutableListOf(Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO)
        if (Build.VERSION.SDK_INT >= 33) want.add(Manifest.permission.POST_NOTIFICATIONS)
        val missing = want.filter { !hasPerm(it) }
        if (missing.isNotEmpty()) ActivityCompat.requestPermissions(this, missing.toTypedArray(), 1)
    }

    private fun startLinkService(i: Intent) {
        ContextCompat.startForegroundService(this, i)
    }

    private fun stopOrSignalService(action: String) {
        if (LinkService.instance != null) {
            try {
                startService(Intent(this, LinkService::class.java).setAction(action))
            } catch (_: Exception) {
                stopService(Intent(this, LinkService::class.java))
            }
        } else if (action == LinkService.ACTION_UNPAIR) {
            store.clearPairedHost()
        }
    }
}
