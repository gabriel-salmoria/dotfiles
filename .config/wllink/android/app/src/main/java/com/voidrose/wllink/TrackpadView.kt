package com.voidrose.wllink

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.view.MotionEvent
import android.view.View
import kotlin.math.abs
import kotlin.math.hypot

class TrackpadView(context: Context) : View(context) {
    private val borderPaint = Paint().apply {
        color = 0xFF27272A.toInt()
        style = Paint.Style.STROKE
        strokeWidth = 2f
    }
    private val hintPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFF3F3F46.toInt()
        textAlign = Paint.Align.CENTER
        textSize = 34f
        typeface = android.graphics.Typeface.MONOSPACE
    }

    private var downTime = 0L
    private var maxPointers = 0
    private var movedDist = 0f
    private var lastX = 0f
    private var lastY = 0f
    private var swipeStartX = 0f
    private var wsSwiped = false

    private val sensitivity = 1.65f
    private val scrollGain = 0.55f

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(0xFF09090B.toInt())
        canvas.drawLine(0f, 1f, width.toFloat(), 1f, borderPaint)
        canvas.drawText("1f move/tap · 2f scroll/r-click · 3f workspace",
            width * 0.5f, height * 0.5f, hintPaint)
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        val svc = LinkService.instance ?: return true
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                svc.onTrackpadTouchDown()
                downTime = ev.eventTime
                maxPointers = 1
                movedDist = 0f
                wsSwiped = false
                lastX = ev.x
                lastY = ev.y
                swipeStartX = ev.x
            }
            MotionEvent.ACTION_POINTER_DOWN -> {
                if (ev.pointerCount > maxPointers) maxPointers = ev.pointerCount
                lastX = avgX(ev)
                lastY = avgY(ev)
                if (ev.pointerCount == 3) {
                    swipeStartX = lastX
                    wsSwiped = false
                }
            }
            MotionEvent.ACTION_MOVE -> {
                val cx = avgX(ev)
                val cy = avgY(ev)
                val dx = cx - lastX
                val dy = cy - lastY
                lastX = cx
                lastY = cy
                movedDist += hypot(dx, dy)

                when (ev.pointerCount) {
                    1 -> if (maxPointers == 1 && (abs(dx) > 0.1f || abs(dy) > 0.1f)) {
                        svc.sendPointerMove(dx * sensitivity, dy * sensitivity)
                    }
                    2 -> if (abs(dx) > 0.2f || abs(dy) > 0.2f) {
                        svc.sendPointerScroll(-dx * scrollGain, -dy * scrollGain)
                    }
                    3 -> if (!wsSwiped && abs(cx - swipeStartX) > 120f) {
                        wsSwiped = true
                        svc.sendWorkspaceStep(if (cx > swipeStartX) 1 else -1)
                    }
                }
            }
            MotionEvent.ACTION_POINTER_UP -> {
                // Re-anchor remaining pointers so releasing 1 finger doesn't jump cursor
                var sx = 0f; var sy = 0f; var cnt = 0
                val upIdx = ev.actionIndex
                for (i in 0 until ev.pointerCount) {
                    if (i != upIdx) { sx += ev.getX(i); sy += ev.getY(i); cnt++ }
                }
                if (cnt > 0) { lastX = sx / cnt; lastY = sy / cnt }
            }
            MotionEvent.ACTION_UP -> {
                val dt = ev.eventTime - downTime
                if (dt < 240L && movedDist < 22f) {
                    val btn = if (maxPointers >= 2) NativeBridge.BTN_RIGHT else NativeBridge.BTN_LEFT
                    svc.sendPointerButton(btn, true)
                    svc.sendPointerButton(btn, false)
                }
                maxPointers = 0
            }
        }
        return true
    }

    private fun avgX(ev: MotionEvent): Float {
        var s = 0f
        for (i in 0 until ev.pointerCount) s += ev.getX(i)
        return s / ev.pointerCount
    }

    private fun avgY(ev: MotionEvent): Float {
        var s = 0f
        for (i in 0 until ev.pointerCount) s += ev.getY(i)
        return s / ev.pointerCount
    }
}
