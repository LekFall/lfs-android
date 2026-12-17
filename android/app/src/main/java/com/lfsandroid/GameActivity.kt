package com.lfsandroid

import android.content.ComponentCallbacks2
import android.content.Context
import android.graphics.Color
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AlertDialog
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.appcompat.app.AppCompatActivity
import java.util.concurrent.CountDownLatch
import java.util.concurrent.atomic.AtomicInteger

class GameActivity : AppCompatActivity(), SurfaceHolder.Callback, SensorEventListener, LfsNative.Listener, GameSessionService.CloseListener {

    private lateinit var settings: SettingsStore
    private lateinit var surfaceView: SurfaceView
    private lateinit var controlsView: TouchControlsView
    private var sensorManager: SensorManager? = null
    private var accelSensor: Sensor? = null

    private val uiHandler = Handler(Looper.getMainLooper())
    @Volatile private var started = false
    @Volatile private var exiting = false
    @Volatile private var surfaceValid = false

    // Tilt sensor smoothing + zero calibration
    private var tiltFiltered = 0f
    private var tiltZeroOffset = 0f
    private var lastRawTilt = 0f
    private var manualHudOverride: Boolean? = null

    private val hudUpdater = object : Runnable {
        override fun run() {
            if (started && !exiting) {
                val fps = LfsNative.nativeGetFps()
                val frames = LfsNative.nativeGetFrames()
                val stall = LfsNative.nativeGetStallSeconds()
                val phase = LfsNative.nativeGetPhase()
                val driving = LfsNative.nativeIsDrivingMode()

                // Auto-switch Menu Touch <-> Driving HUD seamlessly!
                if (settings.autoSwitchHud && manualHudOverride == null) {
                    val wantMenu = !driving
                    if (controlsView.menuTouchMode != wantMenu) {
                        controlsView.menuTouchMode = wantMenu
                    }
                }

                // Loading progress indicator during boot / track rebuild
                controlsView.loadingBannerText = when {
                    phase == 0 && frames == 0 -> "Initializing Live for Speed engine..."
                    phase == 1 && frames in 2..195 -> "Loading track, shaders & textures... (#$frames)"
                    else -> ""
                }

                // Live compact telemetry badge
                controlsView.hudFpsText = if (stall >= 3) {
                    String.format("STALL %ds", stall)
                } else {
                    String.format("%.0f FPS", fps)
                }

                if (driving) {
                    val spd = LfsNative.nativeGetSpeedKmh().toInt().coerceAtLeast(0)
                    val gearStr = when (val g = LfsNative.nativeGetGear()) {
                        0 -> "R"
                        1 -> "N"
                        else -> (g - 1).toString()
                    }
                    controlsView.hudDriveBadge = "$gearStr  |  $spd km/h"
                } else {
                    controlsView.hudDriveBadge = ""
                }

                uiHandler.postDelayed(this, 120)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        settings = SettingsStore(this)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        LfsNative.listener = this
        GameSessionService.addCloseListener(this)

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
        }
        surfaceView = SurfaceView(this)
        surfaceView.holder.addCallback(this)

        val res = settings.resolution
        controlsView = TouchControlsView(
            context = this,
            settings = settings,
            onControlsChanged = { steer, throttle, brake, clutch, handbrake, buttons ->
                LfsNative.nativeUpdateControls(steer, throttle, brake, clutch, handbrake, buttons)
            },
            onMenuTouch = { action, nx, ny ->
                // Map full-screen touch coordinates into the centered aspect-ratio SurfaceView rectangle
                val sx = nx * controlsView.width.coerceAtLeast(1)
                val sy = ny * controlsView.height.coerceAtLeast(1)
                val svW = surfaceView.width.coerceAtLeast(1)
                val svH = surfaceView.height.coerceAtLeast(1)
                val gx = (((sx - surfaceView.left) / svW) * res.width).toInt().coerceIn(0, res.width - 1)
                val gy = (((sy - surfaceView.top) / svH) * res.height).toInt().coerceIn(0, res.height - 1)
                LfsNative.nativeMouseEvent(action, gx, gy, 0)
            },
            onQuickKey = { vk, down ->
                LfsNative.nativeKeyEvent(vk, down, 0)
            },
            onQuickMenuRequested = {
                showQuickMenuDialog()
            },
            onKeyboardRequested = {
                showTextInputDialog()
            }
        )

        root.addView(
            surfaceView,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
                Gravity.CENTER
            )
        )
        root.addView(controlsView, FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT)
        root.addOnLayoutChangeListener { _, left, top, right, bottom, _, _, _, _ ->
            layoutSurfaceForAspectRatio(right - left, bottom - top, res.width, res.height)
        }
        setContentView(root)

        // Immersive mode only after the content view exists and the DecorView is ready.
        window.decorView.post { hideSystemUi() }

        sensorManager = getSystemService(Context.SENSOR_SERVICE) as? SensorManager
        accelSensor = sensorManager?.getDefaultSensor(Sensor.TYPE_GRAVITY)
            ?: sensorManager?.getDefaultSensor(Sensor.TYPE_ACCELEROMETER)
    }

