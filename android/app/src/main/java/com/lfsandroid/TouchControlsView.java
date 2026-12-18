package com.lfsandroid;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.MotionEvent;
import android.view.View;

public final class TouchControlsView extends View {
    public interface ControlsCallback {
        void onControlsChanged(float steer, float throttle, float brake, float clutch, float handbrake, int buttons);
    }

    public interface MenuTouchCallback {
        void onMenuTouch(int action, float normX, float normY);
    }

    public interface QuickKeyCallback {
        void onQuickKey(int vk, boolean down);
    }

    private final SettingsStore settings;
    private final ControlsCallback onControlsChanged;
    private final MenuTouchCallback onMenuTouch;
    private final QuickKeyCallback onQuickKey;
    private final Runnable onQuickMenuRequested;
    private final Runnable onKeyboardRequested;

    private boolean menuTouchMode = true;
    private String hudFpsText = "";
    private String hudDriveBadge = "";
    private String loadingBannerText = "";

    private float steerVal = 0f;
    private float throttleVal = 0f;
    private float brakeVal = 0f;
    private float clutchVal = 0f;
    private float handbrakeVal = 0f;
    private int buttonsMask = 0;

    private float wheelLastAngle = 0f;
    private float wheelAccumRad = 0f;
    private boolean wheelSpringActive = false;
    private float btnSteerTarget = 0f;

    private int steerPointerId = -1;
    private int throttlePointerId = -1;
    private int brakePointerId = -1;
    private int clutchPointerId = -1;
    private int handbrakePointerId = -1;
    private int shiftUpPointerId = -1;
    private int shiftDownPointerId = -1;
    private int steerBtnLeftId = -1;
    private int steerBtnRightId = -1;
    private int menuPointerId = -1;

    private final RectF rectMenuDrawer = new RectF();
    private final RectF rectEscBtn = new RectF();
    private final RectF rectCamBtn = new RectF();
    private final RectF rectKbBtn = new RectF();

    private final RectF rectSteerZone = new RectF();
    private final RectF rectSteerLeft = new RectF();
    private final RectF rectSteerRight = new RectF();
    private final RectF rectThrottle = new RectF();
    private final RectF rectBrake = new RectF();
    private final RectF rectClutch = new RectF();
    private final RectF rectHandbrake = new RectF();
    private final RectF rectShiftUp = new RectF();
    private final RectF rectShiftDown = new RectF();

    private final Paint paintBg = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint paintStroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint paintText = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint paintSubText = new Paint(Paint.ANTI_ALIAS_FLAG);

    private final Runnable animTick = new Runnable() {
        @Override
        public void run() {
            boolean keepGoing = false;
            if (!menuTouchMode) {
                if (settings.getSteeringMode() == SteeringMode.BUTTONS) {
                    float diff = btnSteerTarget - steerVal;
                    if (Math.abs(diff) > 0.01f) {
                        steerVal += diff * 0.28f;
                        keepGoing = true;
                    } else {
                        steerVal = btnSteerTarget;
                    }
                    emitControls();
                } else if (wheelSpringActive && steerPointerId == -1) {
                    steerVal *= 0.72f;
                    wheelAccumRad *= 0.72f;
                    if (Math.abs(steerVal) < 0.01f) {
                        steerVal = 0f;
                        wheelAccumRad = 0f;
                        wheelSpringActive = false;
                    } else {
                        keepGoing = true;
                    }
                    emitControls();
                }
            } else {
                wheelSpringActive = false;
            }
            invalidate();
            if (keepGoing) {
                postOnAnimation(this);
            }
        }
    };

    public TouchControlsView(
            Context context,
            SettingsStore settings,
            ControlsCallback onControlsChanged,
            MenuTouchCallback onMenuTouch,
            QuickKeyCallback onQuickKey,
            Runnable onQuickMenuRequested,
            Runnable onKeyboardRequested
    ) {
        super(context);
        this.settings = settings;
        this.onControlsChanged = onControlsChanged;
        this.onMenuTouch = onMenuTouch;
        this.onQuickKey = onQuickKey;
        this.onQuickMenuRequested = onQuickMenuRequested;
        this.onKeyboardRequested = onKeyboardRequested;

        paintBg.setStyle(Paint.Style.FILL);
        paintStroke.setStyle(Paint.Style.STROKE);
        paintStroke.setStrokeWidth(3f);

        paintText.setColor(Color.WHITE);
        paintText.setTextAlign(Paint.Align.CENTER);
        paintText.setTextSize(28f);
        paintText.setFakeBoldText(true);

        paintSubText.setColor(Color.argb(210, 200, 212, 228));
        paintSubText.setTextAlign(Paint.Align.CENTER);
        paintSubText.setTextSize(20f);
    }

