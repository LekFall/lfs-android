package com.lfsandroid

import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.util.Properties

/** Official LFS installer location (user-initiated download only). */
object InstallerSource {
    const val URL = "https://www.lfs.net/file_lfs.php?name=LFS_S3_7G_setup.exe"
    const val FILE_NAME = "LFS_S3_7G_setup.exe"

    /** Verified exact byte length of the official LFS_S3_7G_setup.exe installer. */
    const val EXPECTED_SIZE = 547_029_815L

    /** Verified SHA-256 of the official LFS_S3_7G_setup.exe installer (checked prior to extraction). */
    const val EXPECTED_SHA256 = "95f5af14cc79d0a0b1452d5cd257755f912b73dc06417434954ea06889848662"

    /** Sanity lower bound for a complete installer (the real one is ~547 MB). */
    const val MIN_VALID_SIZE = 100L * 1024 * 1024

    /** Approximate unpacked size of LFS S3 (1.56 GB) plus slack. */
    const val INSTALLED_SIZE_ESTIMATE = 1_700L * 1024 * 1024

    /** Computes streaming SHA-256 of [file]; returns null if [shouldContinue] aborts or on I/O error. */
    fun computeSha256(file: File, shouldContinue: () -> Boolean = { true }): String? {
        if (!file.isFile) return null
        val md = MessageDigest.getInstance("SHA-256")
        val buf = ByteArray(256 * 1024)
        FileInputStream(file).use { ins ->
            while (true) {
                if (!shouldContinue()) return null
                val n = ins.read(buf)
                if (n < 0) break
                md.update(buf, 0, n)
            }
        }
        return md.digest().joinToString("") { "%02x".format(it) }
    }
}

/**
 * Resumable HTTP downloader (Range / If-Range) writing to `<dest>.part`; on success the part
 * file is renamed to [dest]. Blocking: call [run] from a worker thread, stop it with [pause] or
 * [cancel] from any thread.
 */
