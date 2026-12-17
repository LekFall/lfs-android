package com.lfsandroid

import android.app.ActivityManager
import android.content.Context
import android.os.Build
import java.io.File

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

data class DeviceHardwareInfo(
    val socName: String,
    val totalRamMb: Long,
    val cpuCores: Int,
    val maxCoreMhz: Int,
    val recommendedProfile: GraphicsProfile,
    val summaryLine: String
)

object DeviceProfileDetector {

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

        // Universal ARM64 classification:
        // - Quality:     flagship SoCs (>= 2.75 GHz prime/big core and >= 7 GB RAM)
        // - Balanced:    mid-range ARM64 like Helio G99 / Cortex-A76 (>= 1.95 GHz and >= 4.5 GB RAM)
        // - Performance: entry-level / older ARM64 (< 1.95 GHz or <= 4.5 GB RAM)
        val rec = when {
            maxMhz >= 2750 && totalRamMb >= 7000 && cores >= 8 -> GraphicsProfile.QUALITY
            (maxMhz >= 1950 || maxMhz <= 0) && totalRamMb >= 4500 && cores >= 6 -> GraphicsProfile.BALANCED
            else -> GraphicsProfile.PERFORMANCE
        }

        val ramGb = ((totalRamMb + 512L) / 1024L).coerceAtLeast(1L)
        val mhzStr = if (maxMhz > 0) String.format("%.1f GHz", maxMhz / 1000.0) else "${cores}-core"
        val summary = "$soc • ${ramGb} GB RAM • $mhzStr"

        return DeviceHardwareInfo(
            socName = soc,
            totalRamMb = totalRamMb,
            cpuCores = cores,
            maxCoreMhz = maxMhz,
            recommendedProfile = rec,
            summaryLine = summary
        )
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