    public boolean isMenuTouchMode() {
        return menuTouchMode;
    }

    public void setMenuTouchMode(boolean value) {
        if (menuTouchMode == value) return;
        menuTouchMode = value;
        resetAllDrivingInputs();
        invalidate();
    }

    public void setHudFpsText(String value) {
        String v = value != null ? value : "";
        if (!hudFpsText.equals(v)) {
            hudFpsText = v;
            postInvalidate();
        }
    }

    public void setHudDriveBadge(String value) {
        String v = value != null ? value : "";
        if (!hudDriveBadge.equals(v)) {
            hudDriveBadge = v;
            postInvalidate();
        }
    }

    public void setLoadingBannerText(String value) {
        String v = value != null ? value : "";
        if (!loadingBannerText.equals(v)) {
            loadingBannerText = v;
            postInvalidate();
        }
    }

    public void relayoutControls() {
        if (getWidth() > 0 && getHeight() > 0) {
            computeLayout(getWidth(), getHeight());
            invalidate();
        }
    }

    public void resetAllDrivingInputs() {
        steerPointerId = -1;
        throttlePointerId = -1;
        brakePointerId = -1;
        clutchPointerId = -1;
        handbrakePointerId = -1;
        shiftUpPointerId = -1;
        shiftDownPointerId = -1;
        steerBtnLeftId = -1;
        steerBtnRightId = -1;
        steerVal = 0f;
        wheelAccumRad = 0f;
        wheelSpringActive = false;
        btnSteerTarget = 0f;
        throttleVal = 0f;
        brakeVal = 0f;
        clutchVal = 0f;
        handbrakeVal = 0f;
        buttonsMask = 0;
        emitControls();
    }

    public void updateTiltSteer(float filteredTilt) {
        if (settings.getSteeringMode() == SteeringMode.TILT && !menuTouchMode) {
            float dz = settings.getTiltDeadzone();
            float mag = Math.abs(filteredTilt);
            float shaped;
            if (mag <= dz) {
                shaped = 0f;
            } else {
                shaped = Math.signum(filteredTilt) * ((mag - dz) / Math.max(0.1f, 1f - dz));
            }
            steerVal = applyCurve(shaped * settings.getSteerSensitivity());
            emitControls();
            postInvalidate();
        }
    }

    private float applyCurve(float v) {
        float c = clamp(v, -1f, 1f);
        float gamma = clamp(settings.getSteerGamma(), 0.8f, 2.2f);
        return Math.signum(c) * (float) Math.pow(Math.abs(c), gamma);
    }

    private void emitControls() {
        onControlsChanged.onControlsChanged(steerVal, throttleVal, brakeVal, clutchVal, handbrakeVal, buttonsMask);
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        computeLayout(w, h);
    }