class LfsDownloader(
    private val url: String,
    private val dest: File,
    private val userAgent: String
) {
    enum class Outcome { COMPLETED, PAUSED, CANCELLED }

    class Progress(val downloaded: Long, val total: Long, val bytesPerSec: Long)

    private val part = File(dest.path + ".part")
    private val meta = File(dest.path + ".meta")

    @Volatile private var stopRequest = 0 // 0 = none, 1 = pause, 2 = cancel
    @Volatile private var conn: HttpURLConnection? = null

    fun pause() = stop(1)
    fun cancel() = stop(2)

    private fun stop(kind: Int) {
        stopRequest = kind
        // Unblock a pending read.
        runCatching { conn?.disconnect() }
    }

    fun partialBytes(): Long = if (dest.isFile) dest.length() else if (part.isFile) part.length() else 0L

    fun knownTotal(): Long = loadMeta().getProperty("total")?.toLongOrNull() ?: 0L

    fun deletePartial() {
        part.delete()
        meta.delete()
    }

    private fun loadMeta(): Properties {
        val p = Properties()
        runCatching { meta.inputStream().use { p.load(it) } }
        return p
    }

    private fun saveMeta(total: Long, etag: String?, lastModified: String?) {
        val p = Properties()
        p.setProperty("url", url)
        p.setProperty("total", total.toString())
        if (etag != null) p.setProperty("etag", etag)
        if (lastModified != null) p.setProperty("lastModified", lastModified)
        runCatching { meta.outputStream().use { p.store(it, null) } }
    }

    private fun open(startAt: Long, validator: String?): HttpURLConnection {
        var target = URL(url)
        var hops = 0
        while (true) {
            if (target.protocol != "https") throw IOException("Refusing non-HTTPS URL: $target")
            val c = target.openConnection() as HttpURLConnection
            c.instanceFollowRedirects = false
            c.connectTimeout = 20_000
            c.readTimeout = 30_000
            c.setRequestProperty("User-Agent", userAgent)
            c.setRequestProperty("Accept-Encoding", "identity")
            if (startAt > 0) {
                c.setRequestProperty("Range", "bytes=$startAt-")
                if (validator != null) c.setRequestProperty("If-Range", validator)
            }
            conn = c
            val code = c.responseCode
            if (code in intArrayOf(301, 302, 303, 307, 308)) {
                val loc = c.getHeaderField("Location") ?: throw IOException("Redirect without Location")
                c.disconnect()
                if (++hops > 6) throw IOException("Too many redirects")
                target = URL(target, loc)
                continue
            }
            return c
        }
    }

    /**
     * Downloads until complete, paused or cancelled. Throws [IOException] on network/protocol
     * errors; the partial file is kept so the call can simply be repeated to resume.
     */
    @Throws(IOException::class)
    fun run(onProgress: (Progress) -> Unit): Outcome {
        stopRequest = 0
        dest.parentFile?.mkdirs()
        if (dest.isFile && dest.length() == InstallerSource.EXPECTED_SIZE) {
            val total = knownTotal()
            if (total == 0L || total == dest.length()) {
                onProgress(Progress(dest.length(), dest.length(), 0))
                return Outcome.COMPLETED
            }
            dest.delete()
        } else if (dest.isFile) {
            dest.delete()
        }

        var m = loadMeta()
        var existing = if (part.isFile) part.length() else 0L
        if (m.getProperty("url") != url) {
            deletePartial()
            existing = 0
            m = Properties()
        }
        val validator = m.getProperty("etag") ?: m.getProperty("lastModified")
        if (existing > 0 && validator == null) {
            // Cannot prove the remote file is unchanged: start over rather than corrupt it.
            deletePartial()
            existing = 0
        }

        val c = try {
            open(existing, validator)
        } catch (e: IOException) {
            if (stopRequest != 0) return stopOutcome()
            throw e
        }
        try {
            val code = c.responseCode
            var total: Long
            val append: Boolean
            when (code) {
                206 -> {
                    val cr = c.getHeaderField("Content-Range") ?: throw IOException("Missing Content-Range")
                    // bytes START-END/TOTAL
                    val rest = cr.removePrefix("bytes ").trim()
                    val start = rest.substringBefore('-').toLongOrNull()
                    total = rest.substringAfter('/').toLongOrNull() ?: -1L
                    if (start != existing) throw IOException("Server returned unexpected range: $cr")
                    append = true
                }
                200 -> {
                    total = c.contentLengthLong
                    append = false
                    existing = 0
                }
                416 -> {
                    // Our offset is outside the file: either complete or stale.
                    val known = knownTotal()
                    if (existing > 0 && known == existing) {
                        finish()
                        onProgress(Progress(existing, existing, 0))
                        return Outcome.COMPLETED
                    }
                    deletePartial()
                    throw IOException("Resume rejected by server (HTTP 416), restarting")
                }
                else -> throw IOException("HTTP $code")
            }
            if (total <= 0) throw IOException("Server did not report the file size")
            if (total != InstallerSource.EXPECTED_SIZE) {
                throw IOException("Unexpected installer size ($total bytes; expected ${InstallerSource.EXPECTED_SIZE})")
            }
            saveMeta(total, c.getHeaderField("ETag")?.takeIf { !it.startsWith("W/") },
                c.getHeaderField("Last-Modified"))

            var downloaded = existing
            val buf = ByteArray(128 * 1024)
            var lastTick = System.nanoTime()
            var lastBytes = downloaded
            var speed = 0.0
            onProgress(Progress(downloaded, total, 0))
            FileOutputStream(part, append).use { out ->
                c.inputStream.use { ins ->
                    while (true) {
                        if (stopRequest != 0) return stopOutcome()
                        val n = try {
                            ins.read(buf)
                        } catch (e: IOException) {
                            if (stopRequest != 0) return stopOutcome()
                            throw e
                        }
                        if (n < 0) break
                        out.write(buf, 0, n)
                        downloaded += n
                        val now = System.nanoTime()
                        val dt = (now - lastTick) / 1e9
                        if (dt >= 0.5) {
                            val inst = (downloaded - lastBytes) / dt
                            speed = if (speed == 0.0) inst else speed * 0.7 + inst * 0.3
                            lastTick = now
                            lastBytes = downloaded
                            onProgress(Progress(downloaded, total, speed.toLong()))
                        }
                    }
                }
                out.flush()
                runCatching { out.fd.sync() }
            }
            if (downloaded != total) throw IOException("Connection closed early ($downloaded of $total bytes)")
            finish()
            onProgress(Progress(total, total, 0))
            return Outcome.COMPLETED
        } finally {
            runCatching { c.disconnect() }
            conn = null
        }
    }

    private fun stopOutcome() = if (stopRequest == 2) Outcome.CANCELLED else Outcome.PAUSED

    private fun finish() {
        if (dest.exists()) dest.delete()
        if (!part.renameTo(dest)) throw IOException("Cannot finalize download")
    }
}
