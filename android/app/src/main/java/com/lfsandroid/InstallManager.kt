package com.lfsandroid

import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import java.io.File
import java.io.IOException
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicBoolean

enum class InstallStage { IDLE, PREPARING, DOWNLOADING, PAUSED, EXTRACTING, VERIFYING, READY, ERROR }

enum class InstallError { NO_SPACE, NETWORK, EXTRACT, VERIFY, STORAGE, OTHER }

data class InstallState(
    val stage: InstallStage = InstallStage.IDLE,
    /** Download progress (bytes) while DOWNLOADING/PAUSED; compressed bytes consumed while EXTRACTING. */
    val done: Long = 0,
    val total: Long = 0,
    val bytesPerSec: Long = 0,
    val etaSeconds: Long = -1,
    val filesDone: Int = 0,
    val filesTotal: Int = 0,
    val currentFile: String = "",
    val error: InstallError? = null,
    val errorDetail: String = "",
    val needBytes: Long = 0,
    val freeBytes: Long = 0,
    /** Phase the PAUSED state will continue with. */
    val pausedDuring: InstallStage = InstallStage.DOWNLOADING,
    val note: String = ""
) {
    val percent: Int get() = if (total > 0) ((done * 100) / total).toInt().coerceIn(0, 100) else 0
    val active: Boolean
        get() = stage == InstallStage.PREPARING || stage == InstallStage.DOWNLOADING ||
            stage == InstallStage.EXTRACTING || stage == InstallStage.VERIFYING
}

/**
 * Download -> extract -> verify pipeline for the official LFS installer.
 *
 * The pipeline is idempotent: every phase looks at what is already on disk, so after a pause,
 * a network failure or even process death it can simply be started again and continues
 * (HTTP Range for the download, skip-existing for extraction).
 */
object InstallManager {
    interface Listener {
        fun onInstallStateChanged(state: InstallState)
    }

    private val main = Handler(Looper.getMainLooper())
    private val listeners = CopyOnWriteArrayList<Listener>()
    private val running = AtomicBoolean(false)

    @Volatile var state: InstallState = InstallState()
        private set

    @Volatile private var pauseRequested = false
    @Volatile private var cancelRequested = false
    @Volatile private var downloader: LfsDownloader? = null

    fun addListener(l: Listener) {
        listeners.addIfAbsent(l)
    }

    fun removeListener(l: Listener) {
        listeners.remove(l)
    }

    private fun publish(s: InstallState) {
        state = s
        main.post { for (l in listeners) l.onInstallStateChanged(s) }
    }

    // ---- locations -----------------------------------------------------------------------

    private fun baseDir(ctx: Context): File = ctx.getExternalFilesDir(null) ?: ctx.filesDir
    fun installerFile(ctx: Context) = File(File(baseDir(ctx), "installer"), InstallerSource.FILE_NAME)
    fun stagingDir(ctx: Context) = File(baseDir(ctx), "LFS_staging")
    fun targetDir(ctx: Context) = File(baseDir(ctx), "LFS")

    /** Derive the idle state from what is on disk (called when the UI starts). */
    fun refreshFromDisk(ctx: Context) {
        if (running.get() || state.stage == InstallStage.READY) return
        val dl = LfsDownloader(InstallerSource.URL, installerFile(ctx), userAgent())
        val bytes = dl.partialBytes()
        val total = dl.knownTotal()
        val installer = installerFile(ctx)
        val complete = installer.isFile && installer.length() >= InstallerSource.MIN_VALID_SIZE &&
            (total == 0L || total == installer.length())
        publish(
            when {
                complete -> InstallState(
                    InstallStage.PAUSED, done = installer.length(), total = installer.length(),
                    pausedDuring = InstallStage.EXTRACTING
                )
                bytes > 0 && total > 0 -> InstallState(
                    InstallStage.PAUSED, done = bytes, total = total, pausedDuring = InstallStage.DOWNLOADING
                )
                else -> InstallState()
            }
        )
    }

    private fun userAgent() = "LFS-Android/${BuildConfig.APP_VERSION} (Android ${Build.VERSION.RELEASE})"

    // ---- control -------------------------------------------------------------------------

    /** Start or resume. Must be called from a foreground context (button / notification action). */
    fun start(ctx: Context) {
        if (!BuildConfig.ENABLE_AUTO_INSTALLER) {
            publish(
                InstallState(
                    InstallStage.ERROR,
                    error = InstallError.OTHER,
                    errorDetail = "Automatic installer is disabled in this build; use Import LFS Folder."
                )
            )
            return
        }
        val i = Intent(ctx, InstallService::class.java).setAction(InstallService.ACTION_START)
        try {
            if (Build.VERSION.SDK_INT >= 26) ctx.startForegroundService(i) else ctx.startService(i)
        } catch (e: Exception) {
            publish(InstallState(InstallStage.ERROR, error = InstallError.OTHER, errorDetail = e.message ?: "service start failed"))
        }
    }