    private fun layoutSurfaceForAspectRatio(containerW: Int, containerH: Int, gameW: Int, gameH: Int) {
        if (containerW <= 0 || containerH <= 0 || gameW <= 0 || gameH <= 0) return
        val gameAspect = gameW.toFloat() / gameH.toFloat()
        val viewAspect = containerW.toFloat() / containerH.toFloat()
        val targetW: Int
        val targetH: Int
        if (viewAspect > gameAspect) {
            targetH = containerH
            targetW = (containerH * gameAspect).toInt().coerceIn(1, containerW)
        } else {
            targetW = containerW
            targetH = (containerW / gameAspect).toInt().coerceIn(1, containerH)
        }
        val lp = surfaceView.layoutParams as? FrameLayout.LayoutParams ?: return
        if (lp.width != targetW || lp.height != targetH || lp.gravity != Gravity.CENTER) {
            lp.width = targetW
            lp.height = targetH
            lp.gravity = Gravity.CENTER
            surfaceView.post { surfaceView.layoutParams = lp }
        }
    }

    private fun updateSensorRegistration() {
        sensorManager?.unregisterListener(this)
        if (settings.steeringMode == SteeringMode.TILT && accelSensor != null && !exiting) {
            sensorManager?.registerListener(this, accelSensor, SensorManager.SENSOR_DELAY_GAME)
        }
    }