    private void computeLayout(int w, int h) {
        float wf = w;
        float hf = h;
        float sc = settings.getControlScale();
        float pad = hf * 0.032f;
        float bottomMargin = settings.getControlLayout() == ControlLayout.RAISED ? hf * 0.095f : pad;
        float topH = clamp(hf * 0.092f, 48f, 88f);
        float gap = pad * 0.65f;

        float sqW = topH * 1.15f;
        rectMenuDrawer.set(pad, pad, pad + sqW, pad + topH);
        rectEscBtn.set(rectMenuDrawer.right + gap, pad, rectMenuDrawer.right + gap + sqW * 1.15f, pad + topH);
        rectCamBtn.set(rectEscBtn.right + gap, pad, rectEscBtn.right + gap + sqW * 1.15f, pad + topH);
        rectKbBtn.set(rectCamBtn.right + gap, pad, rectCamBtn.right + gap + sqW * 1.05f, pad + topH);

        boolean mirrored = settings.getControlLayout() == ControlLayout.MIRRORED;
        float steerW = clamp(wf * 0.30f * sc, wf * 0.22f, wf * 0.42f);
        float steerH = clamp(hf * 0.42f * sc, hf * 0.30f, hf * 0.54f);

        float pedalW = clamp(wf * 0.105f * sc, wf * 0.08f, wf * 0.15f);
        float pedalH = clamp(hf * 0.43f * sc, hf * 0.32f, hf * 0.56f);
        float pedalGap = pad * 0.85f;

        float auxW = clamp(wf * 0.088f * sc, wf * 0.07f, wf * 0.13f);
        float auxH = clamp(hf * 0.125f * sc, hf * 0.095f, hf * 0.16f);

        if (!mirrored) {
            rectSteerZone.set(pad, hf - bottomMargin - steerH, pad + steerW, hf - bottomMargin);
            rectSteerLeft.set(pad, hf - bottomMargin - steerH * 0.62f, pad + steerW * 0.47f, hf - bottomMargin);
            rectSteerRight.set(pad + steerW * 0.53f, hf - bottomMargin - steerH * 0.62f, pad + steerW, hf - bottomMargin);

            rectThrottle.set(wf - pad - pedalW, hf - bottomMargin - pedalH, wf - pad, hf - bottomMargin);
            rectBrake.set(rectThrottle.left - pedalGap - pedalW, hf - bottomMargin - pedalH * 0.86f, rectThrottle.left - pedalGap, hf - bottomMargin);
            rectClutch.set(rectBrake.left - pedalGap - pedalW * 0.85f, hf - bottomMargin - pedalH * 0.68f, rectBrake.left - pedalGap, hf - bottomMargin);

            rectShiftUp.set(wf - pad - auxW, rectThrottle.top - gap - auxH, wf - pad, rectThrottle.top - gap);
            rectShiftDown.set(rectShiftUp.left - gap - auxW, rectThrottle.top - gap - auxH, rectShiftUp.left - gap, rectThrottle.top - gap);
            rectHandbrake.set(rectShiftDown.left - gap - auxW, rectBrake.top - gap - auxH, rectShiftDown.left - gap, rectBrake.top - gap);
        } else {
            rectSteerZone.set(wf - pad - steerW, hf - bottomMargin - steerH, wf - pad, hf - bottomMargin);
            rectSteerLeft.set(rectSteerZone.left, hf - bottomMargin - steerH * 0.62f, rectSteerZone.left + steerW * 0.47f, hf - bottomMargin);
            rectSteerRight.set(rectSteerZone.left + steerW * 0.53f, hf - bottomMargin - steerH * 0.62f, rectSteerZone.right, hf - bottomMargin);

            rectThrottle.set(pad, hf - bottomMargin - pedalH, pad + pedalW, hf - bottomMargin);
            rectBrake.set(rectThrottle.right + pedalGap, hf - bottomMargin - pedalH * 0.86f, rectThrottle.right + pedalGap + pedalW, hf - bottomMargin);
            rectClutch.set(rectBrake.right + pedalGap, hf - bottomMargin - pedalH * 0.68f, rectBrake.right + pedalGap + pedalW * 0.85f, hf - bottomMargin);

            rectShiftUp.set(pad, rectThrottle.top - gap - auxH, pad + auxW, rectThrottle.top - gap);
            rectShiftDown.set(rectShiftUp.right + gap, rectThrottle.top - gap - auxH, rectShiftUp.right + gap + auxW, rectThrottle.top - gap);
            rectHandbrake.set(rectShiftDown.right + gap, rectBrake.top - gap - auxH, rectShiftDown.right + gap + auxW, rectBrake.top - gap);
        }

        paintText.setTextSize(clamp(hf * 0.034f, 18f, 34f));
        paintSubText.setTextSize(clamp(hf * 0.026f, 14f, 24f));
    }

    private int alphaOf(int baseAlpha) {
        return Math.max(35, Math.min(255, (int) (baseAlpha * settings.getControlOpacity())));
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);

