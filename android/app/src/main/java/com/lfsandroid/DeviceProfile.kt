package com.lfsandroid

import android.app.ActivityManager
import android.content.Context
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.GLES20
import android.os.Build
import java.io.File
import java.util.Locale

enum class GraphicsProfile(
    val id: Int,
    val title: String,
    val subtitle: String,
    val width: Int,
    val height: Int
) {
    PERFORMANCE(0, "Performance", "640x480 • Max FPS", 640, 480),
    BALANCED(1, "Balanced", "854x480 • Crisp + Fast", 854, 480),
    QUALITY(2, "Quality", "1280x720 • Full Detail", 1280, 720)
}

enum class GpuTier { ENTRY, MID, HIGH, UNKNOWN }

data class DeviceHardwareInfo(
    val socName: String,
    val gpuRenderer: String,
    val maxTextureSize: Int,
    val totalRamMb: Long,
    val cpuCores: Int,
    val maxCoreMhz: Int,
    val gpuTier: GpuTier,
    val recommendedProfile: GraphicsProfile,
    val summaryLine: String
)

object DeviceProfileDetector {

    private data class GpuCaps(val renderer: String, val maxTex: Int, val glesVersion: Int)

    fun detect(context: Context): DeviceHardwareInfo {
        val am = context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
        val mi = ActivityManager.MemoryInfo()
        am.getMemoryInfo(mi)
        val totalRamMb = mi.totalMem / (1024L * 1024L)
        val cores = Runtime.getRuntime().availableProcessors().coerceAtLeast(1)
        val maxMhz = readMaxCpuMhz(cores)
        val soc = if (Build.VERSION.SDK_INT >= 31 && Build.SOC_MODEL.isNotBlank() && Build.SOC_MODEL != "unknown") {
            Build.SOC_MODEL
        } else {
            Build.HARDWARE
        }

        val gpuCaps = probeGpuCapsCached(context, am.deviceConfigurationInfo.reqGlEsVersion)
        val gpuTier = classifyGpu(gpuCaps.renderer, gpuCaps.maxTex, gpuCaps.glesVersion)

        // Universal GPU + RAM + CPU classification (never forces high resolution on weak GPUs):
        // - Quality (1280x720):     High-tier GPU + >= 5.5 GB usable RAM + >= 2.4 GHz (or unknown freq) + >= 8 cores
        // - Balanced (854x480):     Mid/High GPU + >= 3.5 GB usable RAM + >= 1.9 GHz (or unknown freq) + >= 6 cores,
        //                           or unknown GPU with solid mid-range RAM/CPU
        // - Performance (640x480):  Entry-level / older GPUs (Mali-G52/G31/T-series, Adreno 5xx/610, PowerVR GE8xxx),
        //                           low RAM (< 3.5 GB), or low-clock CPUs
        val cpuOkForBalanced = (maxMhz >= 1900 || maxMhz <= 0) && cores >= 6
        val cpuOkForQuality = (maxMhz >= 2400 || maxMhz <= 0) && cores >= 8
        val rec = when {
            gpuTier == GpuTier.ENTRY -> GraphicsProfile.PERFORMANCE
            gpuTier == GpuTier.HIGH && totalRamMb >= 5500 && cpuOkForQuality -> GraphicsProfile.QUALITY
            gpuTier == GpuTier.UNKNOWN && maxMhz >= 2750 && totalRamMb >= 7000 && cores >= 8 -> GraphicsProfile.QUALITY
            (gpuTier == GpuTier.MID || gpuTier == GpuTier.HIGH) && totalRamMb >= 3500 && cpuOkForBalanced -> GraphicsProfile.BALANCED
            gpuTier == GpuTier.UNKNOWN && totalRamMb >= 4500 && cpuOkForBalanced -> GraphicsProfile.BALANCED
            else -> GraphicsProfile.PERFORMANCE
        }

        val ramGb = ((totalRamMb + 512L) / 1024L).coerceAtLeast(1L)
        val gpuShort = gpuCaps.renderer.ifBlank { soc }
        val mhzStr = if (maxMhz > 0) String.format(Locale.US, "%.1f GHz", maxMhz / 1000.0) else "${cores}-core"
        val summary = "$gpuShort • ${ramGb} GB RAM • $mhzStr"

        return DeviceHardwareInfo(
            socName = soc,
            gpuRenderer = gpuCaps.renderer,
            maxTextureSize = gpuCaps.maxTex,
            totalRamMb = totalRamMb,
            cpuCores = cores,
            maxCoreMhz = maxMhz,
            gpuTier = gpuTier,
            recommendedProfile = rec,
            summaryLine = summary
        )
    }

