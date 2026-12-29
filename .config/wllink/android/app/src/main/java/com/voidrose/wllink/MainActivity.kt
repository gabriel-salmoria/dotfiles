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
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import android.provider.Settings
import android.text.InputType
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputConnectionWrapper
import android.view.inputmethod.InputMethodManager
import android.widget.*
import androidx.appcompat.app.AlertDialog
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
    private val wPx = (36f * resources.displayMetrics.density).toInt()
    private val hPx = (19f * resources.displayMetrics.density).toInt()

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

/* Flat Void Rose volume slider — exact visual twin of desktop audiopick.c */
private class VoidSlider(
    context: Context,
    private val onLiveChange: (Int) -> Unit,
    private val onCommit: (Int) -> Unit,
    private val onDragStateChange: ((Boolean) -> Unit)? = null
) : View(context) {
    var valuePct: Int = 50
        set(v) {
            val c = v.coerceIn(0, 100)
            if (field != c) {
                field = c
                invalidate()
            }
        }
    var muted: Boolean = false
        set(v) {
            if (field != v) {
                field = v
                invalidate()
            }
        }
    var dragging: Boolean = false
        private set

    private val trackPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFF27272A.toInt() }
    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val thumbPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val rect = RectF()
    private val d = resources.displayMetrics.density
    private val hPx = (28f * d).toInt()
    private var lastEmitMs = 0L

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec)
        setMeasuredDimension(w, hPx)
    }

    override fun onDraw(canvas: Canvas) {
        val w = width.toFloat()
        val cy = height * 0.5f
        val pad = 7f * d
        val trackH = 4f * d
        val r = trackH * 0.5f
        val left = pad
        val right = (w - pad).coerceAtLeast(left + 1f)
        val frac = (valuePct / 100f).coerceIn(0f, 1f)
        val cx = left + (right - left) * frac

        rect.set(left, cy - r, right, cy + r)
        canvas.drawRoundRect(rect, r, r, trackPaint)

        fillPaint.color = if (muted) 0xFF52525B.toInt() else 0xFFF472B6.toInt()
        rect.set(left, cy - r, cx.coerceAtLeast(left), cy + r)
        canvas.drawRoundRect(rect, r, r, fillPaint)

        thumbPaint.color = if (muted) 0xFF71717A.toInt() else 0xFFFAFAFA.toInt()
        canvas.drawCircle(cx, cy, (if (dragging) 6.5f else 5.0f) * d, thumbPaint)
    }

    private fun pctForX(x: Float): Int {
        val pad = 7f * d
        val span = (width - pad * 2f).coerceAtLeast(1f)
        return (((x - pad) / span) * 100f).toInt().coerceIn(0, 100)
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (!isEnabled) return false
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                parent?.requestDisallowInterceptTouchEvent(true)
                dragging = true
                onDragStateChange?.invoke(true)
                valuePct = pctForX(ev.x)
                lastEmitMs = SystemClock.elapsedRealtime()
                onLiveChange(valuePct)
                invalidate()
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                val p = pctForX(ev.x)
                if (p != valuePct) {
                    valuePct = p
                    val now = SystemClock.elapsedRealtime()
                    if (now - lastEmitMs >= 50L) {
                        lastEmitMs = now
                        onLiveChange(p)
                    }
                    invalidate()
                }
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                dragging = false
                valuePct = pctForX(ev.x)
                onCommit(valuePct)
                onDragStateChange?.invoke(false)
                parent?.requestDisallowInterceptTouchEvent(false)
                invalidate()
                return true
            }
        }
        return super.onTouchEvent(ev)
    }
}

/* Monochrome 2dp hairline timeline seekbar — exact visual twin of desktop audiopick.c */
private class VoidSeekBar(
    context: Context,
    private val onCommitSeek: (Long) -> Unit
) : View(context) {
    var posMs: Long = 0L
        set(v) {
            val c = v.coerceAtLeast(0L).let { if (durMs > 0L) it.coerceAtMost(durMs) else it }
            if (field != c) {
                field = c
                invalidate()
            }
        }
    var durMs: Long = 0L
        set(v) {
            val c = v.coerceAtLeast(0L)
            if (field != c) {
                field = c
                invalidate()
            }
        }
    var playing: Boolean = false
        set(v) {
            if (field != v) {
                field = v
                invalidate()
            }
        }
    var canSeek: Boolean = true
    var dragging: Boolean = false
        private set

    private val d = resources.displayMetrics.density
    private val textPx = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, 9.5f, resources.displayMetrics)
    private val hPx = (26f * d).toInt()
    private val trackPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFF27272A.toInt() }
    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val dotPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFFAFAFA.toInt() }
    private val curTxtPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.MONOSPACE
        textSize = textPx
        textAlign = Paint.Align.LEFT
    }
    private val totTxtPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.MONOSPACE
        textSize = textPx
        textAlign = Paint.Align.RIGHT
        color = 0xFF71717A.toInt()
    }
    private val rect = RectF()

    private fun fmtTime(ms: Long): String {
        val sec = (ms / 1000L).coerceAtLeast(0L)
        val h = sec / 3600L
        val m = (sec % 3600L) / 60L
        val s = sec % 60L
        return if (h > 0L) String.format("%d:%02d:%02d", h, m, s)
        else String.format("%02d:%02d", m, s)
    }

    private fun trackLeft(): Float = (if (durMs >= 3_600_000L) 50f else 40f) * d
    private fun trackRight(): Float = (width.toFloat() - trackLeft()).coerceAtLeast(trackLeft() + 1f)

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec)
        setMeasuredDimension(w, hPx)
    }

    override fun onDraw(canvas: Canvas) {
        val w = width.toFloat()
        val cy = height * 0.5f
        val fm = curTxtPaint.fontMetrics
        val baseline = cy - (fm.ascent + fm.descent) * 0.5f

        curTxtPaint.color = if (playing || dragging) 0xFFA1A1AA.toInt() else 0xFF71717A.toInt()
        canvas.drawText(fmtTime(posMs), 0f, baseline, curTxtPaint)
        canvas.drawText(fmtTime(durMs), w, baseline, totTxtPaint)

        val left = trackLeft()
        val right = trackRight()
        val th = (if (dragging && canSeek) 3f else 2f) * d
        val r = th * 0.5f
        val frac = if (durMs > 0L) (posMs.toFloat() / durMs.toFloat()).coerceIn(0f, 1f) else 0f
        val fx = left + (right - left) * frac

        rect.set(left, cy - r, right, cy + r)
        canvas.drawRoundRect(rect, r, r, trackPaint)

        if (fx - left > 0.5f) {
            fillPaint.color = if (playing || dragging) 0xFFD4D4D8.toInt() else 0xFF52525B.toInt()
            rect.set(left, cy - r, fx, cy + r)
            canvas.drawRoundRect(rect, r, r, fillPaint)
        }
        if (dragging && canSeek) {
            canvas.drawCircle(fx, cy, 4f * d, dotPaint)
        }
    }

    private fun msForX(x: Float): Long {
        val left = trackLeft()
        val span = (trackRight() - left).coerceAtLeast(1f)
        val f = ((x - left) / span).coerceIn(0f, 1f)
        return (f * durMs.toDouble()).toLong().coerceIn(0L, durMs)
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (!isEnabled || !canSeek || durMs <= 0L) return false
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                parent?.requestDisallowInterceptTouchEvent(true)
                dragging = true
                posMs = msForX(ev.x)
                invalidate()
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                posMs = msForX(ev.x)
                invalidate()
                return true
            }
            MotionEvent.ACTION_UP -> {
                dragging = false
                posMs = msForX(ev.x)
                onCommitSeek(posMs)
                parent?.requestDisallowInterceptTouchEvent(false)
                invalidate()
                return true
            }
            MotionEvent.ACTION_CANCEL -> {
                dragging = false
                parent?.requestDisallowInterceptTouchEvent(false)
                invalidate()
                return true
            }
        }
        return super.onTouchEvent(ev)
    }
}

