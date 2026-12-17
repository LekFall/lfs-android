package com.lfsandroid

import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.Toast
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import java.util.concurrent.CountDownLatch
import java.util.concurrent.atomic.AtomicInteger

class GameActivity : AppCompatActivity(), SurfaceHolder.Callback, SensorEventListener, LfsNative.Listener {

    private lateinit var settings: SettingsStore
    private lateinit var surfaceView: SurfaceView
    private lateinit var controlsView: TouchControlsView
    private var sensorManager: SensorManager? = null
    private var accelSensor: Sensor? = null

    private val uiHandler = Handler(Looper.getMainLooper())
    @Volatile private var started = false
    @Volatile private var exiting = false

    private val fpsUpdater = object : Runnable {
        override fun run() {
            if (started && !exiting) {
                val fps = LfsNative.nativeGetFps()
                val frames = LfsNative.nativeGetFrames()
                val stall = LfsNative.nativeGetStallSeconds()
                controlsView.hudFpsText = if (stall >= 3) {
                    String.format("STALL %ds  #%d", stall, frames)
                } else {
                    String.format("%.1f FPS  #%d", fps, frames)
                }
                uiHandler.postDelayed(this, 500)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        settings = SettingsStore(this)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        hideSystemUi()

        LfsNative.listener = this

        val root = FrameLayout(this)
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
                val gx = (nx * res.width).toInt().coerceIn(0, res.width - 1)
                val gy = (ny * res.height).toInt().coerceIn(0, res.height - 1)
                LfsNative.nativeMouseEvent(action, gx, gy, 0)
            },
            onQuickKey = { vk, down ->
                LfsNative.nativeKeyEvent(vk, down, 0)
            },
            onExitRequested = {
                exitToLauncher("Exited to launcher")
            },
            onKeyboardRequested = {
                showTextInputDialog()
            }
        )

        root.addView(surfaceView, FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT)
        root.addView(controlsView, FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT)
        setContentView(root)

        sensorManager = getSystemService(Context.SENSOR_SERVICE) as? SensorManager
        accelSensor = sensorManager?.getDefaultSensor(Sensor.TYPE_GRAVITY)
            ?: sensorManager?.getDefaultSensor(Sensor.TYPE_ACCELEROMETER)
    }

    private fun showTextInputDialog() {
        if (exiting || isFinishing) return
        val input = EditText(this).apply {
            hint = "Driver name or text..."
            isSingleLine = true
        }
        AlertDialog.Builder(this)
            .setTitle("Send Text to LFS")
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
        uiHandler.removeCallbacks(fpsUpdater)
        LfsNative.listener = null
        Thread {
            if (started) {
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

    override fun onMessageBox(caption: String, text: String, flags: Int): Int {
        if (exiting || isFinishing) return 1
        val latch = CountDownLatch(1)
        val result = AtomicInteger(1) // IDOK
        runOnUiThread {
            if (exiting || isFinishing) {
                latch.countDown()
                return@runOnUiThread
            }
            val builder = AlertDialog.Builder(this)
                .setTitle(caption.ifBlank { "Live for Speed" })
                .setMessage(text)
                .setCancelable(false)

            val type = flags and 0x0F
            when (type) {
                4 -> { // MB_YESNO
                    builder.setPositiveButton("Yes") { _, _ -> result.set(6); latch.countDown() }
                    builder.setNegativeButton("No") { _, _ -> result.set(7); latch.countDown() }
                }
                1 -> { // MB_OKCANCEL
                    builder.setPositiveButton("OK") { _, _ -> result.set(1); latch.countDown() }
                    builder.setNegativeButton("Cancel") { _, _ -> result.set(2); latch.countDown() }
                }
                else -> { // MB_OK
                    builder.setPositiveButton("OK") { _, _ -> result.set(1); latch.countDown() }
                }
            }
            builder.show()
        }
        try {
            latch.await()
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
        @Suppress("DEPRECATION")
        window.decorView.systemUiVisibility = (
            View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                View.SYSTEM_UI_FLAG_FULLSCREEN or
                View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
                View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
                View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
            )
    }

    override fun onResume() {
        super.onResume()
        hideSystemUi()
        if (settings.steeringMode == SteeringMode.TILT && accelSensor != null) {
            sensorManager?.registerListener(this, accelSensor, SensorManager.SENSOR_DELAY_GAME)
        }
    }

    override fun onPause() {
        super.onPause()
        sensorManager?.unregisterListener(this)
    }

    override fun onDestroy() {
        uiHandler.removeCallbacks(fpsUpdater)
        LfsNative.listener = null
        if (started) {
            started = false
            LfsNative.nativeDetachSurface()
            Thread { LfsNative.nativeStop() }.start()
        }
        super.onDestroy()
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        AlertDialog.Builder(this)
            .setTitle("Exit Live for Speed?")
            .setMessage("Return to launcher? You can export diagnostic logs from the launcher screen.")
            .setPositiveButton("Exit to Launcher") { _, _ -> exitToLauncher(null) }
            .setNegativeButton("Cancel", null)
            .show()
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        if (!started && !exiting) {
            val res = settings.resolution
            started = LfsNative.nativeStart(
                holder.surface,
                settings.gameDir,
                cacheDir.absolutePath,
                res.width,
                res.height
            )
            uiHandler.post(fpsUpdater)
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        uiHandler.removeCallbacks(fpsUpdater)
        if (started) {
            started = false
            // Immediately detach EGL surface safely so eglSwapBuffers cannot touch the destroyed ANativeWindow,
            // then join native worker threads off the UI thread to prevent ANR.
            LfsNative.nativeDetachSurface()
            Thread { LfsNative.nativeStop() }.start()
        }
    }

    override fun onSensorChanged(event: SensorEvent) {
        val raw = (event.values[1] / 5.5f).coerceIn(-1f, 1f)
        controlsView.updateTiltSteer(raw)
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
            onBackPressed()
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
