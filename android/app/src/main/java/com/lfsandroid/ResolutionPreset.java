package com.lfsandroid;

// Preserved enum kept compatible with diagnostics & custom resolutions (>= 640x480 LFS minimum)
public enum ResolutionPreset {
    PERF_480P_43("640x480 (Performance)", 640, 480),
    BALANCED_480P("854x480 (Balanced)", 854, 480),
    SHARP_540P("960x540 (Sharp)", 960, 540),
    HD_720P("1280x720 (Quality HD)", 1280, 720);

    public final String label;
    public final int width;
    public final int height;

    ResolutionPreset(String label, int width, int height) {
        this.label = label;
        this.width = width;
        this.height = height;
    }
}