    fun pause() {
        pauseRequested = true
        downloader?.pause()
    }

    fun cancel(ctx: Context) {
        cancelRequested = true
        downloader?.cancel()
        if (!running.get()) {
            cleanup(ctx.applicationContext)
            publish(InstallState())
        }
    }

    fun dismissError() {
        if (state.stage == InstallStage.ERROR || state.stage == InstallStage.READY) publish(InstallState())
    }

    private fun cleanup(ctx: Context) {
        LfsDownloader(InstallerSource.URL, installerFile(ctx), userAgent()).deletePartial()
        installerFile(ctx).delete()
        stagingDir(ctx).deleteRecursively()
    }

    // ---- pipeline (runs on the service worker thread) --------------------------------------

    fun runPipeline(appCtx: Context) {
        if (!running.compareAndSet(false, true)) return
        pauseRequested = false
        cancelRequested = false
        val pm = appCtx.getSystemService(Context.POWER_SERVICE) as PowerManager
        val wl = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "lfsandroid:installer")
        wl.setReferenceCounted(false)
        wl.acquire(6L * 60 * 60 * 1000)
        try {
            execute(appCtx)
        } catch (t: Throwable) {
            publish(InstallState(InstallStage.ERROR, error = InstallError.OTHER, errorDetail = t.toString()))
        } finally {
            runCatching { if (wl.isHeld) wl.release() }
            downloader = null
            running.set(false)
        }
    }

    private fun stopped(ctx: Context, during: InstallStage): Boolean {
        if (cancelRequested) {
            cleanup(ctx)
            publish(InstallState())
            return true
        }
        if (pauseRequested) {
            publish(state.copy(stage = InstallStage.PAUSED, pausedDuring = during, bytesPerSec = 0, etaSeconds = -1))
            return true
        }
        return false
    }

    private fun execute(ctx: Context) {
        publish(InstallState(InstallStage.PREPARING))
        val installer = installerFile(ctx)
        installer.parentFile?.mkdirs()
        val staging = stagingDir(ctx)
        val dl = LfsDownloader(InstallerSource.URL, installer, userAgent())
        downloader = dl

        // Space check: remaining download + unpacked size.
        run {
            val partial = dl.partialBytes()
            val total = dl.knownTotal().takeIf { it > 0 } ?: 560L * 1024 * 1024
            val installerComplete = installer.isFile && installer.length() >= InstallerSource.MIN_VALID_SIZE
            val stagedAlready = if (staging.isDirectory) dirSize(staging) else 0L
            val need = (if (installerComplete) 0L else (total - partial).coerceAtLeast(0L)) +
                (InstallerSource.INSTALLED_SIZE_ESTIMATE - stagedAlready).coerceAtLeast(0L)
            val free = installer.parentFile!!.usableSpace
            if (free < need) {
                publish(InstallState(InstallStage.ERROR, error = InstallError.NO_SPACE, needBytes = need, freeBytes = free))
                return
            }
        }

        // ---- download ----
        var attempt = 0
        while (true) {
            if (stopped(ctx, InstallStage.DOWNLOADING)) return
            val t0 = System.currentTimeMillis()
            try {
                val outcome = dl.run { p ->
                    val eta = if (p.bytesPerSec > 0) (p.total - p.downloaded) / p.bytesPerSec else -1L
                    publish(
                        InstallState(
                            InstallStage.DOWNLOADING, done = p.downloaded, total = p.total,
                            bytesPerSec = p.bytesPerSec, etaSeconds = eta
                        )
                    )
                }
                when (outcome) {
                    LfsDownloader.Outcome.COMPLETED -> break
                    LfsDownloader.Outcome.PAUSED -> {
                        pauseRequested = true
                        stopped(ctx, InstallStage.DOWNLOADING)
                        return
                    }
                    LfsDownloader.Outcome.CANCELLED -> {
                        cancelRequested = true
                        stopped(ctx, InstallStage.DOWNLOADING)
                        return
                    }
                }
            } catch (e: IOException) {
                if (stopped(ctx, InstallStage.DOWNLOADING)) return
                // Reset the retry budget after a reasonably long successful stretch.
                if (System.currentTimeMillis() - t0 > 60_000) attempt = 0
                attempt++
                if (attempt > 8) {
                    publish(
                        state.copy(stage = InstallStage.ERROR, error = InstallError.NETWORK, errorDetail = e.message ?: "", bytesPerSec = 0)
                    )
                    return
                }
                publish(state.copy(stage = InstallStage.DOWNLOADING, bytesPerSec = 0, etaSeconds = -1, note = "retry $attempt"))
                var waitMs = minOf(30_000L, 1_000L shl attempt)
                while (waitMs > 0 && !pauseRequested && !cancelRequested) {
                    Thread.sleep(250)
                    waitMs -= 250
                }
            }
        }
        downloader = null
        if (stopped(ctx, InstallStage.VERIFYING)) return

        // ---- verify installer SHA-256 before extraction ----
        publish(InstallState(InstallStage.VERIFYING, done = installer.length(), total = installer.length()))
        if (!installer.isFile || installer.length() != InstallerSource.EXPECTED_SIZE) {
            installer.delete()
            dl.deletePartial()
            publish(
                InstallState(
                    InstallStage.ERROR,
                    error = InstallError.VERIFY,
                    errorDetail = "Installer size mismatch (expected ${InstallerSource.EXPECTED_SIZE} bytes)"
                )
            )
            return
        }
        val actualSha256 = try {
            InstallerSource.computeSha256(installer) { !(pauseRequested || cancelRequested) }
        } catch (e: IOException) {
            publish(InstallState(InstallStage.ERROR, error = InstallError.VERIFY, errorDetail = e.message ?: "SHA-256 read failed"))
            return
        }
        if (actualSha256 == null) {
            stopped(ctx, InstallStage.EXTRACTING)
            return
        }
        if (!actualSha256.equals(InstallerSource.EXPECTED_SHA256, ignoreCase = true)) {
            installer.delete()
            dl.deletePartial()
            publish(
                InstallState(
                    InstallStage.ERROR,
                    error = InstallError.VERIFY,
                    errorDetail = "Installer SHA-256 mismatch (corrupted or tampered file)"
                )
            )
            return
        }
        if (stopped(ctx, InstallStage.EXTRACTING)) return

        // ---- extract ----
        publish(InstallState(InstallStage.EXTRACTING, total = installer.length()))
        var lastFilesTotal = 0
        val listener = InstallerNative.ProgressListener { inDone, inTotal, _, filesDone, filesTotal, current ->
            lastFilesTotal = filesTotal
            publish(
                InstallState(
                    InstallStage.EXTRACTING, done = inDone, total = inTotal,
                    filesDone = filesDone, filesTotal = filesTotal, currentFile = current
                )
            )
            !(pauseRequested || cancelRequested)
        }
        val err = InstallerNative.nativeExtract(installer.absolutePath, staging.absolutePath, 128L * 1024 * 1024, listener)
        if (err == InstallerNative.CANCELLED) {
            stopped(ctx, InstallStage.EXTRACTING)
            return
        }
        if (err.isNotEmpty()) {
            val noSpace = err.contains("free storage", true) || err.contains("No space", true)
            publish(
                InstallState(
                    InstallStage.ERROR,
                    error = if (noSpace) InstallError.NO_SPACE else InstallError.EXTRACT,
                    errorDetail = err,
                    needBytes = if (noSpace) InstallerSource.INSTALLED_SIZE_ESTIMATE else 0,
                    freeBytes = if (noSpace) staging.parentFile!!.usableSpace else 0
                )
            )
            return
        }

        // ---- verify ----
        publish(InstallState(InstallStage.VERIFYING, filesTotal = lastFilesTotal))
        val found = countFiles(staging)
        val problem = when {
            !File(staging, "LFS.exe").isFile || File(staging, "LFS.exe").length() == 0L -> "LFS.exe missing"
            !File(staging, "data/shaders").isDirectory -> "data/shaders missing"
            found < lastFilesTotal -> "expected $lastFilesTotal files, found $found"
            else -> null
        }
        if (problem != null) {
            publish(InstallState(InstallStage.ERROR, error = InstallError.VERIFY, errorDetail = problem))
            return
        }

        // ---- activate (never delete user data: an existing folder is kept as a backup) ----
        val target = targetDir(ctx)
        var backup: File? = null
        var note = ""
        if (target.exists()) {
            val bk = File(target.parentFile, "LFS.backup-" + SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date()))
            if (!target.renameTo(bk)) {
                publish(InstallState(InstallStage.ERROR, error = InstallError.STORAGE, errorDetail = "cannot move existing LFS folder"))
                return
            }
            backup = bk
            note = bk.name
        }
        if (!staging.renameTo(target)) {
            // Roll back the previous working LFS folder if activation failed so user data is never stranded.
            if (backup != null && !target.exists()) {
                backup.renameTo(target)
            }
            publish(InstallState(InstallStage.ERROR, error = InstallError.STORAGE, errorDetail = "cannot activate installed folder"))
            return
        }
        SettingsStore(ctx).gameDir = target.absolutePath
        installer.delete()
        LfsDownloader(InstallerSource.URL, installer, userAgent()).deletePartial()
        publish(InstallState(InstallStage.READY, filesDone = found, filesTotal = found, note = note))
    }

    private fun dirSize(d: File): Long {
        var s = 0L
        d.walkTopDown().forEach { if (it.isFile) s += it.length() }
        return s
    }

    private fun countFiles(d: File): Int = d.walkTopDown().count { it.isFile && !it.name.endsWith(".lfspart") }
}
