package com.lfsandroid

import android.view.Surface

object LfsNative {
    init {
        System.loadLibrary("lfs_runtime")
    }

    external fun nativeStart(
        surface: Surface,
        gameDir: String,
        cacheDir: String,
        width: Int,
        height: Int
    ): Boolean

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
}