    private fun showQuickMenuDialog() {
        if (exiting || isFinishing) return
        val hudLabel = if (controlsView.menuTouchMode) "Switch to Driving Controls" else "Switch to Menu Touch"
        val items = mutableListOf(
            "Steering: ${settings.steeringMode.label}",
            "Gearbox: ${settings.gearboxMode.label} (toggle in-game)",
            "Tune Sensitivity & Layout...",
            hudLabel,
            "Reset Car (SPACE)",
            "Send Text (Keyboard)",
            "Exit to Launcher"
        )
        if (settings.steeringMode == SteeringMode.TILT) {
            items.add(1, "Recenter Tilt Steering")
        }

        AlertDialog.Builder(this)
            .setTitle("LFS Quick Menu")
            .setItems(items.toTypedArray()) { _, which ->
                val choice = items[which]
                when {
                    choice.startsWith("Steering:") -> {
                        val next = (settings.steeringMode.ordinal + 1) % SteeringMode.entries.size
                        settings.steeringMode = SteeringMode.entries[next]
                        controlsView.resetAllDrivingInputs()
                        controlsView.relayoutControls()
                        updateSensorRegistration()
                        Toast.makeText(this, "Steering: ${settings.steeringMode.label}", Toast.LENGTH_SHORT).show()
                    }
                    choice == "Recenter Tilt Steering" -> {
                        tiltZeroOffset = lastRawTilt
                        Toast.makeText(this, "Tilt center calibrated", Toast.LENGTH_SHORT).show()
                    }
                    choice.startsWith("Gearbox:") -> {
                        // Toggle both Android HUD paddles and send LFS's official SHIFT+G shortcut!
                        settings.gearboxMode = if (settings.gearboxMode == GearboxMode.AUTO) GearboxMode.MANUAL else GearboxMode.AUTO
                        controlsView.relayoutControls()
                        LfsNative.nativeKeyEvent(0x10, true, 0) // VK_SHIFT down
                        uiHandler.postDelayed({ LfsNative.nativeKeyEvent('G'.code, true, 0) }, 30)
                        uiHandler.postDelayed({ LfsNative.nativeKeyEvent('G'.code, false, 0) }, 120)
                        uiHandler.postDelayed({ LfsNative.nativeKeyEvent(0x10, false, 0) }, 160)
                        Toast.makeText(this, "Gearbox: ${settings.gearboxMode.label}", Toast.LENGTH_SHORT).show()
                    }
                    choice.startsWith("Tune Sensitivity") -> {
                        showQuickTuningDialog()
                    }
                    choice == hudLabel -> {
                        val nextMenu = !controlsView.menuTouchMode
                        manualHudOverride = nextMenu
                        controlsView.menuTouchMode = nextMenu
                        // Clear manual override after 15s or next screen transition if autoSwitchHud is on
                        uiHandler.postDelayed({ manualHudOverride = null }, 8000)
                    }
                    choice.startsWith("Reset Car") -> {
                        LfsNative.nativeKeyEvent(0x20, true, 0x20)
                        uiHandler.postDelayed({ LfsNative.nativeKeyEvent(0x20, false, 0) }, 140)
                    }
                    choice.startsWith("Send Text") -> {
                        showTextInputDialog()
                    }
                    choice.startsWith("Exit to Launcher") -> {
                        exitToLauncher(null)
                    }
                }
                hideSystemUi()
            }
            .setNegativeButton("Resume") { _, _ -> hideSystemUi() }
            .setOnDismissListener { hideSystemUi() }
            .show()
    }