        drawGlassPill(canvas, rectMenuDrawer, "☰", Color.argb(170, 20, 28, 40), Color.argb(170, 245, 158, 11));
        drawGlassPill(canvas, rectEscBtn, menuTouchMode ? "ESC" : "⏸", Color.argb(155, 20, 28, 40), Color.argb(135, 180, 196, 218));
        if (!menuTouchMode) {
            drawGlassPill(canvas, rectCamBtn, "CAM", Color.argb(145, 20, 28, 40), Color.argb(135, 180, 196, 218));
        } else {
            drawGlassPill(canvas, rectKbBtn, "KB", Color.argb(165, 26, 46, 72), Color.argb(170, 56, 189, 248));
        }

        String badgeText;
        if (!menuTouchMode && !hudDriveBadge.isEmpty()) {
            badgeText = (settings.isShowFps() && !hudFpsText.isEmpty())
                    ? (hudDriveBadge + "  •  " + hudFpsText)
                    : hudDriveBadge;
        } else if (settings.isShowFps() && !hudFpsText.isEmpty()) {
            badgeText = hudFpsText;
        } else {
            badgeText = "";
        }

        if (!badgeText.isEmpty()) {
            float tw = paintSubText.measureText(badgeText);
            float padH = 22f;
            RectF r = new RectF(
                    getWidth() - getHeight() * 0.032f - tw - padH * 2f,
                    rectMenuDrawer.top,
                    getWidth() - getHeight() * 0.032f,
                    rectMenuDrawer.top + rectMenuDrawer.height() * 0.85f
            );
            paintBg.setColor(Color.argb(150, 11, 15, 23));
            canvas.drawRoundRect(r, 14f, 14f, paintBg);
            paintStroke.setStrokeWidth(2f);
            paintStroke.setColor(Color.argb(120, 70, 92, 120));
            canvas.drawRoundRect(r, 14f, 14f, paintStroke);
            paintSubText.setColor(Color.argb(235, 245, 210, 120));
            float ty = r.centerY() - (paintSubText.descent() + paintSubText.ascent()) / 2f;
            canvas.drawText(badgeText, r.centerX(), ty, paintSubText);
        }

        if (!loadingBannerText.isEmpty()) {
            float bw = clamp(getWidth() * 0.46f, 280f, 560f);
            float bh = clamp(getHeight() * 0.095f, 48f, 76f);
            RectF br = new RectF(
                    (getWidth() - bw) / 2f,
                    getHeight() - bh - getHeight() * 0.045f,
                    (getWidth() + bw) / 2f,
                    getHeight() - getHeight() * 0.045f
            );
            paintBg.setColor(Color.argb(205, 11, 15, 23));
            canvas.drawRoundRect(br, 18f, 18f, paintBg);
            paintStroke.setStrokeWidth(2.5f);
            paintStroke.setColor(Color.argb(180, 245, 158, 11));
            canvas.drawRoundRect(br, 18f, 18f, paintStroke);
            paintSubText.setColor(Color.WHITE);
            float ty = br.centerY() - (paintSubText.descent() + paintSubText.ascent()) / 2f;
            canvas.drawText(loadingBannerText, br.centerX(), ty, paintSubText);
        }

        if (menuTouchMode) return;

        switch (settings.getSteeringMode()) {
            case WHEEL:
                drawSteerWheel(canvas);
                break;
            case SLIDER:
                drawSteerSlider(canvas);
                break;
            case TILT:
                drawTiltIndicator(canvas);
                break;
            case BUTTONS:
                drawGlassPill(canvas, rectSteerLeft, "◀",
                        steerBtnLeftId != -1 ? Color.argb(alphaOf(205), 245, 158, 11) : Color.argb(alphaOf(130), 18, 24, 34),
                        Color.argb(alphaOf(180), 210, 224, 242));
                drawGlassPill(canvas, rectSteerRight, "▶",
                        steerBtnRightId != -1 ? Color.argb(alphaOf(205), 245, 158, 11) : Color.argb(alphaOf(130), 18, 24, 34),
                        Color.argb(alphaOf(180), 210, 224, 242));
                break;
        }

