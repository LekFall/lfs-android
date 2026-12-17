package com.lfsandroid

import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import java.io.File
import java.io.FileOutputStream
import java.io.PrintWriter
import java.io.StringWriter
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Persistent crash diagnostics for Java/Kotlin, native crashes and ANRs.
 *
 * Files live in cacheDir/diagnostics/ and survive process death / app restarts:
 *   crash_java_<stamp>.txt    full Java/Kotlin stack + device/build info
 *   crash_native_<stamp>.txt  native signal + backtrace captured by the native crash handler
 *   anr_<stamp>.txt          main-thread stack when the UI thread hangs > 5 s
 *   app_death_<stamp>.txt     abnormal termination without an exception (SIGKILL/OOM/low-memory kill)
 *   last_start.txt           start marker; deleted on clean shutdown
 */
object CrashDiagnostics {
    private const val DIR_NAME = "diagnostics"
    private const val MAX_FILES = 24
    private const val MAX_EXPORT = 12
    private const val KEEP_DAYS = 14L
    private const val ANR_TIMEOUT_MS = 5000L

    private val stampFmt = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US)
    @Volatile private var installed = false
    private lateinit var appContext: Context

    @Volatile private var dispatchStartMs = 0L
    @Volatile private var anrWrittenForDispatch = false

    fun install(context: Context) {
        if (installed) return
        installed = true
        appContext = context.applicationContext
        val dir = dir()
        dir.mkdirs()
        recordStartMarker()
        prune()

        val prev = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
            runCatching { writeJavaCrash(thread, throwable) }
            prev?.uncaughtException(thread, throwable)
        }

        // Main-thread hang detector: track Looper dispatch start/finish and sample the
        // main thread stack from a monitor thread when a dispatched message never finishes.
        Looper.getMainLooper().setMessageLogging { msg ->
            when {
                msg == null -> {}
                msg.startsWith(">>>>> Dispatching") -> {
                    dispatchStartMs = System.currentTimeMillis()
                    anrWrittenForDispatch = false
                }
                msg.startsWith("<<<<< Finished") -> dispatchStartMs = 0L
            }
        }
        val monitor = HandlerThread("anr-monitor")
        monitor.start()
        val h = Handler(monitor.looper)
        val tick = object : Runnable {
            override fun run() {
                val start = dispatchStartMs
                if (start != 0L && !anrWrittenForDispatch &&
                    System.currentTimeMillis() - start >= ANR_TIMEOUT_MS
                ) {
                    anrWrittenForDispatch = true
                    val stack = Looper.getMainLooper().thread.stackTrace
                        .joinToString("\n") { "    at $it" }
                    val elapsed = System.currentTimeMillis() - start
                    runCatching {
                        writeFile("anr_${stamp()}.txt", buildString {
                            appendLine("=== UI THREAD HANG ${stamp()} (${elapsed} ms without finishing dispatch) ===")
                            appendLine(deviceHeader())
                            appendLine("main thread stack:")
                            appendLine(stack)
                        })
                    }
                }
                h.postDelayed(this, 1000L)
            }
        }
        h.postDelayed(tick, 1000L)
    }

    fun dir(): File = File(appContext.cacheDir, DIR_NAME)

    private fun stamp(): String = stampFmt.format(Date())

    private fun deviceHeader(): String = buildString {
        appendLine("Build: ${BuildConfig.APP_VERSION} (${BuildConfig.VERSION_CODE})")
        appendLine("Device: ${Build.MANUFACTURER} ${Build.MODEL} (${Build.DEVICE})")
        appendLine("Android: ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT}) ABIs=${Build.SUPPORTED_ABIS.joinToString()}")
        append("Time: ${Date()}")
    }

    private fun recordStartMarker() {
        val pid = android.os.Process.myPid()
        val marker = File(dir(), "last_start.txt")
        if (marker.isFile) {
            val prevText = runCatching { marker.readText() }.getOrDefault("")
            val prevPid = Regex("pid=(\\d+)").find(prevText)?.groupValues?.get(1)?.toIntOrNull()
            if (prevPid != null && prevPid != pid && !ProcessDeath.isProcessAlive(prevPid)) {
                // Previous session died without a clean shutdown and without an uncaught
                // exception report (SIGKILL, OOM killer, native death before handlers ran).
                runCatching {
                    writeFile("app_death_${stamp()}.txt", buildString {
                        appendLine("=== ABNORMAL APP TERMINATION ${stamp()} ===")
                        appendLine(deviceHeader())
                        appendLine("previous session: $prevText")
                    })
                }
            }
            marker.delete()
        }
        runCatching { marker.writeText("started=${Date()} pid=$pid build=${BuildConfig.APP_VERSION}\n") }
        Runtime.getRuntime().addShutdownHook(Thread {
            runCatching { File(dir(), "last_start.txt").delete() }
        })
    }

    fun writeJavaCrash(thread: Thread, t: Throwable) {
        val sw = StringWriter()
        t.printStackTrace(PrintWriter(sw))
        writeFile("crash_java_${stamp()}.txt", buildString {
            appendLine("=== JAVA/KOTLIN CRASH ${stamp()} ===")
            appendLine("Thread: ${thread.name} (id=${thread.id})")
            appendLine(deviceHeader())
            appendLine("--- stack trace ---")
            append(sw.toString())
        })
    }

    fun writeNativeCrash(signal: Int, code: Int, faultAddr: Long, backtrace: String) {
        writeFile("crash_native_${stamp()}.txt", buildString {
            appendLine("=== NATIVE CRASH ${stamp()} ===")
            appendLine("Signal: $signal code=$code fault_addr=0x${java.lang.Long.toHexString(faultAddr)}")
            appendLine(deviceHeader())
            appendLine("--- backtrace ---")
            append(backtrace)
        })
    }

    private fun writeFile(name: String, content: String) {
        FileOutputStream(File(dir(), name), false).use { it.write(content.toByteArray()) }
        prune()
    }

    private fun prune() {
        val cutoff = System.currentTimeMillis() - KEEP_DAYS * 24L * 3600L * 1000L
        val files = dir().listFiles()?.sortedByDescending { it.lastModified() } ?: return
        var kept = 0
        for (f in files) {
            if (f.name == "last_start.txt") continue
            kept++
            if (kept > MAX_FILES || f.lastModified() < cutoff) f.delete()
        }
    }

    /** Diagnostic files for the manual export zip (newest first). */
    fun filesForExport(): List<File> =
        dir().listFiles()
            ?.filter { it.name != "last_start.txt" && it.length() > 0 }
            ?.sortedByDescending { it.lastModified() }
            ?.take(MAX_EXPORT)
            ?: emptyList()

    /** One-line summary for device_info.txt. */
    fun summary(): String {
        val files = dir().listFiles()?.filter { it.name != "last_start.txt" } ?: return "none"
        if (files.isEmpty()) return "none"
        return files.sortedByDescending { it.lastModified() }
            .take(6)
            .joinToString(", ") { "${it.name}(${it.length()}B)" }
    }
}

object ProcessDeath {
    fun isProcessAlive(pid: Int): Boolean {
        if (pid <= 0) return false
        val stat = File("/proc/$pid/stat")
        if (!stat.isFile) return false
        return runCatching {
            // Field after the last ')' is process state; "Z" means zombie (dead).
            val state = stat.readText().substringAfterLast(')').trim().firstOrNull()
            state != 'Z'
        }.getOrDefault(false)
    }
}
