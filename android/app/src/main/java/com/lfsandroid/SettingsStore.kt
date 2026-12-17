package com.lfsandroid

import android.content.Context

enum class SteeringMode(val label: String, val shortLabel: String) {
    WHEEL("Touch Wheel", "Wheel"),
    SLIDER("Analog Slider", "Slider"),
    TILT("Tilt / Gyro", "Tilt"),
    BUTTONS("Left / Right", "Buttons")
}

enum class GearboxMode(val id: Int, val label: String) {
    AUTO(0, "Automatic"),
    MANUAL(1, "Manual (Paddles)")
}

enum class ControlLayout(val label: String) {
    STANDARD("Steer Left • Pedals Right"),
    MIRRORED("Pedals Left • Steer Right"),
    RAISED("Raised (Gesture Bar Safe)")
}

// Preserved enum kept compatible with diagnostics & custom resolutions (>= 640x480 LFS minimum)
enum class ResolutionPreset(val label: String, val width: Int, val height: Int) {
    PERF_480P_43("640x480 (Performance)", 640, 480),
    BALANCED_480P("854x480 (Balanced)", 854, 480),
    SHARP_540P("960x540 (Sharp)", 960, 540),
    HD_720P("1280x720 (Quality HD)", 1280, 720)
}

class SettingsStore(context: Context) {
    private val prefs = context.getSharedPreferences("lfs_android_prefs", Context.MODE_PRIVATE)

    fun ensureAutoConfigured(hw: DeviceHardwareInfo) {
        if (!prefs.getBoolean("a6_profile_init", false)) {
            val hasOldRes = prefs.contains("res_preset")
            if (!hasOldRes) {
                graphicsProfile = hw.recommendedProfile
            } else {
                // Migrate legacy res_preset gracefully while preserving user preference
                val oldRes = prefs.getInt("res_preset", 1)
                graphicsProfile = when (oldRes) {
                    0 -> GraphicsProfile.PERFORMANCE
                    3 -> GraphicsProfile.QUALITY
                    else -> GraphicsProfile.BALANCED
                }
            }
            // Out-of-the-box defaults: Auto Clutch ON, Automatic gearbox ready, auto HUD switching ON
            if (!prefs.contains("auto_clutch")) autoClutch = true
            if (!prefs.contains("gearbox_mode")) gearboxMode = GearboxMode.AUTO
            if (!prefs.contains("auto_switch_hud")) autoSwitchHud = true
            prefs.edit()
                .putBoolean("a6_profile_init", true)
                .putBoolean("cfg_profile_dirty", true)
                .putBoolean("v100_screen_sync", true)
                .apply()
        } else if (!prefs.getBoolean("v100_screen_sync", false)) {
            // One-time upgrade sync so cfg.txt Screen Info matches the selected profile (fixes 1280x720 staying at 854x480)
            prefs.edit()
                .putBoolean("cfg_profile_dirty", true)
                .putBoolean("v100_screen_sync", true)
                .apply()
        }
    }

    var gameDir: String
        get() = prefs.getString("game_dir", "") ?: ""
        set(v) = prefs.edit().putString("game_dir", v).apply()

    var graphicsProfile: GraphicsProfile
        get() = GraphicsProfile.entries.getOrElse(prefs.getInt("gfx_profile", 1)) { GraphicsProfile.BALANCED }
        set(v) {
            val resOrdinal = when (v) {
                GraphicsProfile.PERFORMANCE -> ResolutionPreset.PERF_480P_43.ordinal
                GraphicsProfile.BALANCED -> ResolutionPreset.BALANCED_480P.ordinal
                GraphicsProfile.QUALITY -> ResolutionPreset.HD_720P.ordinal
            }
            prefs.edit()
                .putInt("gfx_profile", v.ordinal)
                .putInt("res_preset", resOrdinal)
                .putBoolean("cfg_profile_dirty", true)
                .apply()
        }