        drawPedal(canvas, rectThrottle, "GAS", throttleVal, Color.rgb(34, 197, 94));
        drawPedal(canvas, rectBrake, "BRK", brakeVal, Color.rgb(239, 68, 68));
        if (settings.isShowClutch()) {
            drawPedal(canvas, rectClutch, "CLU", clutchVal, Color.rgb(56, 189, 248));
        }

        drawGlassPill(canvas, rectHandbrake, "H-BRK",
                handbrakePointerId != -1 ? Color.argb(alphaOf(215), 239, 68, 68) : Color.argb(alphaOf(135), 22, 28, 38),
                handbrakePointerId != -1 ? Color.rgb(255, 180, 180) : Color.argb(alphaOf(175), 239, 100, 100));

        boolean manual = settings.getGearboxMode() == GearboxMode.MANUAL;
        drawGlassPill(canvas, rectShiftUp, manual ? "GEAR +" : "D / +",
                shiftUpPointerId != -1 ? Color.argb(alphaOf(220), 245, 158, 11) : Color.argb(alphaOf(manual ? 140 : 105), 22, 28, 38),
                Color.argb(alphaOf(manual ? 185 : 130), 245, 180, 65));
        drawGlassPill(canvas, rectShiftDown, manual ? "GEAR -" : "R / -",
                shiftDownPointerId != -1 ? Color.argb(alphaOf(220), 245, 158, 11) : Color.argb(alphaOf(manual ? 140 : 105), 22, 28, 38),
                Color.argb(alphaOf(manual ? 185 : 130), 245, 180, 65));
    }

    private void drawGlassPill(Canvas canvas, RectF r, String label, int fillColor, int borderColor) {
        paintBg.setColor(fillColor);
        canvas.drawRoundRect(r, 14f, 14f, paintBg);
        paintStroke.setStrokeWidth(2.5f);
        paintStroke.setColor(borderColor);
        canvas.drawRoundRect(r, 14f, 14f, paintStroke);
        paintText.setColor(Color.WHITE);
        float ty = r.centerY() - (paintText.descent() + paintText.ascent()) / 2f;
        canvas.drawText(label, r.centerX(), ty, paintText);
    }

    private void drawPedal(Canvas canvas, RectF r, String label, float amount, int activeColor) {
        paintBg.setColor(Color.argb(alphaOf(130), 14, 19, 28));
        canvas.drawRoundRect(r, 18f, 18f, paintBg);
        if (amount > 0.01f) {
            float fillH = (r.height() - 6f) * clamp(amount, 0f, 1f);
            paintBg.setColor(Color.argb(alphaOf(200), Color.red(activeColor), Color.green(activeColor), Color.blue(activeColor)));
            canvas.drawRoundRect(new RectF(r.left + 3f, r.bottom - 3f - fillH, r.right - 3f, r.bottom - 3f), 14f, 14f, paintBg);
        }
        paintStroke.setStrokeWidth(3f);
        paintStroke.setColor(Color.argb(alphaOf(195), Color.red(activeColor), Color.green(activeColor), Color.blue(activeColor)));
        canvas.drawRoundRect(r, 18f, 18f, paintStroke);
        paintText.setColor(Color.argb(alphaOf(245), 255, 255, 255));
        float ty = r.centerY() - (paintText.descent() + paintText.ascent()) / 2f;
        canvas.drawText(label, r.centerX(), ty, paintText);
    }

    private void drawSteerSlider(Canvas canvas) {
        RectF bar = new RectF(
                rectSteerZone.left,
                rectSteerZone.bottom - rectSteerZone.height() * 0.56f,
                rectSteerZone.right,
                rectSteerZone.bottom - rectSteerZone.height() * 0.08f
        );
        paintBg.setColor(Color.argb(alphaOf(135), 14, 19, 28));
        canvas.drawRoundRect(bar, 24f, 24f, paintBg);
        if (Math.abs(steerVal) > 0.02f) {
            float cx = bar.centerX();
            float tx = cx + steerVal * (bar.width() * 0.45f);
            RectF fill = new RectF(Math.min(cx, tx), bar.top + 5f, Math.max(cx, tx), bar.bottom - 5f);
            paintBg.setColor(Color.argb(alphaOf(155), 245, 158, 11));
            canvas.drawRoundRect(fill, 14f, 14f, paintBg);
        }
        paintStroke.setStrokeWidth(3f);
        paintStroke.setColor(Color.argb(alphaOf(175), 170, 195, 225));
        canvas.drawRoundRect(bar, 24f, 24f, paintStroke);
        canvas.drawLine(bar.centerX(), bar.top + 8f, bar.centerX(), bar.bottom - 8f, paintStroke);

        float knobX = bar.centerX() + steerVal * (bar.width() * 0.44f);
        paintBg.setColor(Color.argb(alphaOf(235), 245, 158, 11));
        canvas.drawCircle(knobX, bar.centerY(), bar.height() * 0.42f, paintBg);
        paintStroke.setColor(Color.argb(alphaOf(220), 255, 255, 255));
        canvas.drawCircle(knobX, bar.centerY(), bar.height() * 0.42f, paintStroke);
    }

    private void drawSteerWheel(Canvas canvas) {
        float cx = rectSteerZone.centerX();
        float cy = rectSteerZone.centerY() + rectSteerZone.height() * 0.06f;
        float rad = Math.min(rectSteerZone.width(), rectSteerZone.height()) * 0.44f;

        paintBg.setColor(Color.argb(alphaOf(95), 14, 19, 28));
        canvas.drawCircle(cx, cy, rad, paintBg);

        float rotDeg = steerVal * 135f;
        canvas.save();
        canvas.rotate(rotDeg, cx, cy);

        paintStroke.setStrokeWidth(rad * 0.14f);
        paintStroke.setColor(Color.argb(alphaOf(165), 150, 165, 185));
        canvas.drawLine(cx - rad * 0.85f, cy, cx + rad * 0.85f, cy, paintStroke);
        canvas.drawLine(cx, cy, cx, cy + rad * 0.85f, paintStroke);

        paintStroke.setStrokeWidth(rad * 0.15f);
        paintStroke.setColor(steerPointerId != -1
                ? Color.argb(alphaOf(225), 235, 242, 252)
                : Color.argb(alphaOf(185), 195, 208, 224));
        canvas.drawCircle(cx, cy, rad, paintStroke);

        paintBg.setColor(Color.argb(alphaOf(245), 245, 158, 11));
        canvas.drawRoundRect(new RectF(cx - rad * 0.10f, cy - rad - rad * 0.09f, cx + rad * 0.10f, cy - rad + rad * 0.09f), 6f, 6f, paintBg);

        paintBg.setColor(Color.argb(alphaOf(220), 22, 30, 42));
        canvas.drawCircle(cx, cy, rad * 0.24f, paintBg);
        paintStroke.setStrokeWidth(3f);
        paintStroke.setColor(Color.argb(alphaOf(200), 245, 158, 11));
        canvas.drawCircle(cx, cy, rad * 0.24f, paintStroke);

        canvas.restore();
        paintStroke.setStrokeWidth(3f);
    }

    private void drawTiltIndicator(Canvas canvas) {
        RectF bar = new RectF(rectSteerZone.left, rectSteerZone.bottom - 38f, rectSteerZone.right * 0.88f, rectSteerZone.bottom);
        paintBg.setColor(Color.argb(alphaOf(125), 14, 19, 28));
        canvas.drawRoundRect(bar, 12f, 12f, paintBg);
        paintStroke.setStrokeWidth(2f);
        paintStroke.setColor(Color.argb(alphaOf(140), 120, 155, 195));
        canvas.drawRoundRect(bar, 12f, 12f, paintStroke);
        canvas.drawLine(bar.centerX(), bar.top + 4f, bar.centerX(), bar.bottom - 4f, paintStroke);
        float knobX = bar.centerX() + steerVal * (bar.width() * 0.45f);
        paintBg.setColor(Color.argb(alphaOf(235), 56, 189, 248));
        canvas.drawCircle(knobX, bar.centerY(), 14f, paintBg);
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        int action = event.getActionMasked();
        int idx = event.getActionIndex();
        int pid = event.getPointerId(idx);
        float x = event.getX(idx);
        float y = event.getY(idx);

        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            if (rectMenuDrawer.contains(x, y)) {
                onQuickMenuRequested.run();
                return true;
            }
            if (rectEscBtn.contains(x, y)) {
                onQuickKey.onQuickKey(0x1B, true);
                postDelayed(() -> onQuickKey.onQuickKey(0x1B, false), 140);
                return true;
            }
            if (!menuTouchMode && rectCamBtn.contains(x, y)) {
                onQuickKey.onQuickKey('V', true);
                postDelayed(() -> onQuickKey.onQuickKey('V', false), 140);
                return true;
            }
            if (menuTouchMode && rectKbBtn.contains(x, y)) {
                onKeyboardRequested.run();
                return true;
            }
        }

        if (menuTouchMode) {
            int w = Math.max(1, getWidth());
            int h = Math.max(1, getHeight());
            switch (action) {
                case MotionEvent.ACTION_DOWN:
                    menuPointerId = pid;
                    onMenuTouch.onMenuTouch(0, clamp(x / w, 0f, 1f), clamp(y / h, 0f, 1f));
                    break;
                case MotionEvent.ACTION_MOVE: {
                    int mIdx = event.findPointerIndex(menuPointerId);
                    if (mIdx >= 0) {
                        onMenuTouch.onMenuTouch(2,
                                clamp(event.getX(mIdx) / w, 0f, 1f),
                                clamp(event.getY(mIdx) / h, 0f, 1f));
                    }
                    break;
                }
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_POINTER_UP:
                case MotionEvent.ACTION_CANCEL:
                    if (pid == menuPointerId || action == MotionEvent.ACTION_CANCEL) {
                        menuPointerId = -1;
                        onMenuTouch.onMenuTouch(1, clamp(x / w, 0f, 1f), clamp(y / h, 0f, 1f));
                    }
                    break;
            }
            return true;
        }

        SteeringMode sm = settings.getSteeringMode();
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                if (sm == SteeringMode.BUTTONS && rectSteerLeft.contains(x, y)) {
                    steerBtnLeftId = pid;
                    updateButtonSteer();
                } else if (sm == SteeringMode.BUTTONS && rectSteerRight.contains(x, y)) {
                    steerBtnRightId = pid;
                    updateButtonSteer();
                } else if (sm == SteeringMode.WHEEL && rectSteerZone.contains(x, y) && steerPointerId == -1) {
                    steerPointerId = pid;
                    wheelSpringActive = false;
                    wheelLastAngle = wheelTouchAngle(x, y);
                } else if (sm == SteeringMode.SLIDER && rectSteerZone.contains(x, y) && steerPointerId == -1) {
                    steerPointerId = pid;
                    wheelSpringActive = false;
                    updateSliderSteer(x);
                } else if (rectThrottle.contains(x, y) && throttlePointerId == -1) {
                    throttlePointerId = pid;
                    throttleVal = pedalAmount(rectThrottle, y);
                } else if (rectBrake.contains(x, y) && brakePointerId == -1) {
                    brakePointerId = pid;
                    brakeVal = pedalAmount(rectBrake, y);
                } else if (settings.isShowClutch() && rectClutch.contains(x, y) && clutchPointerId == -1) {
                    clutchPointerId = pid;
                    clutchVal = pedalAmount(rectClutch, y);
                } else if (rectHandbrake.contains(x, y) && handbrakePointerId == -1) {
                    handbrakePointerId = pid;
                    handbrakeVal = 1f;
                    buttonsMask |= (1 << 0);
                } else if (rectShiftUp.contains(x, y) && shiftUpPointerId == -1) {
                    shiftUpPointerId = pid;
                    buttonsMask |= (1 << 4);
                } else if (rectShiftDown.contains(x, y) && shiftDownPointerId == -1) {
                    shiftDownPointerId = pid;
                    buttonsMask |= (1 << 5);
                }
                break;

            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < event.getPointerCount(); i++) {
                    int p = event.getPointerId(i);
                    float px = event.getX(i);
                    float py = event.getY(i);
                    if (p == steerPointerId) {
                        if (sm == SteeringMode.WHEEL) updateWheelSteer(px, py);
                        else if (sm == SteeringMode.SLIDER) updateSliderSteer(px);
                    } else if (p == throttlePointerId) {
                        throttleVal = pedalAmount(rectThrottle, py);
                    } else if (p == brakePointerId) {
                        brakeVal = pedalAmount(rectBrake, py);
                    } else if (p == clutchPointerId) {
                        clutchVal = pedalAmount(rectClutch, py);
                    }
                }
                break;

            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL: {
                boolean cancelAll = (action == MotionEvent.ACTION_CANCEL);
                if (pid == steerPointerId || cancelAll) {
                    steerPointerId = -1;
                    if (sm == SteeringMode.WHEEL || sm == SteeringMode.SLIDER) {
                        wheelSpringActive = true;
                        removeCallbacks(animTick);
                        postOnAnimation(animTick);
                    } else {
                        steerVal = 0f;
                    }
                }
                if (pid == steerBtnLeftId || cancelAll) {
                    steerBtnLeftId = -1;
                    updateButtonSteer();
                }
                if (pid == steerBtnRightId || cancelAll) {
                    steerBtnRightId = -1;
                    updateButtonSteer();
                }
                if (pid == throttlePointerId || cancelAll) {
                    throttlePointerId = -1;
                    throttleVal = 0f;
                }
                if (pid == brakePointerId || cancelAll) {
                    brakePointerId = -1;
                    brakeVal = 0f;
                }
                if (pid == clutchPointerId || cancelAll) {
                    clutchPointerId = -1;
                    clutchVal = 0f;
                }
                if (pid == handbrakePointerId || cancelAll) {
                    handbrakePointerId = -1;
                    handbrakeVal = 0f;
                    buttonsMask &= ~(1 << 0);
                }
                if (pid == shiftUpPointerId || cancelAll) {
                    shiftUpPointerId = -1;
                    buttonsMask &= ~(1 << 4);
                }
                if (pid == shiftDownPointerId || cancelAll) {
                    shiftDownPointerId = -1;
                    buttonsMask &= ~(1 << 5);
                }
                break;
            }
        }

        emitControls();
        invalidate();
        return true;
    }

    private void updateButtonSteer() {
        float sens = Math.min(1.08f, settings.getSteerSensitivity());
        float raw;
        if (steerBtnLeftId != -1 && steerBtnRightId == -1) raw = -0.92f * sens;
        else if (steerBtnRightId != -1 && steerBtnLeftId == -1) raw = 0.92f * sens;
        else raw = 0f;
        btnSteerTarget = clamp(raw, -1f, 1f);
        removeCallbacks(animTick);
        postOnAnimation(animTick);
    }

    private float wheelTouchAngle(float x, float y) {
        float cx = rectSteerZone.centerX();
        float cy = rectSteerZone.centerY() + rectSteerZone.height() * 0.06f;
        return (float) Math.atan2(y - cy, x - cx);
    }

    private void updateWheelSteer(float x, float y) {
        float ang = wheelTouchAngle(x, y);
        float delta = ang - wheelLastAngle;
        while (delta > Math.PI) delta -= (float) (2.0 * Math.PI);
        while (delta < -Math.PI) delta += (float) (2.0 * Math.PI);
        wheelLastAngle = ang;
        float cx = rectSteerZone.centerX();
        float cy = rectSteerZone.centerY() + rectSteerZone.height() * 0.06f;
        float dist2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
        if (dist2 > 144f) {
            float maxRad = 2.1f;
            wheelAccumRad = clamp(wheelAccumRad + delta * settings.getSteerSensitivity(), -maxRad, maxRad);
            steerVal = applyCurve(wheelAccumRad / maxRad);
        }
    }

    private void updateSliderSteer(float x) {
        float raw = ((x - rectSteerZone.centerX()) / (rectSteerZone.width() * 0.44f)) * settings.getSteerSensitivity();
        steerVal = applyCurve(raw);
    }

    private float pedalAmount(RectF r, float y) {
        float norm = clamp((r.bottom - y) / (r.height() * 0.55f), 0f, 1f);
        return clamp(0.18f + norm * 0.82f, 0.18f, 1.0f);
    }

    private static float clamp(float v, float min, float max) {
        return Math.max(min, Math.min(max, v));
    }
}