/* Real IME InputConnection bridge: handles Backspace on empty field, Enter, Gboard swipe-typing, and accents */
private class RemoteKeyboardInput(
    context: Context,
    private val onSendText: (String) -> Boolean, // returns true if sticky modifiers fired (reset composing)
    private val onSendKey: (Int) -> Unit
) : EditText(context) {
    private var lastComposing = ""

    init {
        isSingleLine = true
        inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES
        imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_ACTION_NONE
        background = null
        isCursorVisible = false
    }

    fun resetComposing() {
        lastComposing = ""
        text?.clear()
    }

    private fun applyDiff(next: String, commit: Boolean) {
        var common = 0
        val lim = minOf(lastComposing.length, next.length)
        while (common < lim && lastComposing[common] == next[common]) common++
        val dels = lastComposing.length - common
        for (i in 0 until dels) onSendKey(NativeBridge.KEY_BACKSPACE)
        val tail = next.substring(common)
        var consumedMod = false
        if (tail.isNotEmpty()) consumedMod = onSendText(tail)
        if (commit || consumedMod) {
            lastComposing = ""
            text?.clear()
        } else {
            lastComposing = next
        }
    }

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        val base = super.onCreateInputConnection(outAttrs)
        outAttrs.imeOptions = outAttrs.imeOptions or EditorInfo.IME_FLAG_NO_EXTRACT_UI
        return object : InputConnectionWrapper(base, true) {
            override fun setComposingText(txt: CharSequence?, newCursorPosition: Int): Boolean {
                val s = txt?.toString() ?: ""
                applyDiff(s, commit = false)
                return super.setComposingText(if (lastComposing.isEmpty()) "" else s, newCursorPosition)
            }

            override fun commitText(txt: CharSequence?, newCursorPosition: Int): Boolean {
                val s = txt?.toString() ?: ""
                if (s == "\n") {
                    lastComposing = ""
                    text?.clear()
                    super.finishComposingText()
                    onSendKey(NativeBridge.KEY_ENTER)
                    return true
                }
                applyDiff(s, commit = true)
                super.finishComposingText()
                return true
            }

            override fun finishComposingText(): Boolean {
                lastComposing = ""
                text?.clear()
                return super.finishComposingText()
            }

            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                val n = beforeLength.coerceAtLeast(1)
                for (i in 0 until n) onSendKey(NativeBridge.KEY_BACKSPACE)
                if (lastComposing.isNotEmpty()) {
                    lastComposing = if (n >= lastComposing.length) "" else lastComposing.dropLast(n)
                }
                text?.clear()
                return true
            }

            override fun deleteSurroundingTextInCodePoints(beforeLength: Int, afterLength: Int): Boolean {
                return deleteSurroundingText(beforeLength, afterLength)
            }

            override fun performEditorAction(editorAction: Int): Boolean {
                lastComposing = ""
                text?.clear()
                onSendKey(NativeBridge.KEY_ENTER)
                return true
            }

            override fun sendKeyEvent(event: KeyEvent): Boolean {
                if (event.action == KeyEvent.ACTION_DOWN) {
                    val mapped = when (event.keyCode) {
                        KeyEvent.KEYCODE_DEL -> NativeBridge.KEY_BACKSPACE
                        KeyEvent.KEYCODE_FORWARD_DEL -> NativeBridge.KEY_DELETE
                        KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> NativeBridge.KEY_ENTER
                        KeyEvent.KEYCODE_TAB -> NativeBridge.KEY_TAB
                        KeyEvent.KEYCODE_ESCAPE -> NativeBridge.KEY_ESC
                        KeyEvent.KEYCODE_DPAD_LEFT -> NativeBridge.KEY_LEFT
                        KeyEvent.KEYCODE_DPAD_RIGHT -> NativeBridge.KEY_RIGHT
                        KeyEvent.KEYCODE_DPAD_UP -> NativeBridge.KEY_UP
                        KeyEvent.KEYCODE_DPAD_DOWN -> NativeBridge.KEY_DOWN
                        else -> 0
                    }
                    if (mapped != 0) {
                        if (mapped == NativeBridge.KEY_BACKSPACE && lastComposing.isNotEmpty()) {
                            lastComposing = lastComposing.dropLast(1)
                        } else if (mapped == NativeBridge.KEY_ENTER) {
                            lastComposing = ""
                        }
                        text?.clear()
                        onSendKey(mapped)
                        return true
                    }
                    val ch = event.unicodeChar
                    if (ch > 0) {
                        val s = String(Character.toChars(ch))
                        lastComposing = ""
                        text?.clear()
                        onSendText(s)
                        return true
                    }
                }
                return super.sendKeyEvent(event)
            }
        }
    }
}

class MainActivity : AppCompatActivity() {

    private val bg = 0xFF09090B.toInt()
    private val surfaceCard = 0xFF141418.toInt()
    private val surfaceHover = 0xFF1C1C22.toInt()
    private val border = 0xFF27272A.toInt()
    private val borderActive = 0xFF3F3F46.toInt()
    private val fg = 0xFFE4E4E7.toInt()
    private val fgBright = 0xFFFAFAFA.toInt()
    private val muted = 0xFF71717A.toInt()
    private val accent = 0xFFF472B6.toInt()
    private val accentTint = 0x26F472B6
    private val warn = 0xFFFDE68A.toInt()

    private lateinit var store: LinkStore
    private lateinit var hdrTitle: TextView
    private lateinit var hdrMeta: TextView
    private lateinit var hdrBtn: TextView
    private lateinit var contentFrame: FrameLayout
    private lateinit var tabHairline: View
    private lateinit var tabBar: LinearLayout
    private lateinit var tabBtns: List<TextView>

    private lateinit var mediaPage: ScrollView
    private lateinit var trackpadPage: LinearLayout
    private lateinit var devicesPage: ScrollView
    private lateinit var pairPage: LinearLayout
    private var qrScanner: QrScannerView? = null
    private lateinit var qrBusyNote: TextView

