package com.lfsandroid

import android.content.Context

enum class SteeringMode(val label: String) {
    SLIDER("Analog Slider"),
    WHEEL("Virtual Wheel"),
    TILT("Gyro / Tilt"),
    BUTTONS("Steer Buttons")
}

// All presets satisfy LFS's minimum D3D9 display mode requirement (>= 640x480)
enum class ResolutionPreset(val label: String, val width: Int, val height: Int) {
    PERF_480P_43("640x480 (Ultra Fast)", 640, 480),
    BALANCED_480P("854x480 (Helio G99 Balanced)", 854, 480),
    SHARP_540P("960x540 (Sharp)", 960, 540),
    HD_720P("1280x720 (HD)", 1280, 720)
}

class SettingsStore(context: Context) {
    private val prefs = context.getSharedPreferences("lfs_android_prefs", Context.MODE_PRIVATE)

    var gameDir: String
        get() = prefs.getString("game_dir", "") ?: ""
        set(v) = prefs.edit().putString("game_dir", v).apply()

    var resolution: ResolutionPreset
        get() = ResolutionPreset.entries.getOrElse(prefs.getInt("res_preset", 1)) { ResolutionPreset.BALANCED_480P }
        set(v) = prefs.edit().putInt("res_preset", v.ordinal).apply()

    var steeringMode: SteeringMode
        get() = SteeringMode.entries.getOrElse(prefs.getInt("steer_mode", 0)) { SteeringMode.SLIDER }
        set(v) = prefs.edit().putInt("steer_mode", v.ordinal).apply()

    var steerSensitivity: Float
        get() = prefs.getFloat("steer_sens", 1.0f)
        set(v) = prefs.edit().putFloat("steer_sens", v).apply()

    var steerGamma: Float
        get() = prefs.getFloat("steer_gamma", 1.35f)
        set(v) = prefs.edit().putFloat("steer_gamma", v).apply()

    var showClutch: Boolean
        get() = prefs.getBoolean("show_clutch", false)
        set(v) = prefs.edit().putBoolean("show_clutch", v).apply()

    var showFps: Boolean
        get() = prefs.getBoolean("show_fps", true)
        set(v) = prefs.edit().putBoolean("show_fps", v).apply()
}
