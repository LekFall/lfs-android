package com.lfsandroid;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ComponentCallbacks2;
import android.content.Context;
import android.graphics.Color;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Display;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

public final class GameActivity extends Activity
        implements SurfaceHolder.Callback, SensorEventListener, LfsNative.Listener, GameSessionService.CloseListener {

    private interface FloatConsumer {
        void accept(float v);
    }

    private SettingsStore settings;
    private SurfaceView surfaceView;
    private TouchControlsView controlsView;
    private SensorManager sensorManager;
    private Sensor accelSensor;

    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private volatile boolean started = false;
    private volatile boolean exiting = false;
    private volatile boolean surfaceValid = false;

    private float tiltFiltered = 0f;
    private float tiltZeroOffset = 0f;
    private float lastRawTilt = 0f;
    private Boolean manualHudOverride = null;

    private final Runnable hudUpdater = new Runnable() {
        @Override
        public void run() {
            if (started && !exiting) {
                float fps = LfsNative.nativeGetFps();
                int frames = LfsNative.nativeGetFrames();
                int stall = LfsNative.nativeGetStallSeconds();
                int phase = LfsNative.nativeGetPhase();
                boolean driving = LfsNative.nativeIsDrivingMode();

                if (settings.isAutoSwitchHud() && manualHudOverride == null) {
                    boolean wantMenu = !driving;
                    if (controlsView.isMenuTouchMode() != wantMenu) {
                        controlsView.setMenuTouchMode(wantMenu);
                    }
                }

                if (driving) {
                    controlsView.setLoadingBannerText("");
                } else if (phase == 0 && frames == 0) {
                    controlsView.setLoadingBannerText("Initializing Live for Speed engine...");
                } else if (phase == 1 && frames >= 2 && frames <= 195) {
                    controlsView.setLoadingBannerText("Loading track, shaders & textures... (#" + frames + ")");
                } else {
                    controlsView.setLoadingBannerText("");
                }

                if (stall >= 3) {
                    controlsView.setHudFpsText(String.format(Locale.US, "STALL %ds", stall));
                } else {
                    controlsView.setHudFpsText(String.format(Locale.US, "%.0f FPS", fps));
                }

                if (driving) {
                    int spd = Math.max(0, (int) LfsNative.nativeGetSpeedKmh());
                    int g = LfsNative.nativeGetGear();
                    String gearStr;
                    if (g == 0) gearStr = "R";
                    else if (g == 1) gearStr = "N";
                    else gearStr = Integer.toString(g - 1);
                    controlsView.setHudDriveBadge(gearStr + "  |  " + spd + " km/h");
                } else {
                    controlsView.setHudDriveBadge("");
                }

                uiHandler.postDelayed(this, 120);
            }
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        settings = new SettingsStore(this);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        LfsNative.listener = this;
        GameSessionService.addCloseListener(this);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        surfaceView = new SurfaceView(this);
        surfaceView.getHolder().addCallback(this);

        final ResolutionPreset res = settings.getResolution();
        controlsView = new TouchControlsView(
                this,
                settings,
                LfsNative::nativeUpdateControls,
                (action, nx, ny) -> {
                    float sx = nx * Math.max(1, controlsView.getWidth());
                    float sy = ny * Math.max(1, controlsView.getHeight());
                    int svW = Math.max(1, surfaceView.getWidth());
                    int svH = Math.max(1, surfaceView.getHeight());
                    int gx = clampInt((int) (((sx - surfaceView.getLeft()) / svW) * res.width), 0, res.width - 1);
                    int gy = clampInt((int) (((sy - surfaceView.getTop()) / svH) * res.height), 0, res.height - 1);
                    LfsNative.nativeMouseEvent(action, gx, gy, 0);
                },
                (vk, down) -> LfsNative.nativeKeyEvent(vk, down, 0),
                this::showQuickMenuDialog,
                this::showTextInputDialog
        );

        root.addView(
                surfaceView,
                new FrameLayout.LayoutParams(
                        FrameLayout.LayoutParams.MATCH_PARENT,
                        FrameLayout.LayoutParams.MATCH_PARENT,
                        Gravity.CENTER
                )
        );
        root.addView(controlsView, FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT);
        root.addOnLayoutChangeListener((v, left, top, right, bottom, ol, ot, or, ob) ->
                layoutSurfaceForAspectRatio(right - left, bottom - top, res.width, res.height));
        setContentView(root);

        // Immersive mode only after content view & DecorView exist (fixes API 30+ NPE).
        getWindow().getDecorView().post(this::hideSystemUi);

        sensorManager = (SensorManager) getSystemService(Context.SENSOR_SERVICE);
        if (sensorManager != null) {
            accelSensor = sensorManager.getDefaultSensor(Sensor.TYPE_GRAVITY);
            if (accelSensor == null) {
                accelSensor = sensorManager.getDefaultSensor(Sensor.TYPE_ACCELEROMETER);
            }
        }
    }

    private void layoutSurfaceForAspectRatio(int containerW, int containerH, int gameW, int gameH) {
        if (containerW <= 0 || containerH <= 0 || gameW <= 0 || gameH <= 0) return;
        float gameAspect = (float) gameW / (float) gameH;
        float viewAspect = (float) containerW / (float) containerH;
        int targetW;
        int targetH;
        if (viewAspect > gameAspect) {
            targetH = containerH;
            targetW = clampInt((int) (containerH * gameAspect), 1, containerW);
        } else {
            targetW = containerW;
            targetH = clampInt((int) (containerW / gameAspect), 1, containerH);
        }
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) surfaceView.getLayoutParams();
        if (lp == null) return;
        if (lp.width != targetW || lp.height != targetH || lp.gravity != Gravity.CENTER) {
            lp.width = targetW;
            lp.height = targetH;
            lp.gravity = Gravity.CENTER;
            surfaceView.post(() -> surfaceView.setLayoutParams(lp));
        }
    }

    private void updateSensorRegistration() {
        if (sensorManager != null) {
            sensorManager.unregisterListener(this);
            if (settings.getSteeringMode() == SteeringMode.TILT && accelSensor != null && !exiting) {
                sensorManager.registerListener(this, accelSensor, SensorManager.SENSOR_DELAY_GAME);
            }
        }
    }

    private void showQuickMenuDialog() {
        if (exiting || isFinishing()) return;
        final String hudLabel = controlsView.isMenuTouchMode()
                ? "Switch to Driving Controls"
                : "Switch to Menu Touch";
        final List<String> items = new ArrayList<>();
        items.add("Steering: " + settings.getSteeringMode().label);
        if (settings.getSteeringMode() == SteeringMode.TILT) {
            items.add("Recenter Tilt Steering");
        }
        items.add("Gearbox: " + settings.getGearboxMode().label + " (toggle in-game)");
        items.add("Tune Sensitivity & Layout...");
        items.add(hudLabel);
        items.add("Reset Car (SPACE)");
        items.add("Send Text (Keyboard)");
        items.add("Exit to Launcher");

        new AlertDialog.Builder(this)
                .setTitle("LFS Quick Menu")
                .setItems(items.toArray(new String[0]), (dialog, which) -> {
                    String choice = items.get(which);
                    if (choice.startsWith("Steering:")) {
                        SteeringMode[] modes = SteeringMode.values();
                        SteeringMode next = modes[(settings.getSteeringMode().ordinal() + 1) % modes.length];
                        settings.setSteeringMode(next);
                        controlsView.resetAllDrivingInputs();
                        controlsView.relayoutControls();
                        updateSensorRegistration();
                        Toast.makeText(this, "Steering: " + next.label, Toast.LENGTH_SHORT).show();
                    } else if ("Recenter Tilt Steering".equals(choice)) {
                        tiltZeroOffset = lastRawTilt;
                        Toast.makeText(this, "Tilt center calibrated", Toast.LENGTH_SHORT).show();
                    } else if (choice.startsWith("Gearbox:")) {
                        GearboxMode next = settings.getGearboxMode() == GearboxMode.AUTO
                                ? GearboxMode.MANUAL : GearboxMode.AUTO;
                        settings.setGearboxMode(next);
                        controlsView.relayoutControls();
                        LfsNative.nativeKeyEvent(0x10, true, 0);
                        uiHandler.postDelayed(() -> LfsNative.nativeKeyEvent('G', true, 0), 30);
                        uiHandler.postDelayed(() -> LfsNative.nativeKeyEvent('G', false, 0), 120);
                        uiHandler.postDelayed(() -> LfsNative.nativeKeyEvent(0x10, false, 0), 160);
                        Toast.makeText(this, "Gearbox: " + next.label, Toast.LENGTH_SHORT).show();
                    } else if (choice.startsWith("Tune Sensitivity")) {
                        showQuickTuningDialog();
                    } else if (hudLabel.equals(choice)) {
                        boolean nextMenu = !controlsView.isMenuTouchMode();
                        manualHudOverride = nextMenu;
                        controlsView.setMenuTouchMode(nextMenu);
                        uiHandler.postDelayed(() -> manualHudOverride = null, 8000);
                    } else if (choice.startsWith("Reset Car")) {
                        LfsNative.nativeKeyEvent(0x20, true, 0x20);
                        uiHandler.postDelayed(() -> LfsNative.nativeKeyEvent(0x20, false, 0), 140);
                    } else if (choice.startsWith("Send Text")) {
                        showTextInputDialog();
                    } else if (choice.startsWith("Exit to Launcher")) {
                        exitToLauncher(null);
                    }
                    hideSystemUi();
                })
                .setNegativeButton("Resume", (d, w) -> hideSystemUi())
                .setOnDismissListener(d -> hideSystemUi())
                .show();
    }

    private void showQuickTuningDialog() {
        int pad = 42;
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(pad, 24, pad, 12);

        addTuningSlider(box, "Steering Sensitivity", 0.5f, 2.0f, settings.getSteerSensitivity(),
                settings::setSteerSensitivity);
        addTuningSlider(box, "Control Size", 0.8f, 1.3f, settings.getControlScale(), v -> {
            settings.setControlScale(v);
            controlsView.relayoutControls();
        });
        addTuningSlider(box, "HUD Opacity", 0.4f, 1.0f, settings.getControlOpacity(), v -> {
            settings.setControlOpacity(v);
            controlsView.invalidate();
        });

        new AlertDialog.Builder(this)
                .setTitle("Control Tuning")
                .setView(box)
                .setPositiveButton("Done", (d, w) -> hideSystemUi())
                .setOnDismissListener(d -> hideSystemUi())
                .show();
    }

    private void addTuningSlider(LinearLayout box, String title, float min, float max, float current, FloatConsumer onVal) {
        TextView tv = new TextView(this);
        tv.setText(String.format(Locale.US, "%s: %.0f%%", title, current * 100f));
        tv.setTextSize(14f);

        SeekBar sb = new SeekBar(this);
        sb.setMax(100);
        sb.setProgress(clampInt((int) (((current - min) / (max - min)) * 100f), 0, 100));
        sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar s, int p, boolean fromUser) {
                float v = min + (max - min) * (p / 100f);
                tv.setText(String.format(Locale.US, "%s: %.0f%%", title, v * 100f));
                onVal.accept(v);
            }
            @Override
            public void onStartTrackingTouch(SeekBar s) {}
            @Override
            public void onStopTrackingTouch(SeekBar s) {}
        });
        box.addView(tv);
        box.addView(sb);
    }

    private void showTextInputDialog() {
        if (exiting || isFinishing()) return;
        EditText input = new EditText(this);
        input.setHint("Driver name or chat message...");
        input.setSingleLine(true);

        new AlertDialog.Builder(this)
                .setTitle("Keyboard Input")
                .setView(input)
                .setPositiveButton("Send", (d, w) -> {
                    String text = input.getText().toString();
                    long delay = 0L;
                    for (int i = 0; i < text.length(); i++) {
                        final char ch = text.charAt(i);
                        final int code = ch;
                        final int vk = clampInt(Character.toUpperCase(ch), 0x20, 0x7E);
                        uiHandler.postDelayed(() -> LfsNative.nativeKeyEvent(vk, true, code), delay);
                        uiHandler.postDelayed(() -> LfsNative.nativeKeyEvent(vk, false, 0), delay + 25);
                        delay += 45;
                    }
                    uiHandler.postDelayed(() -> LfsNative.nativeKeyEvent(0x0D, true, 0x0D), delay + 30);
                    uiHandler.postDelayed(() -> LfsNative.nativeKeyEvent(0x0D, false, 0), delay + 90);
                    hideSystemUi();
                })
                .setNeutralButton("Backspace", (d, w) -> {
                    LfsNative.nativeKeyEvent(0x08, true, 0x08);
                    uiHandler.postDelayed(() -> LfsNative.nativeKeyEvent(0x08, false, 0), 80);
                    hideSystemUi();
                })
                .setNegativeButton("Cancel", (d, w) -> hideSystemUi())
                .setOnDismissListener(d -> hideSystemUi())
                .show();
    }

    private void exitToLauncher(String message) {
        if (exiting) return;
        exiting = true;
        uiHandler.removeCallbacks(hudUpdater);
        if (LfsNative.listener == this) LfsNative.listener = null;
        GameSessionService.stopService(this);
        new Thread(() -> {
            if (started || LfsNative.nativeIsRunning()) {
                started = false;
                LfsNative.nativeStop();
            }
            runOnUiThread(() -> {
                if (message != null && !message.trim().isEmpty()) {
                    Toast.makeText(getApplicationContext(), message, Toast.LENGTH_LONG).show();
                }
                if (!isFinishing()) finish();
            });
        }).start();
    }

    @Override
    public void onSessionClosedExternally() {
        exiting = true;
        started = false;
        uiHandler.removeCallbacks(hudUpdater);
        if (LfsNative.listener == this) LfsNative.listener = null;
        runOnUiThread(() -> {
            if (!isFinishing()) finish();
        });
    }

    @Override
    public int onMessageBox(String caption, String text, int flags) {
        if (exiting || isFinishing()) return 1;
        CountDownLatch latch = new CountDownLatch(1);
        AtomicInteger result = new AtomicInteger(1);
        runOnUiThread(() -> {
            if (exiting || isFinishing()) {
                latch.countDown();
                return;
            }
            AlertDialog.Builder builder = new AlertDialog.Builder(this)
                    .setTitle((caption == null || caption.trim().isEmpty()) ? "Live for Speed" : caption)
                    .setMessage(text)
                    .setCancelable(false);
            int mode = flags & 0x0F;
            if (mode == 4) {
                builder.setPositiveButton("Yes", (d, w) -> { result.set(6); latch.countDown(); });
                builder.setNegativeButton("No", (d, w) -> { result.set(7); latch.countDown(); });
            } else if (mode == 1) {
                builder.setPositiveButton("OK", (d, w) -> { result.set(1); latch.countDown(); });
                builder.setNegativeButton("Cancel", (d, w) -> { result.set(2); latch.countDown(); });
            } else {
                builder.setPositiveButton("OK", (d, w) -> { result.set(1); latch.countDown(); });
            }
            builder.setOnDismissListener(d -> latch.countDown());
            builder.show();
        });

        long deadline = System.currentTimeMillis() + 30_000L;
        try {
            while (!latch.await(250, TimeUnit.MILLISECONDS)) {
                if (exiting || isFinishing() || System.currentTimeMillis() > deadline) break;
            }
        } catch (InterruptedException ignored) {}
        return result.get();
    }

    @Override
    public void onProcessExit(int exitCode, String reason) {
        runOnUiThread(() -> {
            if (!exiting) {
                exitToLauncher("LFS exited (" + exitCode + "): " + reason);
            }
        });
    }

    @SuppressWarnings("deprecation")
    private void hideSystemUi() {
        View decor = getWindow() != null ? getWindow().getDecorView() : null;
        if (decor == null) return;
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController ctrl = getWindow().getInsetsController();
            if (ctrl != null) {
                ctrl.hide(WindowInsets.Type.systemBars());
                ctrl.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            decor.setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                            | View.SYSTEM_UI_FLAG_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
            );
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemUi();
    }

    @Override
    protected void onResume() {
        super.onResume();
        hideSystemUi();
        updateSensorRegistration();
        if (!exiting && surfaceValid && LfsNative.nativeIsRunning()) {
            started = true;
            LfsNative.listener = this;
            if (LfsNative.nativeIsSuspended()) {
                LfsNative.nativeResume();
            }
            if (settings.isKeepInBackground()) {
                GameSessionService.notifyActive(this, LfsNative.nativeHasActiveRemoteConnection());
            }
            uiHandler.removeCallbacks(hudUpdater);
            uiHandler.post(hudUpdater);
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        if (sensorManager != null) sensorManager.unregisterListener(this);
        controlsView.resetAllDrivingInputs();
        LfsNative.nativeUpdateControls(0f, 0f, 0f, 0f, 0f, 0);
        if (!exiting && LfsNative.nativeIsRunning() && settings.isKeepInBackground() && !isFinishing()) {
            boolean online = LfsNative.nativeHasActiveRemoteConnection();
            if (online) {
                GameSessionService.notifyActive(this, true);
            } else {
                uiHandler.removeCallbacks(hudUpdater);
                LfsNative.nativeSuspend();
                GameSessionService.notifyPaused(this, false);
            }
        }
    }

    @Override
    public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (!exiting && LfsNative.nativeIsRunning() && LfsNative.nativeIsSuspended()
                && settings.isStopOnLowMemory()
                && (level >= ComponentCallbacks2.TRIM_MEMORY_COMPLETE
                || level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL)) {
            exitToLauncher(null);
        }
    }

    @Override
    protected void onDestroy() {
        uiHandler.removeCallbacks(hudUpdater);
        GameSessionService.removeCloseListener(this);
        if (LfsNative.listener == this) LfsNative.listener = null;
        if (started || LfsNative.nativeIsRunning()) {
            if (isFinishing() || exiting || !settings.isKeepInBackground()) {
                started = false;
                LfsNative.nativeDetachSurface();
                GameSessionService.stopService(this);
                new Thread(LfsNative::nativeStop).start();
            } else {
                boolean online = LfsNative.nativeHasActiveRemoteConnection();
                LfsNative.nativeDetachSurface();
                GameSessionService.notifyPaused(this, online);
            }
        }
        super.onDestroy();
    }

    @SuppressWarnings("deprecation")
    @Override
    public void onBackPressed() {
        showQuickMenuDialog();
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        surfaceValid = true;
        if (exiting) return;
        LfsNative.listener = this;
        if (LfsNative.nativeIsRunning()) {
            started = LfsNative.nativeAttachSurfaceAndResume(holder.getSurface());
            if (started) {
                if (settings.isKeepInBackground()) {
                    GameSessionService.notifyActive(this, LfsNative.nativeHasActiveRemoteConnection());
                }
                uiHandler.removeCallbacks(hudUpdater);
                uiHandler.post(hudUpdater);
                return;
            }
            LfsNative.nativeStop();
        }
        if (!started) {
            ResolutionPreset res = settings.getResolution();
            boolean applyProfile = settings.isCfgProfileDirty();
            started = LfsNative.nativeStart(
                    holder.getSurface(),
                    settings.getGameDir(),
                    getCacheDir().getAbsolutePath(),
                    res.width,
                    res.height,
                    settings.getGraphicsProfile().id,
                    applyProfile,
                    settings.isAutoClutch(),
                    settings.getGearboxMode().id
            );
            if (started) {
                if (applyProfile) settings.setCfgProfileDirty(false);
                if (settings.isKeepInBackground()) {
                    GameSessionService.notifyActive(this, false);
                }
                uiHandler.removeCallbacks(hudUpdater);
                uiHandler.post(hudUpdater);
            }
        }
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        surfaceValid = false;
        uiHandler.removeCallbacks(hudUpdater);
        if (started || LfsNative.nativeIsRunning()) {
            if (settings.isKeepInBackground() && !exiting && !isFinishing()) {
                boolean online = LfsNative.nativeHasActiveRemoteConnection();
                controlsView.resetAllDrivingInputs();
                LfsNative.nativeDetachSurface();
                GameSessionService.notifyPaused(this, online);
            } else {
                started = false;
                LfsNative.nativeDetachSurface();
                GameSessionService.stopService(this);
                new Thread(LfsNative::nativeStop).start();
            }
        }
    }

    @SuppressWarnings("deprecation")
    @Override
    public void onSensorChanged(SensorEvent event) {
        int rot;
        if (Build.VERSION.SDK_INT >= 30) {
            Display d = getDisplay();
            rot = d != null ? d.getRotation() : Surface.ROTATION_90;
        } else {
            rot = getWindowManager().getDefaultDisplay().getRotation();
        }
        float signDir = (rot == Surface.ROTATION_270) ? -1f : 1f;
        float invMul = settings.isTiltInvert() ? -1f : 1f;
        float raw = clamp((event.values[1] * signDir * invMul) / 5.2f, -1.2f, 1.2f);
        lastRawTilt = raw;
        float calibrated = clamp(raw - tiltZeroOffset, -1f, 1f);
        tiltFiltered += (calibrated - tiltFiltered) * 0.28f;
        controlsView.updateTiltSteer(tiltFiltered);
    }

    @Override
    public void onAccuracyChanged(Sensor sensor, int accuracy) {}

    @Override
    public boolean onGenericMotionEvent(MotionEvent event) {
        if ((event.getSource() & InputDevice.SOURCE_JOYSTICK) != 0
                && event.getAction() == MotionEvent.ACTION_MOVE) {
            float steer = event.getAxisValue(MotionEvent.AXIS_X);
            float rTrigger = Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER),
                    event.getAxisValue(MotionEvent.AXIS_GAS));
            float lTrigger = Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER),
                    event.getAxisValue(MotionEvent.AXIS_BRAKE));
            LfsNative.nativeUpdateControls(steer, rTrigger, lTrigger, 0f, 0f, 0);
            return true;
        }
        return super.onGenericMotionEvent(event);
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            showQuickMenuDialog();
            return true;
        }
        int vk = mapAndroidKeyToVk(keyCode);
        if (vk != 0) {
            LfsNative.nativeKeyEvent(vk, true, 0);
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    @Override
    public boolean onKeyUp(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BACK) return true;
        int vk = mapAndroidKeyToVk(keyCode);
        if (vk != 0) {
            LfsNative.nativeKeyEvent(vk, false, 0);
            return true;
        }
        return super.onKeyUp(keyCode, event);
    }

    private static int mapAndroidKeyToVk(int code) {
        switch (code) {
            case KeyEvent.KEYCODE_ESCAPE: return 0x1B;
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_BUTTON_A: return 0x0D;
            case KeyEvent.KEYCODE_DPAD_UP: return 0x26;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 0x28;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 0x25;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 0x27;
            case KeyEvent.KEYCODE_BUTTON_R1: return 'S';
            case KeyEvent.KEYCODE_BUTTON_L1: return 'X';
            case KeyEvent.KEYCODE_BUTTON_Y: return 'V';
            case KeyEvent.KEYCODE_SPACE:
            case KeyEvent.KEYCODE_BUTTON_B: return 0x20;
            default: return 0;
        }
    }

    private static float clamp(float v, float min, float max) {
        return Math.max(min, Math.min(max, v));
    }

    private static int clampInt(int v, int min, int max) {
        return Math.max(min, Math.min(max, v));
    }
}
