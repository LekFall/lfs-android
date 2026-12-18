package com.lfsandroid;

import android.content.Context;
import android.content.SharedPreferences;

public final class SettingsStore {
    private final SharedPreferences prefs;

    public SettingsStore(Context context) {
        this.prefs = context.getSharedPreferences("lfs_android_prefs", Context.MODE_PRIVATE);
    }

    public void ensureAutoConfigured(DeviceHardwareInfo hw) {
        if (!prefs.getBoolean("a6_profile_init", false)) {
            boolean hasOldRes = prefs.contains("res_preset");
            if (!hasOldRes) {
                setGraphicsProfile(hw.recommendedProfile);
            } else {
                int oldRes = prefs.getInt("res_preset", 1);
                if (oldRes == 0) {
                    setGraphicsProfile(GraphicsProfile.PERFORMANCE);
                } else if (oldRes == 3) {
                    setGraphicsProfile(GraphicsProfile.QUALITY);
                } else {
                    setGraphicsProfile(GraphicsProfile.BALANCED);
                }
            }
            if (!prefs.contains("auto_clutch")) setAutoClutch(true);
            if (!prefs.contains("gearbox_mode")) setGearboxMode(GearboxMode.AUTO);
            if (!prefs.contains("auto_switch_hud")) setAutoSwitchHud(true);
            prefs.edit()
                    .putBoolean("a6_profile_init", true)
                    .putBoolean("cfg_profile_dirty", true)
                    .putBoolean("v100_screen_sync", true)
                    .apply();
        } else if (!prefs.getBoolean("v100_screen_sync", false)) {
            prefs.edit()
                    .putBoolean("cfg_profile_dirty", true)
                    .putBoolean("v100_screen_sync", true)
                    .apply();
        }
    }

    public String getGameDir() {
        String s = prefs.getString("game_dir", "");
        return s != null ? s : "";
    }

    public void setGameDir(String v) {
        prefs.edit().putString("game_dir", v).apply();
    }

    public GraphicsProfile getGraphicsProfile() {
        return GraphicsProfile.fromOrdinal(prefs.getInt("gfx_profile", 1));
    }

    public void setGraphicsProfile(GraphicsProfile v) {
        int resOrdinal;
        switch (v) {
            case PERFORMANCE:
                resOrdinal = ResolutionPreset.PERF_480P_43.ordinal();
                break;
            case QUALITY:
                resOrdinal = ResolutionPreset.HD_720P.ordinal();
                break;
            case BALANCED:
            default:
                resOrdinal = ResolutionPreset.BALANCED_480P.ordinal();
                break;
        }
        prefs.edit()
                .putInt("gfx_profile", v.ordinal())
                .putInt("res_preset", resOrdinal)
                .putBoolean("cfg_profile_dirty", true)
                .apply();
    }

    public boolean isCfgProfileDirty() {
        return prefs.getBoolean("cfg_profile_dirty", false);
    }

    public void setCfgProfileDirty(boolean v) {
        prefs.edit().putBoolean("cfg_profile_dirty", v).apply();
    }

    public ResolutionPreset getResolution() {
        switch (getGraphicsProfile()) {
            case PERFORMANCE:
                return ResolutionPreset.PERF_480P_43;
            case QUALITY:
                return ResolutionPreset.HD_720P;
            case BALANCED:
            default:
                return ResolutionPreset.BALANCED_480P;
        }
    }

    public SteeringMode getSteeringMode() {
        return SteeringMode.fromOrdinal(prefs.getInt("steer_mode_v2", 0));
    }

    public void setSteeringMode(SteeringMode v) {
        prefs.edit().putInt("steer_mode_v2", v.ordinal()).apply();
    }

    public GearboxMode getGearboxMode() {
        return GearboxMode.fromOrdinal(prefs.getInt("gearbox_mode", 0));
    }

    public void setGearboxMode(GearboxMode v) {
        prefs.edit().putInt("gearbox_mode", v.ordinal()).apply();
    }

    public boolean isAutoClutch() {
        return prefs.getBoolean("auto_clutch", true);
    }

    public void setAutoClutch(boolean v) {
        prefs.edit().putBoolean("auto_clutch", v).apply();
    }

    public float getSteerSensitivity() {
        return clamp(prefs.getFloat("steer_sens", 1.0f), 0.5f, 2.0f);
    }

    public void setSteerSensitivity(float v) {
        prefs.edit().putFloat("steer_sens", clamp(v, 0.5f, 2.0f)).apply();
    }

    public float getSteerGamma() {
        return clamp(prefs.getFloat("steer_gamma", 1.25f), 0.8f, 2.2f);
    }

    public void setSteerGamma(float v) {
        prefs.edit().putFloat("steer_gamma", clamp(v, 0.8f, 2.2f)).apply();
    }

    public float getTiltDeadzone() {
        return clamp(prefs.getFloat("tilt_deadzone", 0.04f), 0.0f, 0.15f);
    }

    public void setTiltDeadzone(float v) {
        prefs.edit().putFloat("tilt_deadzone", clamp(v, 0.0f, 0.15f)).apply();
    }

    public boolean isTiltInvert() {
        return prefs.getBoolean("tilt_invert", false);
    }

    public void setTiltInvert(boolean v) {
        prefs.edit().putBoolean("tilt_invert", v).apply();
    }

    public float getControlScale() {
        return clamp(prefs.getFloat("ctrl_scale", 1.0f), 0.8f, 1.3f);
    }

    public void setControlScale(float v) {
        prefs.edit().putFloat("ctrl_scale", clamp(v, 0.8f, 1.3f)).apply();
    }

    public float getControlOpacity() {
        return clamp(prefs.getFloat("ctrl_opacity", 0.85f), 0.4f, 1.0f);
    }

    public void setControlOpacity(float v) {
        prefs.edit().putFloat("ctrl_opacity", clamp(v, 0.4f, 1.0f)).apply();
    }

    public ControlLayout getControlLayout() {
        return ControlLayout.fromOrdinal(prefs.getInt("ctrl_layout", 0));
    }

    public void setControlLayout(ControlLayout v) {
        prefs.edit().putInt("ctrl_layout", v.ordinal()).apply();
    }

    public boolean isAutoSwitchHud() {
        return prefs.getBoolean("auto_switch_hud", true);
    }

    public void setAutoSwitchHud(boolean v) {
        prefs.edit().putBoolean("auto_switch_hud", v).apply();
    }

    public boolean isShowClutch() {
        return prefs.getBoolean("show_clutch", false);
    }

    public void setShowClutch(boolean v) {
        prefs.edit().putBoolean("show_clutch", v).apply();
    }

    public boolean isShowFps() {
        return prefs.getBoolean("show_fps", true);
    }

    public void setShowFps(boolean v) {
        prefs.edit().putBoolean("show_fps", v).apply();
    }

    public boolean isKeepInBackground() {
        return prefs.getBoolean("keep_in_background", true);
    }

    public void setKeepInBackground(boolean v) {
        prefs.edit().putBoolean("keep_in_background", v).apply();
    }

    public boolean isStopOnLowMemory() {
        return prefs.getBoolean("stop_on_low_memory", true);
    }

    public void setStopOnLowMemory(boolean v) {
        prefs.edit().putBoolean("stop_on_low_memory", v).apply();
    }

    private static float clamp(float v, float min, float max) {
        return Math.max(min, Math.min(max, v));
    }
}