    private fun showQuickTuningDialog() {
        val pad = 42
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, 24, pad, 12)
        }
        fun addSlider(title: String, min: Float, max: Float, current: Float, onVal: (Float) -> Unit) {
            val tv = TextView(this).apply {
                text = "$title: ${"%.0f".format(current * 100f)}%"
                textSize = 14f
            }
            val sb = SeekBar(this).apply {
                this.max = 100
                progress = (((current - min) / (max - min)) * 100f).toInt().coerceIn(0, 100)
                setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                    override fun onProgressChanged(s: SeekBar?, p: Int, fromUser: Boolean) {
                        val v = min + (max - min) * (p / 100f)
                        tv.text = "$title: ${"%.0f".format(v * 100f)}%"
                        onVal(v)
                    }
                    override fun onStartTrackingTouch(s: SeekBar?) {}
                    override fun onStopTrackingTouch(s: SeekBar?) {}
                })
            }
            box.addView(tv)
            box.addView(sb)
        }
        addSlider("Steering Sensitivity", 0.5f, 2.0f, settings.steerSensitivity) { settings.steerSensitivity = it }
        addSlider("Control Size", 0.8f, 1.3f, settings.controlScale) {
            settings.controlScale = it; controlsView.relayoutControls()
        }
        addSlider("HUD Opacity", 0.4f, 1.0f, settings.controlOpacity) {
            settings.controlOpacity = it; controlsView.invalidate()
        }

        AlertDialog.Builder(this)
            .setTitle("Control Tuning")
            .setView(box)
            .setPositiveButton("Done") { _, _ -> hideSystemUi() }
            .setOnDismissListener { hideSystemUi() }
            .show()
    }

    private fun showTextInputDialog() {
        if (exiting || isFinishing) return
        val input = EditText(this).apply {
            hint = "Driver name or chat message..."
            isSingleLine = true
        }
        AlertDialog.Builder(this)
            .setTitle("Keyboard Input")
            .setView(input)
            .setPositiveButton("Send") { _, _ ->
                val text = input.text.toString()
                var delay = 0L
                for (ch in text) {
                    val code = ch.code
                    val vk = ch.uppercaseChar().code.coerceIn(0x20, 0x7E)
                    uiHandler.postDelayed({ LfsNative.nativeKeyEvent(vk, true, code) }, delay)
                    uiHandler.postDelayed({ LfsNative.nativeKeyEvent(vk, false, 0) }, delay + 25)
                    delay += 45
                }
                uiHandler.postDelayed({ LfsNative.nativeKeyEvent(0x0D, true, 0x0D) }, delay + 30)
                uiHandler.postDelayed({ LfsNative.nativeKeyEvent(0x0D, false, 0) }, delay + 90)
                hideSystemUi()
            }
            .setNeutralButton("Backspace") { _, _ ->
                LfsNative.nativeKeyEvent(0x08, true, 0x08)
                uiHandler.postDelayed({ LfsNative.nativeKeyEvent(0x08, false, 0) }, 80)
                hideSystemUi()
            }
            .setNegativeButton("Cancel") { _, _ -> hideSystemUi() }
            .setOnDismissListener { hideSystemUi() }
            .show()
    }

    private fun exitToLauncher(message: String?) {
        if (exiting) return
        exiting = true
        uiHandler.removeCallbacks(hudUpdater)
        if (LfsNative.listener === this) LfsNative.listener = null
        GameSessionService.stopService(this)
        Thread {
            if (started || LfsNative.nativeIsRunning()) {
                started = false
                LfsNative.nativeStop()
            }
            runOnUiThread {
                if (!message.isNullOrBlank()) {
                    Toast.makeText(applicationContext, message, Toast.LENGTH_LONG).show()
                }
                if (!isFinishing) finish()
            }
        }.start()
    }

    override fun onSessionClosedExternally() {
        exiting = true
        started = false
        uiHandler.removeCallbacks(hudUpdater)
        if (LfsNative.listener === this) LfsNative.listener = null
        runOnUiThread {
            if (!isFinishing) finish()
        }
    }

    override fun onMessageBox(caption: String, text: String, flags: Int): Int {
        if (exiting || isFinishing) return 1
        val latch = CountDownLatch(1)
        val result = AtomicInteger(1)
        runOnUiThread {
            if (exiting || isFinishing) {
                latch.countDown()
                return@runOnUiThread
            }
            val builder = AlertDialog.Builder(this)
                .setTitle(caption.ifBlank { "Live for Speed" })
                .setMessage(text)
                .setCancelable(false)
            when (flags and 0x0F) {
                4 -> {
                    builder.setPositiveButton("Yes") { _, _ -> result.set(6); latch.countDown() }
                    builder.setNegativeButton("No") { _, _ -> result.set(7); latch.countDown() }
                }
                1 -> {
                    builder.setPositiveButton("OK") { _, _ -> result.set(1); latch.countDown() }
                    builder.setNegativeButton("Cancel") { _, _ -> result.set(2); latch.countDown() }
                }
                else -> {
                    builder.setPositiveButton("OK") { _, _ -> result.set(1); latch.countDown() }
                }
            }
            builder.setOnDismissListener { latch.countDown() }
            builder.show()
        }
        // Never let the native game thread hang forever (nativeStop would then
        // block on join). Wake up on exit, timeout, or dialog dismissal.
        val deadline = System.currentTimeMillis() + 30_000L
        try {
            while (!latch.await(250, java.util.concurrent.TimeUnit.MILLISECONDS)) {
                if (exiting || isFinishing || System.currentTimeMillis() > deadline) break
            }
        } catch (_: InterruptedException) {}
        return result.get()
    }

    override fun onProcessExit(exitCode: Int, reason: String) {
        runOnUiThread {
            if (!exiting) {
                exitToLauncher("LFS exited ($exitCode): $reason")
            }
        }
    }

    private fun hideSystemUi() {
        // API 30+: WindowInsetsControllerCompat. It resolves to the platform
        // WindowInsetsController on API 30+ and to the legacy
        // systemUiVisibility flags on API 26-29, and it is a no-op-safe call
        // before the DecorView exists (unlike PhoneWindow.getInsetsController()).
        WindowInsetsControllerCompat(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }
        WindowCompat.setDecorFitsSystemWindows(window, false)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemUi()
    }

    override fun onResume() {
        super.onResume()
        hideSystemUi()
        updateSensorRegistration()
        if (!exiting && surfaceValid && LfsNative.nativeIsRunning()) {
            started = true
            LfsNative.listener = this
            if (LfsNative.nativeIsSuspended()) {
                LfsNative.nativeResume()
            }
            if (settings.keepInBackground) {
                GameSessionService.notifyActive(this, online = LfsNative.nativeHasActiveRemoteConnection())
            }
            uiHandler.removeCallbacks(hudUpdater)
            uiHandler.post(hudUpdater)
        }
    }

    override fun onPause() {
        super.onPause()
        sensorManager?.unregisterListener(this)
        controlsView.resetAllDrivingInputs()
        LfsNative.nativeUpdateControls(0f, 0f, 0f, 0f, 0f, 0)
        if (!exiting && LfsNative.nativeIsRunning() && settings.keepInBackground && !isFinishing) {
            val online = LfsNative.nativeHasActiveRemoteConnection()
            if (online) {
                // Active remote/multiplayer session: do not freeze guest CPU/clocks during a transient
                // pause (e.g. notification shade or overlay) while the EGL Surface is still valid.
                GameSessionService.notifyActive(this, online = true)
            } else {
                // Single-player / menu: pause guest CPU, freeze monotonic clocks, and silence AAudio.
                uiHandler.removeCallbacks(hudUpdater)
                LfsNative.nativeSuspend()
                GameSessionService.notifyPaused(this, online = false)
            }
        }
    }

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        if (!exiting && LfsNative.nativeIsRunning() && LfsNative.nativeIsSuspended() &&
            settings.stopOnLowMemory &&
            (level >= ComponentCallbacks2.TRIM_MEMORY_COMPLETE ||
                level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL)
        ) {
            exitToLauncher(null)
        }
    }

    override fun onDestroy() {
        uiHandler.removeCallbacks(hudUpdater)
        GameSessionService.removeCloseListener(this)
        if (LfsNative.listener === this) LfsNative.listener = null
        if (started || LfsNative.nativeIsRunning()) {
            if (isFinishing || exiting || !settings.keepInBackground) {
                started = false
                LfsNative.nativeDetachSurface()
                GameSessionService.stopService(this)
                Thread { LfsNative.nativeStop() }.start()
            } else {
                // Keep suspended session alive for instant resume when user returns
                val online = LfsNative.nativeHasActiveRemoteConnection()
                LfsNative.nativeDetachSurface()
                GameSessionService.notifyPaused(this, online = online)
            }
        }
        super.onDestroy()
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        showQuickMenuDialog()
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        surfaceValid = true
        if (exiting) return
        LfsNative.listener = this
        if (LfsNative.nativeIsRunning()) {
            // Re-attach new Surface to preserved EGLContext and resume immediately!
            started = LfsNative.nativeAttachSurfaceAndResume(holder.surface)
            if (started) {
                if (settings.keepInBackground) {
                    GameSessionService.notifyActive(this, online = LfsNative.nativeHasActiveRemoteConnection())
                }
                uiHandler.removeCallbacks(hudUpdater)
                uiHandler.post(hudUpdater)
                return
            }
            // Context was lost while suspended: stop cleanly before starting a fresh session below.
            LfsNative.nativeStop()
        }
        if (!started) {
            val res = settings.resolution
            val applyProfile = settings.cfgProfileDirty
            started = LfsNative.nativeStart(
                holder.surface,
                settings.gameDir,
                cacheDir.absolutePath,
                res.width,
                res.height,
                settings.graphicsProfile.id,
                applyProfile,
                settings.autoClutch,
                settings.gearboxMode.id
            )
            if (started) {
                if (applyProfile) settings.cfgProfileDirty = false
                if (settings.keepInBackground) {
                    GameSessionService.notifyActive(this)
                }
                uiHandler.removeCallbacks(hudUpdater)
                uiHandler.post(hudUpdater)
            }
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        surfaceValid = false
        uiHandler.removeCallbacks(hudUpdater)
        if (started || LfsNative.nativeIsRunning()) {
            if (settings.keepInBackground && !exiting && !isFinishing) {
                // Surface is being destroyed by Android: GLES cannot render without an ANativeWindow.
                // Detach EGLSurface while keeping EGLContext & game alive; notify user if online.
                val online = LfsNative.nativeHasActiveRemoteConnection()
                controlsView.resetAllDrivingInputs()
                LfsNative.nativeDetachSurface()
                GameSessionService.notifyPaused(this, online = online)
            } else {
                started = false
                LfsNative.nativeDetachSurface()
                GameSessionService.stopService(this)
                Thread { LfsNative.nativeStop() }.start()
            }
        }
    }

    override fun onSensorChanged(event: SensorEvent) {
        // Handle both normal landscape (ROTATION_90) and reverse landscape (ROTATION_270)!
        val rot = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            display?.rotation ?: Surface.ROTATION_90
        } else {
            @Suppress("DEPRECATION")
            windowManager.defaultDisplay.rotation
        }
        val signDir = if (rot == Surface.ROTATION_270) -1f else 1f
        val invMul = if (settings.tiltInvert) -1f else 1f
        val raw = ((event.values[1] * signDir * invMul) / 5.2f).coerceIn(-1.2f, 1.2f)
        lastRawTilt = raw
        val calibrated = (raw - tiltZeroOffset).coerceIn(-1f, 1f)
        // Smooth low-pass filter to eliminate micro hand shake while keeping crisp turn-in
        tiltFiltered += (calibrated - tiltFiltered) * 0.28f
        controlsView.updateTiltSteer(tiltFiltered)
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    override fun onGenericMotionEvent(event: MotionEvent): Boolean {
        if ((event.source and InputDevice.SOURCE_JOYSTICK) != 0 && event.action == MotionEvent.ACTION_MOVE) {
            val steer = event.getAxisValue(MotionEvent.AXIS_X)
            val rTrigger = event.getAxisValue(MotionEvent.AXIS_RTRIGGER).coerceAtLeast(event.getAxisValue(MotionEvent.AXIS_GAS))
            val lTrigger = event.getAxisValue(MotionEvent.AXIS_LTRIGGER).coerceAtLeast(event.getAxisValue(MotionEvent.AXIS_BRAKE))
            LfsNative.nativeUpdateControls(steer, rTrigger, lTrigger, 0f, 0f, 0)
            return true
        }
        return super.onGenericMotionEvent(event)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            showQuickMenuDialog()
            return true
        }
        val vk = mapAndroidKeyToVk(keyCode)
        if (vk != 0) {
            LfsNative.nativeKeyEvent(vk, true, 0)
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK) return true
        val vk = mapAndroidKeyToVk(keyCode)
        if (vk != 0) {
            LfsNative.nativeKeyEvent(vk, false, 0)
            return true
        }
        return super.onKeyUp(keyCode, event)
    }

    private fun mapAndroidKeyToVk(code: Int): Int = when (code) {
        KeyEvent.KEYCODE_ESCAPE -> 0x1B
        KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_BUTTON_A -> 0x0D
        KeyEvent.KEYCODE_DPAD_UP -> 0x26
        KeyEvent.KEYCODE_DPAD_DOWN -> 0x28
        KeyEvent.KEYCODE_DPAD_LEFT -> 0x25
        KeyEvent.KEYCODE_DPAD_RIGHT -> 0x27
        KeyEvent.KEYCODE_BUTTON_R1 -> 'S'.code
        KeyEvent.KEYCODE_BUTTON_L1 -> 'X'.code
        KeyEvent.KEYCODE_BUTTON_Y -> 'V'.code
        KeyEvent.KEYCODE_SPACE, KeyEvent.KEYCODE_BUTTON_B -> 0x20
        else -> 0
    }
}