    /* Media tab (v4 audiopick twin: Output -> Apps (Quiet Sandwich + Invariant NowPlaying) -> Input) */
    private lateinit var mediaOfflineNote: TextView
    private lateinit var mediaBody: LinearLayout
    private lateinit var masterPctLabel: TextView
    private lateinit var masterMuteBtn: ImageView
    private lateinit var masterSlider: VoidSlider
    private lateinit var sinksContainer: LinearLayout
    private lateinit var appsContainer: LinearLayout
    private lateinit var inputPctLabel: TextView
    private lateinit var inputMuteBtn: ImageView
    private lateinit var inputSlider: VoidSlider
    private lateinit var sourcesContainer: LinearLayout
    private val appSliders = ArrayList<VoidSlider>()
    private data class SeekTracker(
        val bar: VoidSeekBar,
        var basePosMs: Long,
        val durMs: Long,
        var baseMonoMs: Long,
        val playing: Boolean
    )
    private val seekTrackers = ArrayList<SeekTracker>()
    private val seekTickHandler = Handler(Looper.getMainLooper())
    private val seekTickRunnable = object : Runnable {
        override fun run() {
            if (!activityResumed || activeTab != 0) return
            val now = SystemClock.elapsedRealtime()
            var anyPlaying = false
            for (t in seekTrackers) {
                if (t.playing && t.durMs > 0L) {
                    anyPlaying = true
                    if (!t.bar.dragging) {
                        val next = (t.basePosMs + (now - t.baseMonoMs)).coerceIn(0L, t.durMs)
                        t.bar.posMs = next
                    }
                }
            }
            if (anyPlaying) seekTickHandler.postDelayed(this, 1000L)
        }
    }
    private var renderedMedia: MediaState? = null

    /* Trackpad sticky modifiers, shortcuts shelf & bottom keyboard bar */
    private val armedMods = LinkedHashSet<Int>()
    private val modViews = HashMap<Int, TextView>()
    private lateinit var shortcutsShelf: LinearLayout
    private lateinit var shortcutsGrid: LinearLayout
    private lateinit var shortcutsBtn: ImageView
    private lateinit var kbdPill: LinearLayout
    private lateinit var kbdIcon: ImageView
    private lateinit var kbdInput: RemoteKeyboardInput
    private lateinit var kbdRightBtn: ImageView
    private var shortcutsOpen = false
    private var imeVisible = false
    private var renderedShortcuts: List<ShortcutItem> = emptyList()

    private lateinit var swMic: VoidSwitch
    private lateinit var swCam: VoidSwitch
    private lateinit var swRelay: VoidSwitch
    private lateinit var lblMic: TextView
    private lateinit var lblCam: TextView
    private lateinit var lblRelay: TextView
    private lateinit var torchBtn: ImageView
    private lateinit var statusLine: TextView
    private lateinit var lensBack: TextView
    private lateinit var lensFront: TextView
    private lateinit var res720: TextView
    private lateinit var res1080: TextView
    private lateinit var fps30: TextView
    private lateinit var fps60: TextView
    private lateinit var unpairBtn: TextView

    private var activeTab = 1
    private var activityResumed = false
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
            val ime = insets.getInsets(WindowInsetsCompat.Type.ime())
            val imeOpen = insets.isVisible(WindowInsetsCompat.Type.ime())
            v.setPadding(bars.left, bars.top, bars.right, maxOf(bars.bottom, ime.bottom))
            syncImeChrome(imeOpen)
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
        mediaPage = buildMediaPage()
        trackpadPage = buildTrackpadPage()
        devicesPage = buildDevicesPage()
        pairPage = buildPairPage()
        contentFrame.addView(mediaPage)
        contentFrame.addView(trackpadPage)
        contentFrame.addView(devicesPage)
        contentFrame.addView(pairPage)
        root.addView(contentFrame)

        tabHairline = hairline()
        root.addView(tabHairline)

