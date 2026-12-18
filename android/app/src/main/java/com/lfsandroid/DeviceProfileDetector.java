package com.lfsandroid;

import android.app.ActivityManager;
import android.content.Context;
import android.content.SharedPreferences;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.os.Build;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class DeviceProfileDetector {
    private static final Pattern ADRENO_RX = Pattern.compile("adreno[^\\d]*(\\d{3,4})");
    private static final Pattern MALI_G_RX = Pattern.compile("mali-g(\\d{2,3})");
    private static final Pattern XCLIPSE_RX = Pattern.compile("xclipse[^\\d]*(\\d{3})");

    private static final class GpuCaps {
        final String renderer;
        final int maxTex;
        final int glesVersion;

        GpuCaps(String renderer, int maxTex, int glesVersion) {
            this.renderer = renderer;
            this.maxTex = maxTex;
            this.glesVersion = glesVersion;
        }
    }

    private DeviceProfileDetector() {}

    public static DeviceHardwareInfo detect(Context context) {
        ActivityManager am = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
        am.getMemoryInfo(mi);
        long totalRamMb = mi.totalMem / (1024L * 1024L);
        int cores = Math.max(1, Runtime.getRuntime().availableProcessors());
        int maxMhz = readMaxCpuMhz(cores);

        String soc = Build.HARDWARE;
        if (Build.VERSION.SDK_INT >= 31 && Build.SOC_MODEL != null
                && !Build.SOC_MODEL.trim().isEmpty() && !"unknown".equals(Build.SOC_MODEL)) {
            soc = Build.SOC_MODEL;
        }

        int reqGles = am.getDeviceConfigurationInfo().reqGlEsVersion;
        GpuCaps gpuCaps = probeGpuCapsCached(context, reqGles);
        GpuTier gpuTier = classifyGpu(gpuCaps.renderer, gpuCaps.maxTex, gpuCaps.glesVersion);

        boolean cpuOkForBalanced = (maxMhz >= 1900 || maxMhz <= 0) && cores >= 6;
        boolean cpuOkForQuality = (maxMhz >= 2400 || maxMhz <= 0) && cores >= 8;
        GraphicsProfile rec;
        if (gpuTier == GpuTier.ENTRY) {
            rec = GraphicsProfile.PERFORMANCE;
        } else if (gpuTier == GpuTier.HIGH && totalRamMb >= 5500 && cpuOkForQuality) {
            rec = GraphicsProfile.QUALITY;
        } else if (gpuTier == GpuTier.UNKNOWN && maxMhz >= 2750 && totalRamMb >= 7000 && cores >= 8) {
            rec = GraphicsProfile.QUALITY;
        } else if ((gpuTier == GpuTier.MID || gpuTier == GpuTier.HIGH) && totalRamMb >= 3500 && cpuOkForBalanced) {
            rec = GraphicsProfile.BALANCED;
        } else if (gpuTier == GpuTier.UNKNOWN && totalRamMb >= 4500 && cpuOkForBalanced) {
            rec = GraphicsProfile.BALANCED;
        } else {
            rec = GraphicsProfile.PERFORMANCE;
        }

        long ramGb = Math.max(1L, (totalRamMb + 512L) / 1024L);
        String gpuShort = gpuCaps.renderer.isEmpty() ? soc : gpuCaps.renderer;
        String mhzStr = maxMhz > 0
                ? String.format(Locale.US, "%.1f GHz", maxMhz / 1000.0)
                : (cores + "-core");
        String summary = gpuShort + " • " + ramGb + " GB RAM • " + mhzStr;

        return new DeviceHardwareInfo(
                soc, gpuCaps.renderer, gpuCaps.maxTex, totalRamMb, cores, maxMhz, gpuTier, rec, summary
        );
    }

    static GpuTier classifyGpu(String rendererRaw, int maxTex, int reqGlesVersion) {
        if (reqGlesVersion < 0x30000 || (maxTex >= 1 && maxTex <= 2047)) {
            return GpuTier.ENTRY;
        }
        String r = rendererRaw == null ? "" : rendererRaw.toLowerCase(Locale.US).trim();
        if (r.isEmpty()) return GpuTier.UNKNOWN;

        Matcher m = ADRENO_RX.matcher(r);
        if (m.find()) {
            try {
                int num = Integer.parseInt(m.group(1));
                if (num >= 710 || (num >= 650 && num <= 699)) return GpuTier.HIGH;
                if ((num >= 618 && num <= 649) || (num >= 540 && num <= 599)) return GpuTier.MID;
                return GpuTier.ENTRY;
            } catch (NumberFormatException ignored) {
                return GpuTier.UNKNOWN;
            }
        }

        if (r.contains("immortalis")) return GpuTier.HIGH;
        m = MALI_G_RX.matcher(r);
        if (m.find()) {
            try {
                int num = Integer.parseInt(m.group(1));
                if (num >= 710 || (num >= 77 && num <= 99) || num == 610 || num == 615) return GpuTier.HIGH;
                if (num >= 57 && num <= 76) return GpuTier.MID;
                return GpuTier.ENTRY;
            } catch (NumberFormatException ignored) {
                return GpuTier.UNKNOWN;
            }
        }
        if (r.contains("mali-t") || r.contains("mali-4")) return GpuTier.ENTRY;

        m = XCLIPSE_RX.matcher(r);
        if (m.find()) {
            try {
                int num = Integer.parseInt(m.group(1));
                return num >= 900 ? GpuTier.HIGH : GpuTier.MID;
            } catch (NumberFormatException ignored) {
                return GpuTier.MID;
            }
        }

        if (r.contains("powervr")) {
            if (r.contains("ge8") || r.contains("ge7") || r.contains("sgx")) return GpuTier.ENTRY;
            if (r.contains("bxm") || r.contains("cxt") || r.contains("dxt") || r.contains("gm9")) return GpuTier.MID;
            return GpuTier.ENTRY;
        }

        if (r.contains("tegra")) return GpuTier.MID;
        return GpuTier.UNKNOWN;
    }

    private static GpuCaps probeGpuCapsCached(Context context, int reqGlesVersion) {
        SharedPreferences prefs = context.getSharedPreferences("lfs_hw_probe", Context.MODE_PRIVATE);
        String fp = Build.FINGERPRINT;
        if (fp != null && fp.equals(prefs.getString("fp", null))) {
            String ren = prefs.getString("renderer", "");
            int tex = prefs.getInt("max_tex", 0);
            if ((ren != null && !ren.isEmpty()) || tex > 0) {
                return new GpuCaps(ren != null ? ren : "", tex, reqGlesVersion);
            }
        }
        GpuCaps probed = probeGpuCapsEgl(reqGlesVersion);
        prefs.edit()
                .putString("fp", fp)
                .putString("renderer", probed.renderer)
                .putInt("max_tex", probed.maxTex)
                .apply();
        return probed;
    }

    private static GpuCaps probeGpuCapsEgl(int reqGlesVersion) {
        try {
            if (LfsNative.nativeIsRunning()) {
                return new GpuCaps("", 0, reqGlesVersion);
            }
        } catch (Throwable ignored) {}

        try {
            EGLDisplay dpy = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
            if (dpy == EGL14.EGL_NO_DISPLAY) return new GpuCaps("", 0, reqGlesVersion);
            int[] vers = new int[2];
            if (!EGL14.eglInitialize(dpy, vers, 0, vers, 1)) return new GpuCaps("", 0, reqGlesVersion);
            EGLSurface surf = EGL14.EGL_NO_SURFACE;
            EGLContext ctx = EGL14.EGL_NO_CONTEXT;
            try {
                int[] cfgAttrs = new int[]{
                        EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                        EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
                        EGL14.EGL_RED_SIZE, 8,
                        EGL14.EGL_GREEN_SIZE, 8,
                        EGL14.EGL_BLUE_SIZE, 8,
                        EGL14.EGL_NONE
                };
                EGLConfig[] cfgs = new EGLConfig[1];
                int[] nCfg = new int[1];
                if (!EGL14.eglChooseConfig(dpy, cfgAttrs, 0, cfgs, 0, 1, nCfg, 0)
                        || nCfg[0] <= 0 || cfgs[0] == null) {
                    return new GpuCaps("", 0, reqGlesVersion);
                }
                int[] pbufAttrs = new int[]{EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE};
                surf = EGL14.eglCreatePbufferSurface(dpy, cfgs[0], pbufAttrs, 0);
                int[] ctxAttrs = new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE};
                ctx = EGL14.eglCreateContext(dpy, cfgs[0], EGL14.EGL_NO_CONTEXT, ctxAttrs, 0);
                if (surf == EGL14.EGL_NO_SURFACE || ctx == EGL14.EGL_NO_CONTEXT) {
                    return new GpuCaps("", 0, reqGlesVersion);
                }
                if (!EGL14.eglMakeCurrent(dpy, surf, surf, ctx)) {
                    return new GpuCaps("", 0, reqGlesVersion);
                }
                String rawRenderer = GLES20.glGetString(GLES20.GL_RENDERER);
                String renderer = rawRenderer != null ? rawRenderer.trim() : "";
                int[] maxTexArr = new int[1];
                GLES20.glGetIntegerv(GLES20.GL_MAX_TEXTURE_SIZE, maxTexArr, 0);
                return new GpuCaps(renderer, maxTexArr[0], reqGlesVersion);
            } finally {
                EGL14.eglMakeCurrent(dpy, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
                if (ctx != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(dpy, ctx);
                if (surf != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(dpy, surf);
                // Do NOT call eglTerminate(EGL_DEFAULT_DISPLAY): Android HWUI shares the process-global display.
            }
        } catch (Throwable ignored) {
            return new GpuCaps("", 0, reqGlesVersion);
        }
    }

    private static int readMaxCpuMhz(int cores) {
        long bestKhz = 0L;
        int limit = Math.min(cores, 16);
        for (int i = 0; i < limit; i++) {
            File f = new File("/sys/devices/system/cpu/cpu" + i + "/cpufreq/cpuinfo_max_freq");
            if (f.isFile() && f.canRead()) {
                try (BufferedReader br = new BufferedReader(new FileReader(f))) {
                    String line = br.readLine();
                    if (line != null) {
                        long khz = Long.parseLong(line.trim());
                        if (khz > bestKhz) bestKhz = khz;
                    }
                } catch (Exception ignored) {}
            }
        }
        return (int) (bestKhz / 1000L);
    }
}
