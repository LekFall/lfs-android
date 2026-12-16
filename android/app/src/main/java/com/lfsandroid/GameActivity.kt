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
import android.widget.FrameLayout
import androidx.appcompat.app.AppCompatActivity

class GameActivity : AppCompatActivity(), SurfaceHolder.Callback, SensorEventListener {

    private lateinit var settings: SettingsStore
    private lateinit var surfaceView: SurfaceView
    private lateinit var controlsView: TouchControlsView
    private var sensorManager: SensorManager? = null
    private var accelSensor: Sensor? = null

    private val uiHandler = Handler(Looper.getMainLooper())
    private var started = false

    private val fpsUpdater = object : Runnable {
        override fun run() {
            if (started) {
                val fps = LfsNative.nativeGetFps()
                val frames = LfsNative.nativeGetFrames()
                controlsView.hudFpsText = String.format("%.1f FPS  #%d", fps, frames)
                uiHandler.postDelayed(this, 500)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        settings = SettingsStore(this)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        hideSystemUi()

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
            }
        )

        root.addView(surfaceView, FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT)
        root.addView(controlsView, FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT)
        setContentView(root)

        sensorManager = getSystemService(Context.SENSOR_SERVICE) as? SensorManager
        accelSensor = sensorManager?.getDefaultSensor(Sensor.TYPE_GRAVITY)
            ?: sensorManager?.getDefaultSensor(Sensor.TYPE_ACCELEROMETER)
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

    override fun surfaceCreated(holder: SurfaceHolder) {
        if (!started) {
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
            LfsNative.nativeStop()
        }
    }

    override fun onSensorChanged(event: SensorEvent) {
        // Landscape orientation: Y axis tilts left/right (-5..+5 m/s^2 -> -1..+1)
        val raw = (event.values[1] / 5.5f).coerceIn(-1f, 1f)
        controlsView.updateTiltSteer(raw)
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    // Physical USB / Bluetooth gamepad passthrough directly into DirectInput8 Wheel!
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
        val vk = mapAndroidKeyToVk(keyCode)
        if (vk != 0) {
            LfsNative.nativeKeyEvent(vk, true, 0)
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean {
        val vk = mapAndroidKeyToVk(keyCode)
        if (vk != 0) {
            LfsNative.nativeKeyEvent(vk, false, 0)
            return true
        }
        return super.onKeyUp(keyCode, event)
    }

    private fun mapAndroidKeyToVk(code: Int): Int = when (code) {
        KeyEvent.KEYCODE_BACK, KeyEvent.KEYCODE_ESCAPE -> 0x1B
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