        // Bottom flat tab bar (01_tabs.png: subtle #1c1c22 active fill, zero outer wrapper, zero underline)
        tabBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            setPadding(dp(8), dp(8), dp(8), dp(10))
        }
        val names = listOf("Media", "Trackpad", "Devices", "Pair")
        tabBtns = names.mapIndexed { idx, label ->
            text(label, 12f, false, muted).apply {
                gravity = Gravity.CENTER
                maxLines = 1
                setPadding(dp(8), dp(8), dp(8), dp(8))
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                setOnClickListener { selectTab(idx) }
            }.also { tabBar.addView(it) }
        }
        root.addView(tabBar)

        setContentView(root)
        LinkService.addListener(stateListener)

        // Default to Pair tab if unpaired, else auto-connect & open Trackpad
        if (store.getPairedHost() == null) {
            selectTab(3)
        } else {
            selectTab(1)
            if (!LinkService.uiState.connected) {
                startLinkService(Intent(this, LinkService::class.java).setAction(LinkService.ACTION_CONNECT))
            }
        }
    }

    private fun syncQrScanner() {
        val camBusy = LinkService.uiState.camStreaming
        if (activeTab == 3 && !camBusy && hasPerm(Manifest.permission.CAMERA)) {
            qrBusyNote.visibility = View.GONE
            qrScanner?.visibility = View.VISIBLE
            qrScanner?.startScanning()
        } else {
            qrScanner?.stopScanning()
            if (activeTab == 3 && camBusy) {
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
        activityResumed = true
        syncQrScanner()
        LinkService.instance?.setTrackpadActive(activeTab == 1)
        LinkService.instance?.setMediaWatch(activeTab == 0)
        syncSeekTicker()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus && LinkService.uiState.pcClipPendingApply) {
            LinkService.instance?.applyPendingPcClip()
        }
    }

    override fun onPause() {
        activityResumed = false
        seekTickHandler.removeCallbacks(seekTickRunnable)
        LinkService.instance?.setTrackpadActive(false)
        LinkService.instance?.setMediaWatch(false)
        qrScanner?.stopScanning()
        super.onPause()
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (activeTab == 0 && LinkService.uiState.connected && LinkService.uiState.media.loaded) {
            if (keyCode == KeyEvent.KEYCODE_VOLUME_UP || keyCode == KeyEvent.KEYCODE_VOLUME_DOWN) {
                val delta = if (keyCode == KeyEvent.KEYCODE_VOLUME_UP) 5 else -5
                val next = (masterSlider.valuePct + delta).coerceIn(0, 100)
                masterSlider.valuePct = next
                masterPctLabel.text = "$next%"
                LinkService.instance?.setMasterVolume(next)
                return true
            }
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onDestroy() {
        seekTickHandler.removeCallbacks(seekTickRunnable)
        LinkService.removeListener(stateListener)
        super.onDestroy()
    }

    private fun syncSeekTicker() {
        seekTickHandler.removeCallbacks(seekTickRunnable)
        if (activityResumed && activeTab == 0 && seekTrackers.any { it.playing && it.durMs > 0L }) {
            seekTickHandler.postDelayed(seekTickRunnable, 1000L)
        }
    }

    private fun selectTab(idx: Int) {
        if (idx != 1 && imeVisible) hideSoftKeyboard()
        activeTab = idx
        mediaPage.visibility = if (idx == 0) View.VISIBLE else View.GONE
        trackpadPage.visibility = if (idx == 1) View.VISIBLE else View.GONE
        devicesPage.visibility = if (idx == 2) View.VISIBLE else View.GONE
        pairPage.visibility = if (idx == 3) View.VISIBLE else View.GONE
        syncQrScanner()
        syncImeChrome(imeVisible)
        LinkService.instance?.setTrackpadActive(activityResumed && idx == 1)
        LinkService.instance?.setMediaWatch(activityResumed && idx == 0)
        syncSeekTicker()

        tabBtns.forEachIndexed { i, tv ->
            val act = (i == idx)
            tv.setTextColor(if (act) fgBright else muted)
            tv.typeface = if (act) Typeface.create(Typeface.MONOSPACE, Typeface.BOLD) else Typeface.MONOSPACE
            tv.background = if (act) roundedBg(surfaceHover, 6) else null
        }
    }

    /* ---------- Tab 0: Media (v4 audiopick twin — Output -> Apps -> Input) ---------- */

    private fun buildMediaPage(): ScrollView {
        val sv = ScrollView(this)
        val wrap = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        mediaOfflineNote = text("Connect to control audio & media", 12.5f, false, muted).apply {
            gravity = Gravity.CENTER
            setPadding(dp(20), dp(48), dp(20), dp(48))
        }
        wrap.addView(mediaOfflineNote)

        mediaBody = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            visibility = View.GONE
        }

        // ---- Output section ----
        val outHdr = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(18), dp(16), dp(12), dp(4))
        }
        outHdr.addView(text("Output", 11.5f, true, 0xFFA1A1AA.toInt()).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        masterPctLabel = text("50%", 11.5f, false, fg).apply {
            setPadding(0, 0, dp(6), 0)
        }
        outHdr.addView(masterPctLabel)
        masterMuteBtn = ImageView(this).apply {
            setImageResource(R.drawable.ic_vol_on)
            scaleType = ImageView.ScaleType.CENTER_INSIDE
            setPadding(dp(7), dp(7), dp(7), dp(7))
            setColorFilter(fg)
            layoutParams = LinearLayout.LayoutParams(dp(34), dp(34))
            setOnClickListener {
                performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                val next = !masterSlider.muted
                masterSlider.muted = next
                setImageResource(if (next) R.drawable.ic_vol_off else R.drawable.ic_vol_on)
                setColorFilter(if (next) muted else fg)
                LinkService.instance?.setMasterMute(next)
            }
        }
        outHdr.addView(masterMuteBtn)
        mediaBody.addView(outHdr)

        masterSlider = VoidSlider(
            this,
            onLiveChange = { pct ->
                if (pct > 0 && masterSlider.muted) {
                    masterSlider.muted = false
                    masterPctLabel.setTextColor(fg)
                    masterMuteBtn.setImageResource(R.drawable.ic_vol_on)
                    masterMuteBtn.setColorFilter(fg)
                }
                masterPctLabel.text = "$pct%"
                LinkService.instance?.setMasterVolume(pct)
            },
            onCommit = { pct ->
                masterPctLabel.text = "$pct%"
                LinkService.instance?.setMasterVolume(pct)
            }
        ).apply {
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                setMargins(dp(11), 0, dp(11), dp(8))
            }
        }
        mediaBody.addView(masterSlider)

        sinksContainer = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), 0, dp(12), dp(14))
        }
        mediaBody.addView(sinksContainer)
        mediaBody.addView(hairline())

        // ---- Apps & MPRIS Playback section ----
        mediaBody.addView(text("Apps", 11.5f, true, 0xFFA1A1AA.toInt()).apply {
            setPadding(dp(18), dp(16), dp(18), dp(4))
        })
        appsContainer = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
        }
        mediaBody.addView(appsContainer)
        mediaBody.addView(hairline())

        // ---- Input (Microphone) section ----
        val inHdr = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(18), dp(16), dp(12), dp(4))
        }
        inHdr.addView(text("Input", 11.5f, true, 0xFFA1A1AA.toInt()).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        inputPctLabel = text("100%", 11.5f, false, fg).apply {
            setPadding(0, 0, dp(6), 0)
        }
        inHdr.addView(inputPctLabel)
        inputMuteBtn = ImageView(this).apply {
            setImageResource(R.drawable.ic_mic_on)
            scaleType = ImageView.ScaleType.CENTER_INSIDE
            setPadding(dp(7), dp(7), dp(7), dp(7))
            setColorFilter(fg)
            layoutParams = LinearLayout.LayoutParams(dp(34), dp(34))
            setOnClickListener {
                performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                val next = !inputSlider.muted
                inputSlider.muted = next
                setImageResource(if (next) R.drawable.ic_mic_off else R.drawable.ic_mic_on)
                setColorFilter(if (next) muted else fg)
                LinkService.instance?.setInputMute(next)
            }
        }
        inHdr.addView(inputMuteBtn)
        mediaBody.addView(inHdr)

        inputSlider = VoidSlider(
            this,
            onLiveChange = { pct ->
                if (pct > 0 && inputSlider.muted) {
                    inputSlider.muted = false
                    inputPctLabel.setTextColor(fg)
                    inputMuteBtn.setImageResource(R.drawable.ic_mic_on)
                    inputMuteBtn.setColorFilter(fg)
                }
                inputPctLabel.text = "$pct%"
                LinkService.instance?.setInputVolume(pct)
            },
            onCommit = { pct ->
                inputPctLabel.text = "$pct%"
                LinkService.instance?.setInputVolume(pct)
            }
        ).apply {
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                setMargins(dp(11), 0, dp(11), dp(8))
            }
        }
        mediaBody.addView(inputSlider)

        sourcesContainer = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), 0, dp(12), dp(18))
        }
        mediaBody.addView(sourcesContainer)

        wrap.addView(mediaBody)
        sv.addView(wrap)
        return sv
    }

    private fun insetHairline(): View = View(this).apply {
        setBackgroundColor(surfaceHover)
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1).apply {
            setMargins(dp(18), 0, dp(18), 0)
        }
    }

    private fun showAppRoutePicker(appIdx: Int, app: MediaAppInfo, sinks: List<MediaSinkInfo>) {
        val curDef = sinks.firstOrNull { it.isDefault }?.name
        val labels = ArrayList<String>(sinks.size + 1)
        labels.add(if (curDef != null) "Default ($curDef)" else "Default")
        for (s in sinks) labels.add(s.name)
        val checked = if (!app.pinned || app.sinkIdx < 0 || app.sinkIdx >= sinks.size) 0 else (app.sinkIdx + 1)
        AlertDialog.Builder(this)
            .setTitle("${app.name} output")
            .setSingleChoiceItems(labels.toTypedArray(), checked) { dlg, which ->
                val targetIdx = if (which == 0) -1 else (which - 1)
                LinkService.instance?.setAppRoute(appIdx, targetIdx)
                dlg.dismiss()
            }
            .show()
    }

    private fun buildDeviceRows(
        container: LinearLayout,
        items: List<MediaSinkInfo>,
        emptyText: String,
        onSelect: (Int) -> Unit
    ) {
        container.removeAllViews()
        if (items.isEmpty()) {
            container.addView(text(emptyText, 12f, false, muted).apply {
                setPadding(dp(12), dp(8), dp(12), dp(8))
            })
            return
        }
        items.forEachIndexed { idx, dev ->
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(12), dp(10), dp(12), dp(10))
                background = if (dev.isDefault) roundedBg(surfaceHover, 6) else null
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply { bottomMargin = dp(2) }
                setOnClickListener {
                    performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                    onSelect(idx)
                }
            }
            /* Monochrome #fafafa dot ONLY on active device (02_rows_and_defaults.png) */
            val dot = View(this).apply {
                background = GradientDrawable().apply {
                    shape = GradientDrawable.OVAL
                    setColor(fgBright)
                }
                visibility = if (dev.isDefault) View.VISIBLE else View.INVISIBLE
                layoutParams = LinearLayout.LayoutParams(dp(6), dp(6)).apply { marginEnd = dp(10) }
            }
            val lbl = text(dev.name, 12.5f, dev.isDefault, if (dev.isDefault) fgBright else fg).apply {
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            val pct = text("${dev.volPct}%", 11f, false, muted)
            row.addView(dot)
            row.addView(lbl)
            row.addView(pct)
            container.addView(row)
        }
    }

    private fun renderMedia(st: LinkUiState) {
        if (!::mediaBody.isInitialized) return
        if (!st.connected) {
            mediaOfflineNote.text = "Connect to control audio & media"
            mediaOfflineNote.visibility = View.VISIBLE
            mediaBody.visibility = View.GONE
            seekTrackers.clear()
            syncSeekTicker()
            renderedMedia = null
            return
        }
        val m = st.media
        if (!m.loaded) {
            mediaOfflineNote.text = "Loading audio…"
            mediaOfflineNote.visibility = View.VISIBLE
            mediaBody.visibility = View.GONE
            return
        }
        mediaOfflineNote.visibility = View.GONE
        mediaBody.visibility = View.VISIBLE

        if (!masterSlider.dragging) {
            masterSlider.valuePct = m.masterVolPct.coerceIn(0, 100)
            masterSlider.muted = m.masterMuted
            masterPctLabel.text = if (m.masterMuted) "muted" else "${m.masterVolPct}%"
            masterPctLabel.setTextColor(if (m.masterMuted) muted else fg)
            masterMuteBtn.setImageResource(if (m.masterMuted) R.drawable.ic_vol_off else R.drawable.ic_vol_on)
            masterMuteBtn.setColorFilter(if (m.masterMuted) muted else fg)
        }

        if (!inputSlider.dragging) {
            inputSlider.valuePct = m.srcVolPct.coerceIn(0, 100)
            inputSlider.muted = m.srcMuted
            inputPctLabel.text = if (m.srcMuted) "muted" else "${m.srcVolPct}%"
            inputPctLabel.setTextColor(if (m.srcMuted) muted else fg)
            inputMuteBtn.setImageResource(if (m.srcMuted) R.drawable.ic_mic_off else R.drawable.ic_mic_on)
            inputMuteBtn.setColorFilter(if (m.srcMuted) muted else fg)
        }

        // Never tear down app rows while user is dragging any volume or timeline slider
        if (appSliders.any { it.dragging } || seekTrackers.any { it.bar.dragging }) return
        if (renderedMedia != null && m.copy(snapshotMonoMs = 0L) == renderedMedia!!.copy(snapshotMonoMs = 0L)) return
        renderedMedia = m

        buildDeviceRows(sinksContainer, m.sinks, "No output devices") { idx ->
            LinkService.instance?.selectOutputSink(idx)
        }
        buildDeviceRows(sourcesContainer, m.sources, "No input devices") { idx ->
            LinkService.instance?.selectInputSource(idx)
        }

        // Rebuild Apps + Invariant NowPlaying blocks (Design 1 Quiet Sandwich)
        appsContainer.removeAllViews()
        appSliders.clear()
        seekTrackers.clear()
        if (m.apps.isEmpty()) {
            appsContainer.addView(text("No active audio apps", 12f, false, muted).apply {
                setPadding(dp(18), dp(14), dp(18), dp(18))
            })
            syncSeekTicker()
            return
        }

        val defSinkName = m.sinks.firstOrNull { it.isDefault }?.name ?: m.sinks.firstOrNull()?.name ?: "Default"
        val monoNow = SystemClock.elapsedRealtime()

        m.apps.forEachIndexed { idx, app ->
            if (idx > 0) appsContainer.addView(insetHairline())
            val block = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(dp(18), dp(14), dp(18), if (app.hasMpris && app.durMs > 0L) dp(10) else dp(14))
            }

            // Row 1: 3 calm aligned groups — [App Name] · [󰕾 slider] · [Route ⌄ | live % on drag]
            val top = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            top.addView(text(app.name, 12f, true, if (app.muted) muted else fgBright).apply {
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
                layoutParams = LinearLayout.LayoutParams(dp(74), ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    marginEnd = dp(10)
                }
            })

            val muBtn = ImageView(this).apply {
                setImageResource(if (app.muted) R.drawable.ic_vol_off else R.drawable.ic_vol_on)
                scaleType = ImageView.ScaleType.CENTER_INSIDE
                setPadding(dp(4), dp(4), dp(4), dp(4))
                setColorFilter(if (app.muted) muted else fg)
                layoutParams = LinearLayout.LayoutParams(dp(26), dp(26))
                setOnClickListener {
                    performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                    LinkService.instance?.setAppMute(idx, !app.muted)
                }
            }
            top.addView(muBtn)

            // Right anchor: quiet resolved Sink Name + chevron at rest; swaps to bold live % while dragging
            val rightAnchor = FrameLayout(this).apply {
                layoutParams = LinearLayout.LayoutParams(dp(102), ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    marginStart = dp(12)
                }
            }
            val resolvedSink = m.sinks.getOrNull(app.sinkIdx)?.name ?: defSinkName
            val routeRow = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.END or Gravity.CENTER_VERTICAL
                setPadding(dp(4), dp(4), 0, dp(4))
                layoutParams = FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.END or Gravity.CENTER_VERTICAL
                )
                if (m.sinks.isNotEmpty()) {
                    setOnClickListener {
                        performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                        showAppRoutePicker(idx, app, m.sinks)
                    }
                }
            }
            routeRow.addView(text(resolvedSink, 10.5f, false, if (app.pinned) fg else muted).apply {
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
                gravity = Gravity.END
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            })
            routeRow.addView(ImageView(this).apply {
                setImageResource(R.drawable.ic_chevron_down)
                scaleType = ImageView.ScaleType.CENTER_INSIDE
                setColorFilter(muted)
                layoutParams = LinearLayout.LayoutParams(dp(13), dp(13)).apply { marginStart = dp(2) }
            })
            val dragPctTv = text(if (app.muted) "muted" else "${app.volPct}%", 11f, !app.muted, if (app.muted) muted else fgBright).apply {
                gravity = Gravity.END
                visibility = View.GONE
                layoutParams = FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.END or Gravity.CENTER_VERTICAL
                )
            }
            rightAnchor.addView(routeRow)
            rightAnchor.addView(dragPctTv)

            // Always show per-app Volume slider (playing OR paused!)
            lateinit var sl: VoidSlider
            sl = VoidSlider(
                this,
                onLiveChange = { pct ->
                    if (pct > 0 && sl.muted) {
                        sl.muted = false
                        muBtn.setImageResource(R.drawable.ic_vol_on)
                        muBtn.setColorFilter(fg)
                    }
                    dragPctTv.text = "$pct%"
                    dragPctTv.setTextColor(fgBright)
                    LinkService.instance?.setAppVolume(idx, pct)
                },
                onCommit = { pct ->
                    dragPctTv.text = "$pct%"
                    LinkService.instance?.setAppVolume(idx, pct)
                },
                onDragStateChange = { isDragging ->
                    routeRow.visibility = if (isDragging) View.INVISIBLE else View.VISIBLE
                    dragPctTv.visibility = if (isDragging) View.VISIBLE else View.GONE
                }
            ).apply {
                valuePct = app.volPct.coerceIn(0, 100)
                muted = app.muted
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            appSliders.add(sl)
            top.addView(sl)
            top.addView(rightAnchor)
            block.addView(top)

            // Rows 2-3: Invariant 2-row NowPlaying atom (Title + ⏮ ⏯ ⏭ over monochrome 2dp hairline Timeline)
            if (app.hasMpris) {
                val mRow = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    gravity = Gravity.CENTER_VERTICAL
                    setPadding(0, dp(10), 0, 0)
                }
                if (app.isPlaying) {
                    mRow.addView(View(this).apply {
                        background = GradientDrawable().apply {
                            shape = GradientDrawable.OVAL
                            setColor(accent)
                        }
                        layoutParams = LinearLayout.LayoutParams(dp(5), dp(5)).apply { marginEnd = dp(7) }
                    })
                }
                val meta = when {
                    app.title.isNotEmpty() && app.artist.isNotEmpty() -> "${app.title} — ${app.artist}"
                    app.title.isNotEmpty() -> app.title
                    else -> if (app.isPlaying) "Playing" else "Paused"
                }
                mRow.addView(text(meta, 11.5f, false, if (app.isPlaying) fg else muted).apply {
                    maxLines = 1
                    ellipsize = TextUtils.TruncateAt.END
                    layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                        marginEnd = dp(10)
                    }
                })
                fun mediaBtn(iconRes: Int, tint: Int, enabled: Boolean, cmd: Int): ImageView = ImageView(this).apply {
                    setImageResource(iconRes)
                    scaleType = ImageView.ScaleType.CENTER_INSIDE
                    setPadding(dp(7), dp(7), dp(7), dp(7))
                    setColorFilter(if (enabled) tint else borderActive)
                    isEnabled = enabled
                    isClickable = enabled
                    layoutParams = LinearLayout.LayoutParams(dp(34), dp(34))
                    if (enabled) {
                        setOnClickListener {
                            performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                            LinkService.instance?.sendMediaPlayerCmd(idx, cmd)
                        }
                    }
                }
                val prevEnabled = app.canPrev || app.canSeek
                mRow.addView(mediaBtn(R.drawable.ic_prev, fg, prevEnabled, 1))
                mRow.addView(
                    mediaBtn(
                        if (app.isPlaying) R.drawable.ic_pause else R.drawable.ic_play,
                        if (app.isPlaying) accent else fgBright,
                        true,
                        0
                    )
                )
                mRow.addView(mediaBtn(R.drawable.ic_next, fg, app.canNext, 2))
                block.addView(mRow)

                if (app.durMs > 0L) {
                    val elapsed = if (app.isPlaying && m.snapshotMonoMs > 0L) (monoNow - m.snapshotMonoMs).coerceAtLeast(0L) else 0L
                    val curPos = (app.posMs + elapsed).coerceIn(0L, app.durMs)
                    lateinit var tracker: SeekTracker
                    val sb = VoidSeekBar(this) { targetMs ->
                        tracker.basePosMs = targetMs
                        tracker.baseMonoMs = SystemClock.elapsedRealtime()
                        LinkService.instance?.seekMediaPlayer(idx, targetMs)
                    }.apply {
                        durMs = app.durMs
                        posMs = curPos
                        playing = app.isPlaying
                        canSeek = app.canSeek
                        layoutParams = LinearLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
                        ).apply { topMargin = dp(4) }
                    }
                    tracker = SeekTracker(sb, app.posMs, app.durMs, m.snapshotMonoMs.takeIf { it > 0L } ?: monoNow, app.isPlaying)
                    seekTrackers.add(tracker)
                    block.addView(sb)
                }
            }

            appsContainer.addView(block)
        }
        syncSeekTicker()
    }

    /* ---------- Tab 1: Trackpad + Sticky Modifiers + Shortcuts Shelf + Bottom Keyboard Bar ---------- */

    private fun buildTrackpadPage(): LinearLayout {
        val page = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        // Top compact modifier & special key strip
        val keyBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(10), dp(7), dp(10), dp(7))
        }
        fun addTapKey(lbl: String, code: Int) {
            val b = pill(lbl, false).apply {
                gravity = Gravity.CENTER
                setPadding(dp(8), dp(6), dp(8), dp(6))
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                setOnClickListener {
                    performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                    sendKeyWithArmedMods(code)
                }
            }
            keyBar.addView(b)
        }
        fun addStickyMod(lbl: String, code: Int) {
            val b = pill(lbl, false).apply {
                gravity = Gravity.CENTER
                setPadding(dp(8), dp(6), dp(8), dp(6))
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                setOnClickListener {
                    performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                    if (armedMods.contains(code)) {
                        // Tapping an armed modifier again sends it standalone & disarms
                        armedMods.remove(code)
                        refreshModifierUi()
                        LinkService.instance?.sendKeyCombo(IntArray(0), code)
                    } else {
                        armedMods.add(code)
                        refreshModifierUi()
                    }
                }
            }
            modViews[code] = b
            keyBar.addView(b)
        }
        addTapKey("Esc", NativeBridge.KEY_ESC)
        addStickyMod("Super", NativeBridge.KEY_LEFTMETA)
        addStickyMod("Ctrl", NativeBridge.KEY_LEFTCTRL)
        addStickyMod("Alt", NativeBridge.KEY_LEFTALT)
        addStickyMod("Shift", NativeBridge.KEY_LEFTSHIFT)
        addTapKey("Tab", NativeBridge.KEY_TAB)
        page.addView(keyBar)

        // Open unobstructed trackpad surface
        val pad = TrackpadView(this).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        page.addView(pad)

        // Collapsible extensible Shortcuts shelf (synced from ~/.config/wllink/shortcuts.conf, hidden at rest)
        shortcutsShelf = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            visibility = View.GONE
        }
        shortcutsShelf.addView(hairline())
        shortcutsGrid = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(10), dp(8), dp(10), dp(4))
        }
        shortcutsShelf.addView(shortcutsGrid)
        page.addView(shortcutsShelf)

        // Dedicated thumb-reachable Bottom Keyboard Bar (right above Trackpad | Devices | Pair)
        page.addView(hairline())
        val bottomBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(bg)
            setPadding(dp(10), dp(8), dp(10), dp(8))
        }

        shortcutsBtn = ImageView(this).apply {
            setImageResource(R.drawable.ic_shortcuts)
            scaleType = ImageView.ScaleType.CENTER_INSIDE
            setPadding(dp(9), dp(9), dp(9), dp(9))
            background = borderedBg(surfaceCard, border, 8)
            setColorFilter(muted)
            layoutParams = LinearLayout.LayoutParams(dp(38), dp(38)).apply { marginEnd = dp(8) }
            setOnClickListener {
                performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                if (!shortcutsOpen && imeVisible) hideSoftKeyboard()
                setShortcutsOpen(!shortcutsOpen)
            }
        }
        bottomBar.addView(shortcutsBtn)

        kbdPill = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = borderedBg(surfaceCard, border, 8)
            setPadding(dp(12), 0, dp(10), 0)
            layoutParams = LinearLayout.LayoutParams(0, dp(38), 1f)
            setOnClickListener { openSoftKeyboard() }
        }
        kbdIcon = ImageView(this).apply {
            setImageResource(R.drawable.ic_keyboard)
            scaleType = ImageView.ScaleType.CENTER_INSIDE
            setColorFilter(muted)
            layoutParams = LinearLayout.LayoutParams(dp(17), dp(17)).apply { marginEnd = dp(9) }
        }
        kbdInput = RemoteKeyboardInput(
            this,
            onSendText = { txt -> sendTextWithArmedMods(txt) },
            onSendKey = { code -> sendKeyWithArmedMods(code) }
        ).apply {
            hint = "Type on arch…"
            setHintTextColor(muted)
            setTextColor(fgBright)
            textSize = 12.5f
            typeface = Typeface.MONOSPACE
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, 0)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
            setOnFocusChangeListener { _, hasFocus ->
                if (hasFocus && shortcutsOpen) setShortcutsOpen(false)
                refreshKbdChrome()
            }
        }
        kbdPill.addView(kbdIcon)
        kbdPill.addView(kbdInput)
        bottomBar.addView(kbdPill)

        kbdRightBtn = ImageView(this).apply {
            setImageResource(R.drawable.ic_clipboard)
            scaleType = ImageView.ScaleType.CENTER_INSIDE
            setPadding(dp(9), dp(9), dp(9), dp(9))
            background = borderedBg(surfaceCard, border, 8)
            setColorFilter(muted)
            layoutParams = LinearLayout.LayoutParams(dp(38), dp(38)).apply { marginStart = dp(8) }
            setOnClickListener {
                performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                if (imeVisible) {
                    hideSoftKeyboard()
                } else {
                    LinkService.instance?.sendCurrentClipboard()
                }
            }
        }
        bottomBar.addView(kbdRightBtn)

        page.addView(bottomBar)
        rebuildShortcutsGrid(defaultShortcutFallback())
        return page
    }

    private fun defaultShortcutFallback(): List<ShortcutItem> = listOf(
        ShortcutItem(0, "Apps"),
        ShortcutItem(1, "Terminal"),
        ShortcutItem(2, "Files"),
        ShortcutItem(3, "Browser"),
        ShortcutItem(4, "Overview"),
        ShortcutItem(5, "Close"),
        ShortcutItem(6, "Lock"),
        ShortcutItem(7, "Move ←"),
        ShortcutItem(8, "Move →")
    )

    private fun rebuildShortcutsGrid(items: List<ShortcutItem>) {
        val list = if (items.isNotEmpty()) items else defaultShortcutFallback()
        if (list == renderedShortcuts) return
        renderedShortcuts = list
        shortcutsGrid.removeAllViews()
        val cols = 3
        var i = 0
        while (i < list.size) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply { bottomMargin = dp(6) }
            }
            for (c in 0 until cols) {
                val idx = i + c
                if (idx < list.size) {
                    val item = list[idx]
                    val chip = text(item.label, 12f, false, fg).apply {
                        gravity = Gravity.CENTER
                        maxLines = 1
                        background = borderedBg(surfaceCard, border, 6)
                        setPadding(dp(8), dp(9), dp(8), dp(9))
                        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                            if (c > 0) marginStart = dp(6)
                        }
                        setOnClickListener {
                            performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                            LinkService.instance?.sendShortcut(item.id)
                        }
                    }
                    row.addView(chip)
                } else {
                    row.addView(View(this).apply {
                        layoutParams = LinearLayout.LayoutParams(0, 1, 1f).apply {
                            if (c > 0) marginStart = dp(6)
                        }
                    })
                }
            }
            shortcutsGrid.addView(row)
            i += cols
        }
    }

    private fun setShortcutsOpen(open: Boolean) {
        shortcutsOpen = open
        shortcutsShelf.visibility = if (open) View.VISIBLE else View.GONE
        shortcutsBtn.setColorFilter(if (open) accent else muted)
        shortcutsBtn.background = borderedBg(if (open) accentTint else surfaceCard, if (open) accent else border, 8)
    }

    private fun openSoftKeyboard() {
        if (shortcutsOpen) setShortcutsOpen(false)
        kbdInput.requestFocus()
        val imm = getSystemService(InputMethodManager::class.java)
        imm?.showSoftInput(kbdInput, InputMethodManager.SHOW_IMPLICIT)
    }

    private fun hideSoftKeyboard() {
        kbdInput.resetComposing()
        kbdInput.clearFocus()
        val imm = getSystemService(InputMethodManager::class.java)
        imm?.hideSoftInputFromWindow(kbdInput.windowToken, 0)
    }

    private fun syncImeChrome(open: Boolean) {
        imeVisible = open
        if (!::tabBar.isInitialized) return
        val hideNav = open && activeTab == 1
        tabHairline.visibility = if (hideNav) View.GONE else View.VISIBLE
        tabBar.visibility = if (hideNav) View.GONE else View.VISIBLE
        if (open && shortcutsOpen) setShortcutsOpen(false)
        refreshKbdChrome()
    }

    private fun refreshKbdChrome() {
        if (!::kbdRightBtn.isInitialized) return
        kbdRightBtn.setImageResource(if (imeVisible) R.drawable.ic_keyboard_hide else R.drawable.ic_clipboard)
        kbdRightBtn.setColorFilter(if (imeVisible) fg else muted)
        val hasMods = armedMods.isNotEmpty()
        val activeBorder = when {
            hasMods -> accent
            imeVisible || kbdInput.hasFocus() -> borderActive
            else -> border
        }
        kbdPill.background = borderedBg(surfaceCard, activeBorder, 8)
        kbdIcon.setColorFilter(if (hasMods) accent else if (imeVisible) fg else muted)
        val peer = LinkService.uiState.peerName.ifEmpty { "arch" }
        if (hasMods) {
            val names = armedMods.mapNotNull {
                when (it) {
                    NativeBridge.KEY_LEFTMETA -> "Super"
                    NativeBridge.KEY_LEFTCTRL -> "Ctrl"
                    NativeBridge.KEY_LEFTALT -> "Alt"
                    NativeBridge.KEY_LEFTSHIFT -> "Shift"
                    else -> null
                }
            }.joinToString("+")
            kbdInput.hint = "$names + key…"
            kbdInput.setHintTextColor(accent)
        } else {
            kbdInput.hint = "Type on $peer…"
            kbdInput.setHintTextColor(muted)
        }
    }

    private fun refreshModifierUi() {
        for ((code, tv) in modViews) {
            val on = armedMods.contains(code)
            tv.setTextColor(if (on) accent else muted)
            tv.typeface = if (on) Typeface.create(Typeface.MONOSPACE, Typeface.BOLD) else Typeface.MONOSPACE
            tv.background = if (on) borderedBg(accentTint, accent, 6) else null
        }
        refreshKbdChrome()
    }

    private fun consumeArmedMods(): IntArray {
        if (armedMods.isEmpty()) return IntArray(0)
        val arr = armedMods.toIntArray()
        armedMods.clear()
        runOnUiThread { refreshModifierUi() }
        return arr
    }

    private fun sendKeyWithArmedMods(code: Int) {
        val mods = consumeArmedMods()
        LinkService.instance?.sendKeyCombo(mods, code)
    }

    private fun sendTextWithArmedMods(txt: String): Boolean {
        val mods = consumeArmedMods()
        LinkService.instance?.sendTextWithMods(mods, txt)
        return mods.isNotEmpty()
    }

    /* ---------- Tab 2: Devices (Mic / Camera / AudioRelay / Files) ---------- */

    private fun buildDevicesPage(): ScrollView {
        val sv = ScrollView(this)
        val col = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        swMic = makeSwitch { on -> LinkService.instance?.toggleMic(on) }
        swCam = makeSwitch { on -> LinkService.instance?.toggleCam(on) }
        swRelay = makeSwitch { on -> LinkService.instance?.toggleRelay(on) }

        lblMic = text("Phone Mic", 13f, false, fg)
        lblCam = text("Phone Camera", 13f, false, fg)
        lblRelay = text("Audio Relay", 13f, false, fg)

        torchBtn = ImageView(this).apply {
            setImageResource(R.drawable.ic_flashlight)
            scaleType = ImageView.ScaleType.CENTER_INSIDE
            setPadding(dp(7), dp(7), dp(7), dp(7))
            layoutParams = LinearLayout.LayoutParams(dp(32), dp(32)).apply {
                marginEnd = dp(10)
            }
            visibility = View.GONE
            setOnClickListener {
                updateCamCfg { it.copy(torch = !it.torch) }
            }
        }

        col.addView(switchRow(lblMic, swMic))
        col.addView(switchRow(lblCam, swCam, inlineAction = torchBtn))
        col.addView(switchRow(lblRelay, swRelay))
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
        col.addView(hairline())

        col.addView(actionRow("Send File…", R.drawable.ic_upload) {
            val pick = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = "*/*"
                putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
            }
            @Suppress("DEPRECATION")
            startActivityForResult(pick, FILE_PICK_REQ)
        })
        col.addView(actionRow("Send Clipboard", R.drawable.ic_clipboard) {
            LinkService.instance?.sendCurrentClipboard()
        })

        statusLine = text("", 11.5f, false, muted).apply {
            setPadding(dp(16), dp(10), dp(16), dp(12))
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
            selectTab(2)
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
                    selectTab(2)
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
                selectTab(1)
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
        swMic.isEnabled = st.connected
        swCam.isEnabled = st.connected
        swRelay.isEnabled = st.connected
        lblMic.setTextColor(if (st.micOn) fgBright else fg)
        lblCam.setTextColor(if (st.camOn) fgBright else fg)
        lblRelay.setTextColor(if (st.relayOn) fgBright else fg)

        val backLens = (st.camCfg.lens == 0)
        val showTorch = st.camOn && backLens
        torchBtn.visibility = if (showTorch) View.VISIBLE else View.INVISIBLE
        torchBtn.isClickable = showTorch
        torchBtn.isEnabled = showTorch
        torchBtn.setColorFilter(if (st.camCfg.torch) accent else muted)

        stylePill(lensBack, backLens)
        stylePill(lensFront, !backLens)
        stylePill(res720, st.camCfg.width < 1920)
        stylePill(res1080, st.camCfg.width >= 1920)
        stylePill(fps30, st.camCfg.fps < 60)
        stylePill(fps60, st.camCfg.fps >= 60)

        statusLine.text = st.lastStatus
        rebuildShortcutsGrid(st.shortcuts)
        renderMedia(st)
        refreshKbdChrome()
        syncQrScanner()
        if (st.connected && activityResumed && activeTab == 1) {
            LinkService.instance?.setTrackpadActive(true)
        }
        if (st.connected && activityResumed && activeTab == 0) {
            LinkService.instance?.setMediaWatch(true)
        }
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
        VoidSwitch(this, trackOff = surfaceHover, trackOn = accent, thumbOff = muted, thumbOn = bg, onToggle = onToggle)

    private fun switchRow(labelView: TextView, sw: VoidSwitch, inlineAction: View? = null): LinearLayout =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = dp(48)
            setPadding(dp(16), dp(8), dp(16), dp(8))
            labelView.layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            addView(labelView)
            if (inlineAction != null) addView(inlineAction)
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

    private fun actionRow(label: String, iconRes: Int, onClick: () -> Unit): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(16), dp(14), dp(16), dp(14))
        addView(text(label, 13f, false, fg).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        addView(ImageView(this@MainActivity).apply {
            setImageResource(iconRes)
            setColorFilter(muted)
            scaleType = ImageView.ScaleType.CENTER_INSIDE
            layoutParams = LinearLayout.LayoutParams(dp(18), dp(18))
        })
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
