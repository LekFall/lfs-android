package com.lfsandroid

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.view.MotionEvent
import android.view.View
import kotlin.math.abs
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.sign
import kotlin.math.sin

class TouchControlsView(
    context: Context,
    private val settings: SettingsStore,
    private val onControlsChanged: (steer: Float, throttle: Float, brake: Float, clutch: Float, handbrake: Float, buttons: Int) -> Unit,
    private val onMenuTouch: (action: Int, normX: Float, normY: Float) -> Unit,
    private val onQuickKey: (vk: Int, down: Boolean) -> Unit,
    private val onQuickMenuRequested: () -> Unit,
    private val onKeyboardRequested: () -> Unit
) : View(context) {

    var menuTouchMode: Boolean = true
        set(value) {
            if (field == value) return
            field = value
            resetAllDrivingInputs()
            invalidate()
        }

    var hudFpsText: String = ""
        set(value) {
            if (field != value) {
                field = value
                postInvalidate()
            }
        }

    var hudDriveBadge: String = ""
        set(value) {
            if (field != value) {
                field = value
                postInvalidate()
            }
        }

    var loadingBannerText: String = ""
        set(value) {
            if (field != value) {
                field = value
                postInvalidate()
            }
        }

    private var steerVal = 0f
    private var throttleVal = 0f
    private var brakeVal = 0f
    private var clutchVal = 0f
    private var handbrakeVal = 0f
    private var buttonsMask = 0

    // Smooth virtual steering wheel cumulative delta state
    private var wheelLastAngle = 0f
    private var wheelAccumRad = 0f
    private var wheelSpringActive = false
    private var btnSteerTarget = 0f

    // Independent multitouch pointer IDs
    private var steerPointerId = -1
    private var throttlePointerId = -1
    private var brakePointerId = -1
    private var clutchPointerId = -1
    private var handbrakePointerId = -1
    private var shiftUpPointerId = -1
    private var shiftDownPointerId = -1
    private var steerBtnLeftId = -1
    private var steerBtnRightId = -1
    private var menuPointerId = -1

    // Layout rects
    private val rectMenuDrawer = RectF()
    private val rectEscBtn = RectF()
    private val rectCamBtn = RectF()
    private val rectKbBtn = RectF()

    private val rectSteerZone = RectF()
    private val rectSteerLeft = RectF()
    private val rectSteerRight = RectF()
    private val rectThrottle = RectF()
    private val rectBrake = RectF()
    private val rectClutch = RectF()
    private val rectHandbrake = RectF()
    private val rectShiftUp = RectF()
    private val rectShiftDown = RectF()

    private val paintBg = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val paintStroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = 3f }
    private val paintText = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.WHITE
        textAlign = Paint.Align.CENTER
        textSize = 28f
        isFakeBoldText = true
    }
    private val paintSubText = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.argb(210, 200, 212, 228)
        textAlign = Paint.Align.CENTER
        textSize = 20f
    }

    private val animTick = object : Runnable {
        override fun run() {
            var keepGoing = false
            if (!menuTouchMode) {
                if (settings.steeringMode == SteeringMode.BUTTONS) {
                    val diff = btnSteerTarget - steerVal
                    if (abs(diff) > 0.01f) {
                        steerVal += diff * 0.28f
                        keepGoing = true
                    } else {
                        steerVal = btnSteerTarget
                    }
                    emitControls()
                } else if (wheelSpringActive && steerPointerId == -1) {
                    steerVal *= 0.72f
                    wheelAccumRad *= 0.72f
                    if (abs(steerVal) < 0.01f) {
                        steerVal = 0f
                        wheelAccumRad = 0f
                        wheelSpringActive = false
                    } else {
                        keepGoing = true
                    }
                    emitControls()
                }
            } else {
                wheelSpringActive = false
            }
            if (keepGoing) {
                invalidate()
                postOnAnimation(this)
            } else {
                invalidate()
            }
        }
    }

    fun relayoutControls() {
        if (width > 0 && height > 0) {
            computeLayout(width, height)
            invalidate()
        }
    }

    fun resetAllDrivingInputs() {
        steerPointerId = -1
        throttlePointerId = -1
        brakePointerId = -1
        clutchPointerId = -1
        handbrakePointerId = -1
        shiftUpPointerId = -1
        shiftDownPointerId = -1
        steerBtnLeftId = -1
        steerBtnRightId = -1
        steerVal = 0f
        wheelAccumRad = 0f
        wheelSpringActive = false
        btnSteerTarget = 0f
        throttleVal = 0f
        brakeVal = 0f
        clutchVal = 0f
        handbrakeVal = 0f
        buttonsMask = 0
        emitControls()
    }

    fun updateTiltSteer(filteredTilt: Float) {
        if (settings.steeringMode == SteeringMode.TILT && !menuTouchMode) {
            val dz = settings.tiltDeadzone
            val mag = abs(filteredTilt)
            val shaped = if (mag <= dz) {
                0f
            } else {
                sign(filteredTilt) * ((mag - dz) / (1f - dz).coerceAtLeast(0.1f))
            }
            steerVal = applyCurve(shaped * settings.steerSensitivity)
            emitControls()
            postInvalidate()
        }
    }

    private fun applyCurve(v: Float): Float {
        val c = v.coerceIn(-1f, 1f)
        val gamma = settings.steerGamma.coerceIn(0.8f, 2.2f)
        return sign(c) * abs(c).pow(gamma)
    }

    private fun emitControls() {
        onControlsChanged(steerVal, throttleVal, brakeVal, clutchVal, handbrakeVal, buttonsMask)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        computeLayout(w, h)
    }

    private fun computeLayout(w: Int, h: Int) {
        val wf = w.toFloat()
        val hf = h.toFloat()
        val sc = settings.controlScale
        val pad = hf * 0.032f
        val bottomMargin = if (settings.controlLayout == ControlLayout.RAISED) hf * 0.095f else pad
        val topH = (hf * 0.092f).coerceIn(48f, 88f)
        val gap = pad * 0.65f

        // Minimalist corner top-left strip
        val sqW = topH * 1.15f
        rectMenuDrawer.set(pad, pad, pad + sqW, pad + topH)
        rectEscBtn.set(rectMenuDrawer.right + gap, pad, rectMenuDrawer.right + gap + sqW * 1.15f, pad + topH)
        rectCamBtn.set(rectEscBtn.right + gap, pad, rectEscBtn.right + gap + sqW * 1.15f, pad + topH)
        rectKbBtn.set(rectCamBtn.right + gap, pad, rectCamBtn.right + gap + sqW * 1.05f, pad + topH)

        val mirrored = (settings.controlLayout == ControlLayout.MIRRORED)
        val steerW = (wf * 0.30f * sc).coerceIn(wf * 0.22f, wf * 0.42f)
        val steerH = (hf * 0.42f * sc).coerceIn(hf * 0.30f, hf * 0.54f)

        val pedalW = (wf * 0.105f * sc).coerceIn(wf * 0.08f, wf * 0.15f)
        val pedalH = (hf * 0.43f * sc).coerceIn(hf * 0.32f, hf * 0.56f)
        val pedalGap = pad * 0.85f

        val auxW = (wf * 0.088f * sc).coerceIn(wf * 0.07f, wf * 0.13f)
        val auxH = (hf * 0.125f * sc).coerceIn(hf * 0.095f, hf * 0.16f)

        if (!mirrored) {
            // Standard: Steering on left, Pedals on right
            rectSteerZone.set(pad, hf - bottomMargin - steerH, pad + steerW, hf - bottomMargin)
            rectSteerLeft.set(pad, hf - bottomMargin - steerH * 0.62f, pad + steerW * 0.47f, hf - bottomMargin)
            rectSteerRight.set(pad + steerW * 0.53f, hf - bottomMargin - steerH * 0.62f, pad + steerW, hf - bottomMargin)

            rectThrottle.set(wf - pad - pedalW, hf - bottomMargin - pedalH, wf - pad, hf - bottomMargin)
            rectBrake.set(rectThrottle.left - pedalGap - pedalW, hf - bottomMargin - pedalH * 0.86f, rectThrottle.left - pedalGap, hf - bottomMargin)
            rectClutch.set(rectBrake.left - pedalGap - pedalW * 0.85f, hf - bottomMargin - pedalH * 0.68f, rectBrake.left - pedalGap, hf - bottomMargin)

            rectShiftUp.set(wf - pad - auxW, rectThrottle.top - gap - auxH, wf - pad, rectThrottle.top - gap)
            rectShiftDown.set(rectShiftUp.left - gap - auxW, rectThrottle.top - gap - auxH, rectShiftUp.left - gap, rectThrottle.top - gap)
            rectHandbrake.set(rectShiftDown.left - gap - auxW, rectBrake.top - gap - auxH, rectShiftDown.left - gap, rectBrake.top - gap)
        } else {
            // Mirrored: Pedals on left, Steering on right
            rectSteerZone.set(wf - pad - steerW, hf - bottomMargin - steerH, wf - pad, hf - bottomMargin)
            rectSteerLeft.set(rectSteerZone.left, hf - bottomMargin - steerH * 0.62f, rectSteerZone.left + steerW * 0.47f, hf - bottomMargin)
            rectSteerRight.set(rectSteerZone.left + steerW * 0.53f, hf - bottomMargin - steerH * 0.62f, rectSteerZone.right, hf - bottomMargin)

            rectThrottle.set(pad, hf - bottomMargin - pedalH, pad + pedalW, hf - bottomMargin)
            rectBrake.set(rectThrottle.right + pedalGap, hf - bottomMargin - pedalH * 0.86f, rectThrottle.right + pedalGap + pedalW, hf - bottomMargin)
            rectClutch.set(rectBrake.right + pedalGap, hf - bottomMargin - pedalH * 0.68f, rectBrake.right + pedalGap + pedalW * 0.85f, hf - bottomMargin)

            rectShiftUp.set(pad, rectThrottle.top - gap - auxH, pad + auxW, rectThrottle.top - gap)
            rectShiftDown.set(rectShiftUp.right + gap, rectThrottle.top - gap - auxH, rectShiftUp.right + gap + auxW, rectThrottle.top - gap)
            rectHandbrake.set(rectShiftDown.right + gap, rectBrake.top - gap - auxH, rectShiftDown.right + gap + auxW, rectBrake.top - gap)
        }

        paintText.textSize = (hf * 0.034f).coerceIn(18f, 34f)
        paintSubText.textSize = (hf * 0.026f).coerceIn(14f, 24f)
    }

    private fun alphaOf(baseAlpha: Int): Int =
        (baseAlpha * settings.controlOpacity).toInt().coerceIn(35, 255)

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)

        // Minimal corner controls:
        // - In Driving mode: ONLY Pause/Menu (☰), ESC (⏸), CAM — zero clutter!
        // - In Menu mode:    Menu (☰), ESC, and KB (Android keyboard dialog)
        drawGlassPill(canvas, rectMenuDrawer, "☰", Color.argb(170, 20, 28, 40), Color.argb(170, 245, 158, 11))
        drawGlassPill(canvas, rectEscBtn, if (menuTouchMode) "ESC" else "⏸", Color.argb(155, 20, 28, 40), Color.argb(135, 180, 196, 218))
        if (!menuTouchMode) {
            drawGlassPill(canvas, rectCamBtn, "CAM", Color.argb(145, 20, 28, 40), Color.argb(135, 180, 196, 218))
        } else {
            drawGlassPill(canvas, rectKbBtn, "KB", Color.argb(165, 26, 46, 72), Color.argb(170, 56, 189, 248))
        }

        // Top-right compact telemetry badge (FPS / Gear / Speed)
        val badgeText = when {
            !menuTouchMode && hudDriveBadge.isNotEmpty() -> {
                if (settings.showFps && hudFpsText.isNotEmpty()) "$hudDriveBadge  •  $hudFpsText" else hudDriveBadge
            }
            settings.showFps && hudFpsText.isNotEmpty() -> hudFpsText
            else -> ""
        }
        if (badgeText.isNotEmpty()) {
            val tw = paintSubText.measureText(badgeText)
            val padH = 22f
            val r = RectF(width - height * 0.032f - tw - padH * 2f, rectMenuDrawer.top,
                width - height * 0.032f, rectMenuDrawer.top + rectMenuDrawer.height() * 0.85f)
            paintBg.color = Color.argb(150, 11, 15, 23)
            canvas.drawRoundRect(r, 14f, 14f, paintBg)
            paintStroke.strokeWidth = 2f
            paintStroke.color = Color.argb(120, 70, 92, 120)
            canvas.drawRoundRect(r, 14f, 14f, paintStroke)
            paintSubText.color = Color.argb(235, 245, 210, 120)
            val ty = r.centerY() - (paintSubText.descent() + paintSubText.ascent()) / 2f
            canvas.drawText(badgeText, r.centerX(), ty, paintSubText)
        }

        // Non-intrusive loading strip while LFS boots / rebuilds track
        if (loadingBannerText.isNotEmpty()) {
            val bw = (width * 0.46f).coerceIn(280f, 560f)
            val bh = (height * 0.095f).coerceIn(48f, 76f)
            val br = RectF((width - bw) / 2f, height - bh - height * 0.045f, (width + bw) / 2f, height - height * 0.045f)
            paintBg.color = Color.argb(205, 11, 15, 23)
            canvas.drawRoundRect(br, 18f, 18f, paintBg)
            paintStroke.strokeWidth = 2.5f
            paintStroke.color = Color.argb(180, 245, 158, 11)
            canvas.drawRoundRect(br, 18f, 18f, paintStroke)
            paintSubText.color = Color.WHITE
            val ty = br.centerY() - (paintSubText.descent() + paintSubText.ascent()) / 2f
            canvas.drawText(loadingBannerText, br.centerX(), ty, paintSubText)
        }

        if (menuTouchMode) return

        // --- DRIVING CONTROLS ---
        when (settings.steeringMode) {
            SteeringMode.WHEEL -> drawSteerWheel(canvas)
            SteeringMode.SLIDER -> drawSteerSlider(canvas)
            SteeringMode.TILT -> drawTiltIndicator(canvas)
            SteeringMode.BUTTONS -> {
                drawGlassPill(canvas, rectSteerLeft, "◀",
                    if (steerBtnLeftId != -1) Color.argb(alphaOf(205), 245, 158, 11) else Color.argb(alphaOf(130), 18, 24, 34),
                    Color.argb(alphaOf(180), 210, 224, 242))
                drawGlassPill(canvas, rectSteerRight, "▶",
                    if (steerBtnRightId != -1) Color.argb(alphaOf(205), 245, 158, 11) else Color.argb(alphaOf(130), 18, 24, 34),
                    Color.argb(alphaOf(180), 210, 224, 242))
            }
        }

        // Pedals
        drawPedal(canvas, rectThrottle, "GAS", throttleVal, Color.rgb(34, 197, 94))
        drawPedal(canvas, rectBrake, "BRK", brakeVal, Color.rgb(239, 68, 68))
        if (settings.showClutch) {
            drawPedal(canvas, rectClutch, "CLU", clutchVal, Color.rgb(56, 189, 248))
        }

        // Handbrake (always accessible during driving)
        drawGlassPill(canvas, rectHandbrake, "H-BRK",
            if (handbrakePointerId != -1) Color.argb(alphaOf(215), 239, 68, 68) else Color.argb(alphaOf(135), 22, 28, 38),
            if (handbrakePointerId != -1) Color.rgb(255, 180, 180) else Color.argb(alphaOf(175), 239, 100, 100))

        // Shift paddles (full labels in Manual mode; compact + / - in Auto mode for Reverse & Neutral->1st)
        val manual = (settings.gearboxMode == GearboxMode.MANUAL)
        drawGlassPill(canvas, rectShiftUp, if (manual) "GEAR +" else "D / +",
            if (shiftUpPointerId != -1) Color.argb(alphaOf(220), 245, 158, 11) else Color.argb(alphaOf(if (manual) 140 else 105), 22, 28, 38),
            Color.argb(alphaOf(if (manual) 185 else 130), 245, 180, 65))
        drawGlassPill(canvas, rectShiftDown, if (manual) "GEAR -" else "R / -",
            if (shiftDownPointerId != -1) Color.argb(alphaOf(220), 245, 158, 11) else Color.argb(alphaOf(if (manual) 140 else 105), 22, 28, 38),
            Color.argb(alphaOf(if (manual) 185 else 130), 245, 180, 65))
    }

    private fun drawGlassPill(canvas: Canvas, r: RectF, label: String, fillColor: Int, borderColor: Int) {
        paintBg.color = fillColor
        canvas.drawRoundRect(r, 14f, 14f, paintBg)
        paintStroke.strokeWidth = 2.5f
        paintStroke.color = borderColor
        canvas.drawRoundRect(r, 14f, 14f, paintStroke)
        paintText.color = Color.WHITE
        val ty = r.centerY() - (paintText.descent() + paintText.ascent()) / 2f
        canvas.drawText(label, r.centerX(), ty, paintText)
    }

    private fun drawPedal(canvas: Canvas, r: RectF, label: String, amount: Float, activeColor: Int) {
        paintBg.color = Color.argb(alphaOf(130), 14, 19, 28)
        canvas.drawRoundRect(r, 18f, 18f, paintBg)
        if (amount > 0.01f) {
            val fillH = (r.height() - 6f) * amount.coerceIn(0f, 1f)
            paintBg.color = Color.argb(alphaOf(200), Color.red(activeColor), Color.green(activeColor), Color.blue(activeColor))
            canvas.drawRoundRect(RectF(r.left + 3f, r.bottom - 3f - fillH, r.right - 3f, r.bottom - 3f), 14f, 14f, paintBg)
        }
        paintStroke.strokeWidth = 3f
        paintStroke.color = Color.argb(alphaOf(195), Color.red(activeColor), Color.green(activeColor), Color.blue(activeColor))
        canvas.drawRoundRect(r, 18f, 18f, paintStroke)
        paintText.color = Color.argb(alphaOf(245), 255, 255, 255)
        val ty = r.centerY() - (paintText.descent() + paintText.ascent()) / 2f
        canvas.drawText(label, r.centerX(), ty, paintText)
    }

    private fun drawSteerSlider(canvas: Canvas) {
        val bar = RectF(
            rectSteerZone.left,
            rectSteerZone.bottom - rectSteerZone.height() * 0.56f,
            rectSteerZone.right,
            rectSteerZone.bottom - rectSteerZone.height() * 0.08f
        )
        paintBg.color = Color.argb(alphaOf(135), 14, 19, 28)
        canvas.drawRoundRect(bar, 24f, 24f, paintBg)
        // Active steer bar fill from center
        if (abs(steerVal) > 0.02f) {
            val cx = bar.centerX()
            val tx = cx + steerVal * (bar.width() * 0.45f)
            val fill = RectF(min(cx, tx), bar.top + 5f, maxOf(cx, tx), bar.bottom - 5f)
            paintBg.color = Color.argb(alphaOf(155), 245, 158, 11)
            canvas.drawRoundRect(fill, 14f, 14f, paintBg)
        }
        paintStroke.strokeWidth = 3f
        paintStroke.color = Color.argb(alphaOf(175), 170, 195, 225)
        canvas.drawRoundRect(bar, 24f, 24f, paintStroke)
        canvas.drawLine(bar.centerX(), bar.top + 8f, bar.centerX(), bar.bottom - 8f, paintStroke)

        val knobX = bar.centerX() + steerVal * (bar.width() * 0.44f)
        paintBg.color = Color.argb(alphaOf(235), 245, 158, 11)
        canvas.drawCircle(knobX, bar.centerY(), bar.height() * 0.42f, paintBg)
        paintStroke.color = Color.argb(alphaOf(220), 255, 255, 255)
        canvas.drawCircle(knobX, bar.centerY(), bar.height() * 0.42f, paintStroke)
    }

    private fun drawSteerWheel(canvas: Canvas) {
        val cx = rectSteerZone.centerX()
        val cy = rectSteerZone.centerY() + rectSteerZone.height() * 0.06f
        val rad = min(rectSteerZone.width(), rectSteerZone.height()) * 0.44f

        paintBg.color = Color.argb(alphaOf(95), 14, 19, 28)
        canvas.drawCircle(cx, cy, rad, paintBg)

        // Rotated 3-spoke racing steering wheel
        val rotDeg = steerVal * 135f
        canvas.save()
        canvas.rotate(rotDeg, cx, cy)

        // Spokes
        paintStroke.strokeWidth = rad * 0.14f
        paintStroke.color = Color.argb(alphaOf(165), 150, 165, 185)
        canvas.drawLine(cx - rad * 0.85f, cy, cx + rad * 0.85f, cy, paintStroke)
        canvas.drawLine(cx, cy, cx, cy + rad * 0.85f, paintStroke)

        // Outer rim
        paintStroke.strokeWidth = rad * 0.15f
        paintStroke.color = if (steerPointerId != -1) {
            Color.argb(alphaOf(225), 235, 242, 252)
        } else {
            Color.argb(alphaOf(185), 195, 208, 224)
        }
        canvas.drawCircle(cx, cy, rad, paintStroke)

        // Top-center racing stripe marker
        paintBg.color = Color.argb(alphaOf(245), 245, 158, 11)
        canvas.drawRoundRect(RectF(cx - rad * 0.10f, cy - rad - rad * 0.09f, cx + rad * 0.10f, cy - rad + rad * 0.09f), 6f, 6f, paintBg)

        // Center hub
        paintBg.color = Color.argb(alphaOf(220), 22, 30, 42)
        canvas.drawCircle(cx, cy, rad * 0.24f, paintBg)
        paintStroke.strokeWidth = 3f
        paintStroke.color = Color.argb(alphaOf(200), 245, 158, 11)
        canvas.drawCircle(cx, cy, rad * 0.24f, paintStroke)

        canvas.restore()
        paintStroke.strokeWidth = 3f
    }

    private fun drawTiltIndicator(canvas: Canvas) {
        val bar = RectF(rectSteerZone.left, rectSteerZone.bottom - 38f, rectSteerZone.right * 0.88f, rectSteerZone.bottom)
        paintBg.color = Color.argb(alphaOf(125), 14, 19, 28)
        canvas.drawRoundRect(bar, 12f, 12f, paintBg)
        paintStroke.strokeWidth = 2f
        paintStroke.color = Color.argb(alphaOf(140), 120, 155, 195)
        canvas.drawRoundRect(bar, 12f, 12f, paintStroke)
        canvas.drawLine(bar.centerX(), bar.top + 4f, bar.centerX(), bar.bottom - 4f, paintStroke)
        val knobX = bar.centerX() + steerVal * (bar.width() * 0.45f)
        paintBg.color = Color.argb(alphaOf(235), 56, 189, 248)
        canvas.drawCircle(knobX, bar.centerY(), 14f, paintBg)
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        val action = event.actionMasked
        val idx = event.actionIndex
        val pid = event.getPointerId(idx)
        val x = event.getX(idx)
        val y = event.getY(idx)

        // Corner utility buttons work in BOTH menu and driving modes
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            if (rectMenuDrawer.contains(x, y)) {
                onQuickMenuRequested()
                return true
            }
            if (rectEscBtn.contains(x, y)) {
                onQuickKey(0x1B, true)
                postDelayed({ onQuickKey(0x1B, false) }, 140)
                return true
            }
            if (!menuTouchMode && rectCamBtn.contains(x, y)) {
                onQuickKey('V'.code, true)
                postDelayed({ onQuickKey('V'.code, false) }, 140)
                return true
            }
            if (menuTouchMode && rectKbBtn.contains(x, y)) {
                onKeyboardRequested()
                return true
            }
        }

        // Menu Touch Mode: full-screen direct touch-to-mouse
        if (menuTouchMode) {
            when (action) {
                MotionEvent.ACTION_DOWN -> {
                    menuPointerId = pid
                    val nx = (x / width.coerceAtLeast(1)).coerceIn(0f, 1f)
                    val ny = (y / height.coerceAtLeast(1)).coerceIn(0f, 1f)
                    onMenuTouch(0, nx, ny)
                }
                MotionEvent.ACTION_MOVE -> {
                    val mIdx = event.findPointerIndex(menuPointerId)
                    if (mIdx >= 0) {
                        val nx = (event.getX(mIdx) / width.coerceAtLeast(1)).coerceIn(0f, 1f)
                        val ny = (event.getY(mIdx) / height.coerceAtLeast(1)).coerceIn(0f, 1f)
                        onMenuTouch(2, nx, ny)
                    }
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_CANCEL -> {
                    if (pid == menuPointerId || action == MotionEvent.ACTION_CANCEL) {
                        val nx = (x / width.coerceAtLeast(1)).coerceIn(0f, 1f)
                        val ny = (y / height.coerceAtLeast(1)).coerceIn(0f, 1f)
                        menuPointerId = -1
                        onMenuTouch(1, nx, ny)
                    }
                }
            }
            return true
        }

        // --- DRIVING MULTITOUCH CONTROLS ---
        when (action) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                when {
                    settings.steeringMode == SteeringMode.BUTTONS && rectSteerLeft.contains(x, y) -> {
                        steerBtnLeftId = pid; updateButtonSteer()
                    }
                    settings.steeringMode == SteeringMode.BUTTONS && rectSteerRight.contains(x, y) -> {
                        steerBtnRightId = pid; updateButtonSteer()
                    }
                    settings.steeringMode == SteeringMode.WHEEL && rectSteerZone.contains(x, y) && steerPointerId == -1 -> {
                        steerPointerId = pid
                        wheelSpringActive = false
                        wheelLastAngle = wheelTouchAngle(x, y)
                        // Start smoothly from current wheel angle (no sudden snap!)
                    }
                    settings.steeringMode == SteeringMode.SLIDER && rectSteerZone.contains(x, y) && steerPointerId == -1 -> {
                        steerPointerId = pid
                        wheelSpringActive = false
                        updateSliderSteer(x)
                    }
                    rectThrottle.contains(x, y) && throttlePointerId == -1 -> {
                        throttlePointerId = pid
                        throttleVal = pedalAmount(rectThrottle, y)
                    }
                    rectBrake.contains(x, y) && brakePointerId == -1 -> {
                        brakePointerId = pid
                        brakeVal = pedalAmount(rectBrake, y)
                    }
                    settings.showClutch && rectClutch.contains(x, y) && clutchPointerId == -1 -> {
                        clutchPointerId = pid
                        clutchVal = pedalAmount(rectClutch, y)
                    }
                    rectHandbrake.contains(x, y) && handbrakePointerId == -1 -> {
                        handbrakePointerId = pid
                        handbrakeVal = 1f
                        buttonsMask = buttonsMask or (1 shl 0) // DirectInput Button 1 = LFS default Handbrake
                    }
                    rectShiftUp.contains(x, y) && shiftUpPointerId == -1 -> {
                        shiftUpPointerId = pid
                        buttonsMask = buttonsMask or (1 shl 4) // DirectInput Button 5 = LFS default Shift Up
                    }
                    rectShiftDown.contains(x, y) && shiftDownPointerId == -1 -> {
                        shiftDownPointerId = pid
                        buttonsMask = buttonsMask or (1 shl 5) // DirectInput Button 6 = LFS default Shift Down
                    }
                }
            }

            MotionEvent.ACTION_MOVE -> {
                for (i in 0 until event.pointerCount) {
                    val p = event.getPointerId(i)
                    val px = event.getX(i)
                    val py = event.getY(i)
                    when (p) {
                        steerPointerId -> {
                            if (settings.steeringMode == SteeringMode.WHEEL) {
                                updateWheelSteer(px, py)
                            } else if (settings.steeringMode == SteeringMode.SLIDER) {
                                updateSliderSteer(px)
                            }
                        }
                        throttlePointerId -> throttleVal = pedalAmount(rectThrottle, py)
                        brakePointerId -> brakeVal = pedalAmount(rectBrake, py)
                        clutchPointerId -> clutchVal = pedalAmount(rectClutch, py)
                    }
                }
            }

            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_CANCEL -> {
                val cancelAll = (action == MotionEvent.ACTION_CANCEL)
                if (pid == steerPointerId || cancelAll) {
                    steerPointerId = -1
                    if (settings.steeringMode == SteeringMode.WHEEL || settings.steeringMode == SteeringMode.SLIDER) {
                        wheelSpringActive = true
                        removeCallbacks(animTick)
                        postOnAnimation(animTick)
                    } else {
                        steerVal = 0f
                    }
                }
                if (pid == steerBtnLeftId || cancelAll) {
                    steerBtnLeftId = -1; updateButtonSteer()
                }
                if (pid == steerBtnRightId || cancelAll) {
                    steerBtnRightId = -1; updateButtonSteer()
                }
                if (pid == throttlePointerId || cancelAll) {
                    throttlePointerId = -1; throttleVal = 0f
                }
                if (pid == brakePointerId || cancelAll) {
                    brakePointerId = -1; brakeVal = 0f
                }
                if (pid == clutchPointerId || cancelAll) {
                    clutchPointerId = -1; clutchVal = 0f
                }
                if (pid == handbrakePointerId || cancelAll) {
                    handbrakePointerId = -1; handbrakeVal = 0f
                    buttonsMask = buttonsMask and (1 shl 0).inv()
                }
                if (pid == shiftUpPointerId || cancelAll) {
                    shiftUpPointerId = -1
                    buttonsMask = buttonsMask and (1 shl 4).inv()
                }
                if (pid == shiftDownPointerId || cancelAll) {
                    shiftDownPointerId = -1
                    buttonsMask = buttonsMask and (1 shl 5).inv()
                }
            }
        }

        emitControls()
        invalidate()
        return true
    }

    private fun updateButtonSteer() {
        btnSteerTarget = when {
            steerBtnLeftId != -1 && steerBtnRightId == -1 -> -0.92f * settings.steerSensitivity.coerceAtMost(1.08f)
            steerBtnRightId != -1 && steerBtnLeftId == -1 -> 0.92f * settings.steerSensitivity.coerceAtMost(1.08f)
            else -> 0f
        }.coerceIn(-1f, 1f)
        removeCallbacks(animTick)
        postOnAnimation(animTick)
    }

    private fun wheelTouchAngle(x: Float, y: Float): Float {
        val cx = rectSteerZone.centerX()
        val cy = rectSteerZone.centerY() + rectSteerZone.height() * 0.06f
        return atan2((y - cy).toDouble(), (x - cx).toDouble()).toFloat()
    }

    private fun updateWheelSteer(x: Float, y: Float) {
        val ang = wheelTouchAngle(x, y)
        var delta = ang - wheelLastAngle
        // Unwrap cleanly across ±pi so rotating past bottom/top never jumps!
        while (delta > Math.PI) delta -= (2.0 * Math.PI).toFloat()
        while (delta < -Math.PI) delta += (2.0 * Math.PI).toFloat()
        wheelLastAngle = ang
        // Ignore wild jump if finger passes directly through dead center (< 12px)
        val cx = rectSteerZone.centerX()
        val cy = rectSteerZone.centerY() + rectSteerZone.height() * 0.06f
        val dist2 = (x - cx) * (x - cx) + (y - cy) * (y - cy)
        if (dist2 > 144f) {
            val maxRad = 2.1f // ~120 deg full lock
            wheelAccumRad = (wheelAccumRad + delta * settings.steerSensitivity).coerceIn(-maxRad, maxRad)
            steerVal = applyCurve(wheelAccumRad / maxRad)
        }
    }

    private fun updateSliderSteer(x: Float) {
        val raw = ((x - rectSteerZone.centerX()) / (rectSteerZone.width() * 0.44f)) * settings.steerSensitivity
        steerVal = applyCurve(raw)
    }

    private fun pedalAmount(r: RectF, y: Float): Float {
        // Intuitive mobile pedal curve:
        // Bottom 48% gives smooth partial analog modulation (0.18..0.95);
        // Upper 52% smoothly hits full 100% so natural thumb press accelerates/brakes decisively!
        val norm = ((r.bottom - y) / (r.height() * 0.55f)).coerceIn(0f, 1f)
        return (0.18f + norm * 0.82f).coerceIn(0.18f, 1.0f)
    }
}
