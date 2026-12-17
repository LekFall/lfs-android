package com.lfsandroid

import android.view.Surface

object LfsNative {
    interface Listener {
        fun onMessageBox(caption: String, text: String, flags: Int): Int
        fun onProcessExit(exitCode: Int, reason: String)
    }

    @Volatile
    var listener: Listener? = null

    init {
        System.loadLibrary("lfs_runtime")
    }

    @JvmStatic
    fun onNativeMessageBox(caption: String, text: String, flags: Int): Int {
        return listener?.onMessageBox(caption, text, flags) ?: 1
    }

    @JvmStatic
    fun onNativeExit(exitCode: Int, reason: String) {
        listener?.onProcessExit(exitCode, reason)
    }

    external fun nativeStart(
        surface: Surface,
        gameDir: String,
        cacheDir: String,
        width: Int,
        height: Int,
        graphicsProfile: Int,
        applyGraphicsProfile: Boolean,
        autoClutch: Boolean,
        gearboxMode: Int
    ): Boolean

    external fun nativeIsRunning(): Boolean

    external fun nativeIsSuspended(): Boolean

    external fun nativeSuspend()

    external fun nativeResume()

    external fun nativeDetachSurface()

    external fun nativeAttachSurfaceAndResume(surface: Surface): Boolean

    external fun nativeStop()

    external fun nativeUpdateControls(
        steer: Float,
        throttle: Float,
        brake: Float,
        clutch: Float,
        handbrake: Float,
        buttons: Int
    )

    // action: 0 = down, 1 = up, 2 = move; button: 0 = left, 1 = right
    external fun nativeMouseEvent(action: Int, x: Int, y: Int, button: Int)

    external fun nativeKeyEvent(vk: Int, down: Boolean, charCode: Int)

    external fun nativeGetFps(): Float

    external fun nativeGetFrames(): Int

    external fun nativeGetStallSeconds(): Int

    external fun nativeGetPhase(): Int

    external fun nativeIsDrivingMode(): Boolean

    external fun nativeHasActiveRemoteConnection(): Boolean

    external fun nativeGetSpeedKmh(): Float

    external fun nativeGetGear(): Int

    // Installs SIGSEGV/SIGABRT/SIGBUS/SIGFPE/SIGILL + std::terminate handlers that
    // persist a native backtrace to <dir>/crash_native_*.txt before the app dies.
    external fun nativeInstallCrashHandler(dir: String)
}