    var cfgProfileDirty: Boolean
        get() = prefs.getBoolean("cfg_profile_dirty", false)
        set(v) = prefs.edit().putBoolean("cfg_profile_dirty", v).apply()

    val resolution: ResolutionPreset
        get() = when (graphicsProfile) {
            GraphicsProfile.PERFORMANCE -> ResolutionPreset.PERF_480P_43
            GraphicsProfile.BALANCED -> ResolutionPreset.BALANCED_480P
            GraphicsProfile.QUALITY -> ResolutionPreset.HD_720P
        }

    var steeringMode: SteeringMode
        get() = SteeringMode.entries.getOrElse(prefs.getInt("steer_mode_v2", 0)) { SteeringMode.WHEEL }
        set(v) = prefs.edit().putInt("steer_mode_v2", v.ordinal).apply()

    var gearboxMode: GearboxMode
        get() = GearboxMode.entries.getOrElse(prefs.getInt("gearbox_mode", 0)) { GearboxMode.AUTO }
        set(v) = prefs.edit().putInt("gearbox_mode", v.ordinal).apply()

    var autoClutch: Boolean
        get() = prefs.getBoolean("auto_clutch", true)
        set(v) = prefs.edit().putBoolean("auto_clutch", v).apply()

    var steerSensitivity: Float
        get() = prefs.getFloat("steer_sens", 1.0f).coerceIn(0.5f, 2.0f)
        set(v) = prefs.edit().putFloat("steer_sens", v.coerceIn(0.5f, 2.0f)).apply()

    var steerGamma: Float
        get() = prefs.getFloat("steer_gamma", 1.25f).coerceIn(0.8f, 2.2f)
        set(v) = prefs.edit().putFloat("steer_gamma", v.coerceIn(0.8f, 2.2f)).apply()

    var tiltDeadzone: Float
        get() = prefs.getFloat("tilt_deadzone", 0.04f).coerceIn(0.0f, 0.15f)
        set(v) = prefs.edit().putFloat("tilt_deadzone", v.coerceIn(0.0f, 0.15f)).apply()

    var tiltInvert: Boolean
        get() = prefs.getBoolean("tilt_invert", false)
        set(v) = prefs.edit().putBoolean("tilt_invert", v).apply()

    var controlScale: Float
        get() = prefs.getFloat("ctrl_scale", 1.0f).coerceIn(0.8f, 1.3f)
        set(v) = prefs.edit().putFloat("ctrl_scale", v.coerceIn(0.8f, 1.3f)).apply()

    var controlOpacity: Float
        get() = prefs.getFloat("ctrl_opacity", 0.85f).coerceIn(0.4f, 1.0f)
        set(v) = prefs.edit().putFloat("ctrl_opacity", v.coerceIn(0.4f, 1.0f)).apply()

    var controlLayout: ControlLayout
        get() = ControlLayout.entries.getOrElse(prefs.getInt("ctrl_layout", 0)) { ControlLayout.STANDARD }
        set(v) = prefs.edit().putInt("ctrl_layout", v.ordinal).apply()

    var autoSwitchHud: Boolean
        get() = prefs.getBoolean("auto_switch_hud", true)
        set(v) = prefs.edit().putBoolean("auto_switch_hud", v).apply()

    var showClutch: Boolean
        get() = prefs.getBoolean("show_clutch", false)
        set(v) = prefs.edit().putBoolean("show_clutch", v).apply()

    var showFps: Boolean
        get() = prefs.getBoolean("show_fps", true)
        set(v) = prefs.edit().putBoolean("show_fps", v).apply()

    var keepInBackground: Boolean
        get() = prefs.getBoolean("keep_in_background", true)
        set(v) = prefs.edit().putBoolean("keep_in_background", v).apply()

    var stopOnLowMemory: Boolean
        get() = prefs.getBoolean("stop_on_low_memory", true)
        set(v) = prefs.edit().putBoolean("stop_on_low_memory", v).apply()
}
