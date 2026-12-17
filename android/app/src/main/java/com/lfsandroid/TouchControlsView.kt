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
import kotlin.math.pow
import kotlin.math.sign
import kotlin.math.sin

class TouchControlsView(
    context: Context,
    private val settings: SettingsStore,
    private val onControlsChanged: (steer: Float, throttle: Float, brake: Float, clutch: Float, handbrake: Float, buttons: Int) -> Unit,
    private val onMenuTouch: (action: Int, normX: Float, normY: Float) -> Unit,
    private val onQuickKey: (vk: Int, down: Boolean) -> Unit,
    private val onExitRequested: () -> Unit,
    private val onKeyboardRequested: () -> Unit = {}
) : View(context) {

    var menuTouchMode: Boolean = true
        set(value) {
            field = value
            if (value) {
                steerVal = 0f; throttleVal = 0f; brakeVal = 0f; clutchVal = 0f; handbrakeVal = 0f; buttonsMask = 0
                emitControls()
            }
            invalidate()
        }

    var hudFpsText: String = "0 FPS"
        set(value) {
            field = value
            postInvalidate()
        }

    private var tiltSteer: Float = 0f
    private var steerVal = 0f
    private var throttleVal = 0f
    private var brakeVal = 0f
    private var clutchVal = 0f
    private var handbrakeVal = 0f
    private var buttonsMask = 0

    // Active pointer tracking
    private var steerPointerId = -1
    private var throttlePointerId = -1
    private var brakePointerId = -1
    private var clutchPointerId = -1
    private var handbrakePointerId = -1
    private var shiftUpPointerId = -1
    private var shiftDownPointerId = -1
    private var steerBtnLeftId = -1
    private var steerBtnRightId = -1

    // Layout rects recomputed in onSizeChanged
    private val rectExitBtn = RectF()
    private val rectModeBtn = RectF()
    private val rectEscBtn = RectF()
    private val rectCamBtn = RectF()
    private val rectResetBtn = RectF()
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

    fun updateTiltSteer(rawTilt: Float) {
        if (settings.steeringMode == SteeringMode.TILT && !menuTouchMode) {
            tiltSteer = applyCurve(rawTilt * settings.steerSensitivity)
            steerVal = tiltSteer
            emitControls()
            postInvalidate()
        }
    }

    private fun applyCurve(v: Float): Float {
        val c = v.coerceIn(-1f, 1f)
        val gamma = settings.steerGamma.coerceIn(0.6f, 2.5f)
        return sign(c) * abs(c).pow(gamma)
    }

    private fun emitControls() {
        onControlsChanged(steerVal, throttleVal, brakeVal, clutchVal, handbrakeVal, buttonsMask)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        val wf = w.toFloat()
        val hf = h.toFloat()
        val pad = hf * 0.03f
        val topH = hf * 0.11f

        // Top HUD buttons (independent EXIT button always accessible on far left)
        rectExitBtn.set(pad, pad, pad + wf * 0.09f, pad + topH)
        rectModeBtn.set(rectExitBtn.right + pad * 0.6f, pad, rectExitBtn.right + pad * 0.6f + wf * 0.14f, pad + topH)
        rectEscBtn.set(rectModeBtn.right + pad * 0.6f, pad, rectModeBtn.right + pad * 0.6f + wf * 0.08f, pad + topH)
        rectCamBtn.set(rectEscBtn.right + pad * 0.6f, pad, rectEscBtn.right + pad * 0.6f + wf * 0.08f, pad + topH)
        rectResetBtn.set(rectCamBtn.right + pad * 0.6f, pad, rectCamBtn.right + pad * 0.6f + wf * 0.09f, pad + topH)
        rectKbBtn.set(rectResetBtn.right + pad * 0.6f, pad, rectResetBtn.right + pad * 0.6f + wf * 0.07f, pad + topH)

        // Left steering region
        val steerW = wf * 0.34f
        val steerH = hf * 0.36f
        rectSteerZone.set(pad, hf - pad - steerH, pad + steerW, hf - pad)
        rectSteerLeft.set(pad, hf - pad - steerH * 0.72f, pad + steerW * 0.47f, hf - pad)
        rectSteerRight.set(pad + steerW * 0.53f, hf - pad - steerH * 0.72f, pad + steerW, hf - pad)

        // Right pedals (progressive vertical touch strips)
        val pedalW = wf * 0.115f
        val pedalH = hf * 0.44f
        rectThrottle.set(wf - pad - pedalW, hf - pad - pedalH, wf - pad, hf - pad)
        rectBrake.set(rectThrottle.left - pad * 0.8f - pedalW, hf - pad - pedalH * 0.88f, rectThrottle.left - pad * 0.8f, hf - pad)
        rectClutch.set(rectBrake.left - pad * 0.8f - pedalW * 0.85f, hf - pad - pedalH * 0.72f, rectBrake.left - pad * 0.8f, hf - pad)

        // Shift paddles & Handbrake above pedals
        val auxW = wf * 0.095f
        val auxH = hf * 0.13f
        rectShiftUp.set(wf - pad - auxW, rectThrottle.top - pad - auxH, wf - pad, rectThrottle.top - pad)
        rectShiftDown.set(rectShiftUp.left - pad * 0.7f - auxW, rectThrottle.top - pad - auxH, rectShiftUp.left - pad * 0.7f, rectThrottle.top - pad)
        rectHandbrake.set(rectShiftDown.left - pad * 0.7f - auxW, rectBrake.top - pad - auxH, rectShiftDown.left - pad * 0.7f, rectBrake.top - pad)

        paintText.textSize = (hf * 0.036f).coerceIn(20f, 36f)
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)

        // Always draw compact top bar
        drawPill(canvas, rectExitBtn, "EXIT", Color.argb(210, 185, 38, 38))
        drawPill(canvas, rectModeBtn, if (menuTouchMode) "MENU TOUCH" else "DRIVE MODE",
            if (menuTouchMode) Color.argb(190, 230, 120, 25) else Color.argb(175, 35, 165, 95))
        drawPill(canvas, rectEscBtn, "ESC", Color.argb(145, 45, 52, 65))
        drawPill(canvas, rectCamBtn, "CAM", Color.argb(145, 45, 52, 65))
        drawPill(canvas, rectResetBtn, "RESET", Color.argb(145, 45, 52, 65))
        drawPill(canvas, rectKbBtn, "KB", Color.argb(145, 45, 65, 95))

        if (settings.showFps) {
            paintText.textAlign = Paint.Align.RIGHT
            paintText.color = Color.argb(220, 255, 220, 100)
            canvas.drawText(hudFpsText, width - height * 0.03f, height * 0.09f, paintText)
            paintText.textAlign = Paint.Align.CENTER
            paintText.color = Color.WHITE
        }

        if (menuTouchMode) return

        // Steering UI
        when (settings.steeringMode) {
            SteeringMode.SLIDER -> drawSteerSlider(canvas)
            SteeringMode.WHEEL -> drawSteerWheel(canvas)
            SteeringMode.TILT -> drawTiltIndicator(canvas)
            SteeringMode.BUTTONS -> {
                drawPill(canvas, rectSteerLeft, "<  LEFT", if (steerBtnLeftId != -1) Color.argb(190, 60, 150, 255) else Color.argb(120, 30, 40, 55))
                drawPill(canvas, rectSteerRight, "RIGHT  >", if (steerBtnRightId != -1) Color.argb(190, 60, 150, 255) else Color.argb(120, 30, 40, 55))
            }
        }

        // Progressive analog pedals
        drawPedal(canvas, rectThrottle, "GAS", throttleVal, Color.rgb(45, 210, 95))
        drawPedal(canvas, rectBrake, "BRAKE", brakeVal, Color.rgb(235, 65, 65))
        if (settings.showClutch) {
            drawPedal(canvas, rectClutch, "CLUTCH", clutchVal, Color.rgb(75, 160, 245))
        }

        // Shift paddles & handbrake
        drawPill(canvas, rectShiftUp, "GEAR +", if (shiftUpPointerId != -1) Color.argb(200, 255, 175, 40) else Color.argb(125, 30, 38, 50))
        drawPill(canvas, rectShiftDown, "GEAR -", if (shiftDownPointerId != -1) Color.argb(200, 255, 175, 40) else Color.argb(125, 30, 38, 50))
        drawPill(canvas, rectHandbrake, "H-BRK", if (handbrakePointerId != -1) Color.argb(200, 235, 80, 60) else Color.argb(125, 30, 38, 50))
    }

    private fun drawPill(canvas: Canvas, r: RectF, label: String, fillColor: Int) {
        paintBg.color = fillColor
        canvas.drawRoundRect(r, 16f, 16f, paintBg)
        paintStroke.color = Color.argb(170, 255, 255, 255)
        canvas.drawRoundRect(r, 16f, 16f, paintStroke)
        val ty = r.centerY() - (paintText.descent() + paintText.ascent()) / 2f
        canvas.drawText(label, r.centerX(), ty, paintText)
    }

    private fun drawPedal(canvas: Canvas, r: RectF, label: String, amount: Float, activeColor: Int) {
        paintBg.color = Color.argb(115, 22, 26, 34)
        canvas.drawRoundRect(r, 18f, 18f, paintBg)
        if (amount > 0.01f) {
            val fillH = r.height() * amount.coerceIn(0f, 1f)
            paintBg.color = Color.argb(195, Color.red(activeColor), Color.green(activeColor), Color.blue(activeColor))
            canvas.drawRoundRect(RectF(r.left + 3f, r.bottom - fillH, r.right - 3f, r.bottom - 3f), 14f, 14f, paintBg)
        }
        paintStroke.color = Color.argb(180, Color.red(activeColor), Color.green(activeColor), Color.blue(activeColor))
        canvas.drawRoundRect(r, 18f, 18f, paintStroke)
        val ty = r.centerY() - (paintText.descent() + paintText.ascent()) / 2f
        canvas.drawText(label, r.centerX(), ty, paintText)
    }

    private fun drawSteerSlider(canvas: Canvas) {
        val bar = RectF(rectSteerZone.left, rectSteerZone.centerY() - rectSteerZone.height() * 0.28f,
            rectSteerZone.right, rectSteerZone.centerY() + rectSteerZone.height() * 0.28f)
        paintBg.color = Color.argb(120, 22, 28, 38)
        canvas.drawRoundRect(bar, 24f, 24f, paintBg)
        paintStroke.color = Color.argb(160, 160, 200, 255)
        canvas.drawRoundRect(bar, 24f, 24f, paintStroke)
        // Center marker
        canvas.drawLine(bar.centerX(), bar.top + 8f, bar.centerX(), bar.bottom - 8f, paintStroke)
        // Knob
        val knobX = bar.centerX() + steerVal * (bar.width() * 0.44f)
        paintBg.color = Color.argb(220, 255, 145, 35)
        canvas.drawCircle(knobX, bar.centerY(), bar.height() * 0.44f, paintBg)
    }

    private fun drawSteerWheel(canvas: Canvas) {
        val cx = rectSteerZone.centerX()
        val cy = rectSteerZone.centerY()
        val rad = minOf(rectSteerZone.width(), rectSteerZone.height()) * 0.46f
        paintBg.color = Color.argb(90, 20, 24, 32)
        canvas.drawCircle(cx, cy, rad, paintBg)
        paintStroke.color = Color.argb(210, 230, 235, 245)
        paintStroke.strokeWidth = 10f
        canvas.drawCircle(cx, cy, rad, paintStroke)
        val ang = steerVal * 2.2f - (Math.PI / 2.0).toFloat()
        val mx = cx + cos(ang) * rad
        val my = cy + sin(ang) * rad
        paintBg.color = Color.rgb(255, 120, 20)
        canvas.drawCircle(mx, my, 14f, paintBg)
        paintStroke.strokeWidth = 3f
    }

    private fun drawTiltIndicator(canvas: Canvas) {
        val bar = RectF(rectSteerZone.left, rectSteerZone.bottom - 48f, rectSteerZone.right, rectSteerZone.bottom)
        paintBg.color = Color.argb(115, 22, 28, 38)
        canvas.drawRoundRect(bar, 14f, 14f, paintBg)
        val knobX = bar.centerX() + steerVal * (bar.width() * 0.45f)
        paintBg.color = Color.rgb(80, 200, 255)
        canvas.drawCircle(knobX, bar.centerY(), 18f, paintBg)
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        val action = event.actionMasked
        val idx = event.actionIndex
        val pid = event.getPointerId(idx)
        val x = event.getX(idx)
        val y = event.getY(idx)

        // Top HUD buttons work in BOTH menu and drive mode
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            if (rectExitBtn.contains(x, y)) {
                onExitRequested()
                return true
            }
            if (rectModeBtn.contains(x, y)) {
                menuTouchMode = !menuTouchMode
                return true
            }
            if (rectEscBtn.contains(x, y)) {
                onQuickKey(0x1B, true); postDelayed({ onQuickKey(0x1B, false) }, 140)
                return true
            }
            if (rectCamBtn.contains(x, y)) {
                onQuickKey('V'.code, true); postDelayed({ onQuickKey('V'.code, false) }, 140)
                return true
            }
            if (rectResetBtn.contains(x, y)) {
                onQuickKey(0x20, true); postDelayed({ onQuickKey(0x20, false) }, 140)
                return true
            }
            if (rectKbBtn.contains(x, y)) {
                onKeyboardRequested()
                return true
            }
        }

        // In Menu Touch Mode, forward screen touches directly as Win32 mouse events
        if (menuTouchMode) {
            val nx = (x / width.coerceAtLeast(1)).coerceIn(0f, 1f)
            val ny = (y / height.coerceAtLeast(1)).coerceIn(0f, 1f)
            when (action) {
                MotionEvent.ACTION_DOWN -> onMenuTouch(0, nx, ny)
                MotionEvent.ACTION_MOVE -> onMenuTouch(2, nx, ny)
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> onMenuTouch(1, nx, ny)
            }
            return true
        }

        // Multi-touch driving controls
        when (action) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                when {
                    settings.steeringMode == SteeringMode.BUTTONS && rectSteerLeft.contains(x, y) -> {
                        steerBtnLeftId = pid; updateButtonSteer()
                    }
                    settings.steeringMode == SteeringMode.BUTTONS && rectSteerRight.contains(x, y) -> {
                        steerBtnRightId = pid; updateButtonSteer()
                    }
                    (settings.steeringMode == SteeringMode.SLIDER || settings.steeringMode == SteeringMode.WHEEL) &&
                        rectSteerZone.contains(x, y) -> {
                        steerPointerId = pid; updateSteerFromTouch(x, y)
                    }
                    rectThrottle.contains(x, y) -> {
                        throttlePointerId = pid; throttleVal = pedalAmount(rectThrottle, y)
                    }
                    rectBrake.contains(x, y) -> {
                        brakePointerId = pid; brakeVal = pedalAmount(rectBrake, y)
                    }
                    settings.showClutch && rectClutch.contains(x, y) -> {
                        clutchPointerId = pid; clutchVal = pedalAmount(rectClutch, y)
                    }
                    rectHandbrake.contains(x, y) -> {
                        handbrakePointerId = pid; handbrakeVal = 1f; buttonsMask = buttonsMask or (1 shl 0)
                        onQuickKey('Q'.code, true)
                    }
                    rectShiftUp.contains(x, y) -> {
                        shiftUpPointerId = pid; buttonsMask = buttonsMask or (1 shl 4)
                        onQuickKey('S'.code, true)
                    }
                    rectShiftDown.contains(x, y) -> {
                        shiftDownPointerId = pid; buttonsMask = buttonsMask or (1 shl 5)
                        onQuickKey('X'.code, true)
                    }
                }
            }

            MotionEvent.ACTION_MOVE -> {
                for (i in 0 until event.pointerCount) {
                    val p = event.getPointerId(i)
                    val px = event.getX(i)
                    val py = event.getY(i)
                    when (p) {
                        steerPointerId -> updateSteerFromTouch(px, py)
                        throttlePointerId -> throttleVal = pedalAmount(rectThrottle, py)
                        brakePointerId -> brakeVal = pedalAmount(rectBrake, py)
                        clutchPointerId -> clutchVal = pedalAmount(rectClutch, py)
                    }
                }
            }

            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_CANCEL -> {
                if (pid == steerPointerId || action == MotionEvent.ACTION_CANCEL) {
                    steerPointerId = -1; steerVal = 0f
                }
                if (pid == steerBtnLeftId || action == MotionEvent.ACTION_CANCEL) {
                    steerBtnLeftId = -1; updateButtonSteer()
                }
                if (pid == steerBtnRightId || action == MotionEvent.ACTION_CANCEL) {
                    steerBtnRightId = -1; updateButtonSteer()
                }
                if (pid == throttlePointerId || action == MotionEvent.ACTION_CANCEL) {
                    throttlePointerId = -1; throttleVal = 0f
                }
                if (pid == brakePointerId || action == MotionEvent.ACTION_CANCEL) {
                    brakePointerId = -1; brakeVal = 0f
                }
                if (pid == clutchPointerId || action == MotionEvent.ACTION_CANCEL) {
                    clutchPointerId = -1; clutchVal = 0f
                }
                if (pid == handbrakePointerId || action == MotionEvent.ACTION_CANCEL) {
                    handbrakePointerId = -1; handbrakeVal = 0f; buttonsMask = buttonsMask and (1 shl 0).inv()
                    onQuickKey('Q'.code, false)
                }
                if (pid == shiftUpPointerId || action == MotionEvent.ACTION_CANCEL) {
                    shiftUpPointerId = -1; buttonsMask = buttonsMask and (1 shl 4).inv()
                    onQuickKey('S'.code, false)
                }
                if (pid == shiftDownPointerId || action == MotionEvent.ACTION_CANCEL) {
                    shiftDownPointerId = -1; buttonsMask = buttonsMask and (1 shl 5).inv()
                    onQuickKey('X'.code, false)
                }
            }
        }

        emitControls()
        invalidate()
        return true
    }

    private fun updateButtonSteer() {
        steerVal = when {
            steerBtnLeftId != -1 && steerBtnRightId == -1 -> -0.85f
            steerBtnRightId != -1 && steerBtnLeftId == -1 -> 0.85f
            else -> 0f
        }
    }

    private fun updateSteerFromTouch(x: Float, y: Float) {
        steerVal = if (settings.steeringMode == SteeringMode.WHEEL) {
            val ang = atan2((y - rectSteerZone.centerY()).toDouble(), (x - rectSteerZone.centerX()).toDouble()).toFloat()
            val rel = ((ang + (Math.PI / 2.0).toFloat()) / 1.5f) * settings.steerSensitivity
            applyCurve(rel)
        } else {
            val raw = ((x - rectSteerZone.centerX()) / (rectSteerZone.width() * 0.44f)) * settings.steerSensitivity
            applyCurve(raw)
        }
    }

    private fun pedalAmount(r: RectF, y: Float): Float {
        // Bottom 15% = gentle start, top 85% = progressive 0..100% analog pedal!
        val norm = (r.bottom - y) / (r.height() * 0.88f)
        return norm.coerceIn(0.08f, 1.0f)
    }
}