    internal fun classifyGpu(rendererRaw: String, maxTex: Int, reqGlesVersion: Int): GpuTier {
        if (reqGlesVersion < 0x30000 || (maxTex in 1..2047)) return GpuTier.ENTRY
        val r = rendererRaw.lowercase(Locale.US).trim()
        if (r.isEmpty()) return GpuTier.UNKNOWN

        // Qualcomm Adreno
        Regex("""adreno[^\d]*(\d{3,4})""").find(r)?.let { m ->
            val num = m.groupValues[1].toIntOrNull() ?: return GpuTier.UNKNOWN
            return when {
                num >= 710 || num in 650..699 -> GpuTier.HIGH
                num in 618..649 || num in 540..599 -> GpuTier.MID
                else -> GpuTier.ENTRY // Adreno 505/506/508/509/512/610/612/616 etc.
            }
        }

        // ARM Immortalis / Mali
        if (r.contains("immortalis")) return GpuTier.HIGH
        Regex("""mali-g(\d{2,3})""").find(r)?.let { m ->
            val num = m.groupValues[1].toIntOrNull() ?: return GpuTier.UNKNOWN
            return when {
                num >= 710 || num in 77..99 || num == 610 || num == 615 -> GpuTier.HIGH
                num in 57..76 -> GpuTier.MID // Mali-G57, G68, G72, G76
                else -> GpuTier.ENTRY        // Mali-G31, G51, G52
            }
        }
        if (r.contains("mali-t") || r.contains("mali-4")) return GpuTier.ENTRY

        // Samsung Xclipse (RDNA)
        Regex("""xclipse[^\d]*(\d{3})""").find(r)?.let { m ->
            val num = m.groupValues[1].toIntOrNull() ?: return GpuTier.MID
            return if (num >= 900) GpuTier.HIGH else GpuTier.MID
        }

        // Imagination PowerVR
        if (r.contains("powervr")) {
            return when {
                r.contains("ge8") || r.contains("ge7") || r.contains("sgx") -> GpuTier.ENTRY
                r.contains("bxm") || r.contains("cxt") || r.contains("dxt") || r.contains("gm9") -> GpuTier.MID
                else -> GpuTier.ENTRY
            }
        }

        // NVIDIA Tegra
        if (r.contains("tegra")) return GpuTier.MID

        return GpuTier.UNKNOWN
    }

    private fun probeGpuCapsCached(context: Context, reqGlesVersion: Int): GpuCaps {
        val prefs = context.getSharedPreferences("lfs_hw_probe", Context.MODE_PRIVATE)
        val fp = Build.FINGERPRINT
        if (prefs.getString("fp", null) == fp) {
            val ren = prefs.getString("renderer", "") ?: ""
            val tex = prefs.getInt("max_tex", 0)
            if (ren.isNotEmpty() || tex > 0) {
                return GpuCaps(ren, tex, reqGlesVersion)
            }
        }
        val probed = probeGpuCapsEgl(reqGlesVersion)
        prefs.edit()
            .putString("fp", fp)
            .putString("renderer", probed.renderer)
            .putInt("max_tex", probed.maxTex)
            .apply()
        return probed
    }

    private fun probeGpuCapsEgl(reqGlesVersion: Int): GpuCaps {
        // Never touch EGL if a game session is already alive in this process.
        if (runCatching { LfsNative.nativeIsRunning() }.getOrDefault(false)) {
            return GpuCaps("", 0, reqGlesVersion)
        }
        return runCatching {
            val dpy = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
            if (dpy == EGL14.EGL_NO_DISPLAY) return GpuCaps("", 0, reqGlesVersion)
            val vers = IntArray(2)
            if (!EGL14.eglInitialize(dpy, vers, 0, vers, 1)) return GpuCaps("", 0, reqGlesVersion)
            var surf = EGL14.EGL_NO_SURFACE
            var ctx = EGL14.EGL_NO_CONTEXT
            try {
                val cfgAttrs = intArrayOf(
                    EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                    EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
                    EGL14.EGL_RED_SIZE, 8,
                    EGL14.EGL_GREEN_SIZE, 8,
                    EGL14.EGL_BLUE_SIZE, 8,
                    EGL14.EGL_NONE
                )
                val cfgs = arrayOfNulls<EGLConfig>(1)
                val nCfg = IntArray(1)
                if (!EGL14.eglChooseConfig(dpy, cfgAttrs, 0, cfgs, 0, 1, nCfg, 0) || nCfg[0] <= 0 || cfgs[0] == null) {
                    return GpuCaps("", 0, reqGlesVersion)
                }
                val pbufAttrs = intArrayOf(EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE)
                surf = EGL14.eglCreatePbufferSurface(dpy, cfgs[0], pbufAttrs, 0)
                val ctxAttrs = intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE)
                ctx = EGL14.eglCreateContext(dpy, cfgs[0], EGL14.EGL_NO_CONTEXT, ctxAttrs, 0)
                if (surf == EGL14.EGL_NO_SURFACE || ctx == EGL14.EGL_NO_CONTEXT) {
                    return GpuCaps("", 0, reqGlesVersion)
                }
                if (!EGL14.eglMakeCurrent(dpy, surf, surf, ctx)) {
                    return GpuCaps("", 0, reqGlesVersion)
                }
                val renderer = GLES20.glGetString(GLES20.GL_RENDERER)?.trim() ?: ""
                val maxTexArr = IntArray(1)
                GLES20.glGetIntegerv(GLES20.GL_MAX_TEXTURE_SIZE, maxTexArr, 0)
                GpuCaps(renderer, maxTexArr[0], reqGlesVersion)
            } finally {
                EGL14.eglMakeCurrent(dpy, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
                if (ctx != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(dpy, ctx)
                if (surf != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(dpy, surf)
                // Do NOT call eglTerminate(EGL_DEFAULT_DISPLAY): Android HWUI shares the process-global display.
            }
        }.getOrElse { GpuCaps("", 0, reqGlesVersion) }
    }

    private fun readMaxCpuMhz(cores: Int): Int {
        var bestKhz = 0L
        val limit = cores.coerceAtMost(16)
        for (i in 0 until limit) {
            val f = File("/sys/devices/system/cpu/cpu$i/cpufreq/cpuinfo_max_freq")
            if (f.isFile && f.canRead()) {
                val khz = runCatching { f.readText().trim().toLong() }.getOrDefault(0L)
                if (khz > bestKhz) bestKhz = khz
            }
        }
        return (bestKhz / 1000L).toInt()
    }
}
