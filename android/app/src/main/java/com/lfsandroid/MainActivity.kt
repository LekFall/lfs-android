package com.lfsandroid

import android.app.ActivityManager
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.documentfile.provider.DocumentFile
import java.io.File
import java.io.FileOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import kotlin.concurrent.thread

class MainActivity : AppCompatActivity() {

    private lateinit var settings: SettingsStore
    private lateinit var statusText: TextView
    private lateinit var resBtn: Button
    private lateinit var steerBtn: Button
    private lateinit var clutchBtn: Button
    private lateinit var launchBtn: Button

    private val pickFolder = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri: Uri? ->
        if (uri != null) {
            importLfsFolder(uri)
        }
    }

    private val exportDiagZip = registerForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri: Uri? ->
        if (uri != null) {
            writeDiagnosticsZip(uri)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        settings = SettingsStore(this)

        // Preserve existing imported LFS game directory across APK upgrades
        val defaultDir = File(getExternalFilesDir(null), "LFS")
        if (settings.gameDir.isEmpty() || !isValidLfsDir(File(settings.gameDir))) {
            if (isValidLfsDir(defaultDir) || settings.gameDir.isEmpty()) {
                settings.gameDir = defaultDir.absolutePath
            }
        }

        val root = ScrollView(this).apply { setBackgroundColor(Color.parseColor("#0F1115")) }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(48, 36, 48, 36)
        }

        val title = TextView(this).apply {
            text = "LIVE FOR SPEED — ANDROID PORT (ARM64)"
            textSize = 24f
            setTextColor(Color.parseColor("#FF8C24"))
            setPadding(0, 0, 0, 8)
        }
        val subtitle = TextView(this).apply {
            text = "Native OpenGL ES 3.2 • DirectInput8 Touch Wheel • AAudio • Original LFS.exe Physics"
            textSize = 13f
            setTextColor(Color.parseColor("#9BA3B0"))
            setPadding(0, 0, 0, 24)
        }

        statusText = TextView(this).apply {
            textSize = 14f
            setTextColor(Color.WHITE)
            setBackgroundColor(Color.parseColor("#181C24"))
            setPadding(24, 20, 24, 20)
        }

        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, 20, 0, 12)
        }

        val importBtn = makeButton("Import LFS Folder", "#253042") {
            pickFolder.launch(null)
        }

        val exportBtn = makeButton("Export Logs (.zip)", "#243B34") {
            val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
            exportDiagZip.launch("lfs_android_diag_$stamp.zip")
        }

        launchBtn = makeButton("LAUNCH LFS", "#E66F12") {
            val dir = File(settings.gameDir)
            if (!isValidLfsDir(dir)) {
                Toast.makeText(this, "Place LFS.exe and data/ into ${dir.absolutePath} or tap Import LFS Folder", Toast.LENGTH_LONG).show()
                return@makeButton
            }
            startActivity(Intent(this, GameActivity::class.java))
        }

        btnRow.addView(importBtn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { rightMargin = 12 })
        btnRow.addView(exportBtn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { rightMargin = 12 })
        btnRow.addView(launchBtn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.3f))

        val settingsRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, 8, 0, 16)
        }
        resBtn = makeButton("", "#1E2430") {
            val next = (settings.resolution.ordinal + 1) % ResolutionPreset.entries.size
            settings.resolution = ResolutionPreset.entries[next]
            refreshUi()
        }
        steerBtn = makeButton("", "#1E2430") {
            val next = (settings.steeringMode.ordinal + 1) % SteeringMode.entries.size
            settings.steeringMode = SteeringMode.entries[next]
            refreshUi()
        }
        clutchBtn = makeButton("", "#1E2430") {
            settings.showClutch = !settings.showClutch
            refreshUi()
        }

        settingsRow.addView(resBtn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.3f).apply { rightMargin = 12 })
        settingsRow.addView(steerBtn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.0f).apply { rightMargin = 12 })
        settingsRow.addView(clutchBtn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.8f))

        val legalNote = TextView(this).apply {
            text = "Legal notice: No Live for Speed game files are bundled in this APK. Import your own legally obtained LFS 0.7G installation (LFS.exe + data/).\nDiagnostics: Tap 'Export Logs (.zip)' after a session to save runtime logs, deb.log, and hardware info."
            textSize = 12f
            setTextColor(Color.parseColor("#757F8F"))
            setPadding(0, 12, 0, 0)
        }

        col.addView(title)
        col.addView(subtitle)
        col.addView(statusText)
        col.addView(btnRow)
        col.addView(settingsRow)
        col.addView(legalNote)
        root.addView(col)
        setContentView(root)
        refreshUi()
    }

    override fun onResume() {
        super.onResume()
        refreshUi()
    }

    private fun makeButton(label: String, hexBg: String, onClick: () -> Unit): Button {
        return Button(this).apply {
            text = label
            setTextColor(Color.WHITE)
            setBackgroundColor(Color.parseColor(hexBg))
            gravity = Gravity.CENTER
            setPadding(16, 22, 16, 22)
            setOnClickListener { onClick() }
        }
    }

    private fun isValidLfsDir(dir: File): Boolean {
        return File(dir, "LFS.exe").isFile && File(dir, "data/shaders").isDirectory
    }

    private fun refreshUi() {
        val dir = File(settings.gameDir)
        val ready = isValidLfsDir(dir)
        val hasLog = File(cacheDir, "lfs_runtime.log").isFile || File(dir, "deb.log").isFile
        statusText.text = if (ready) {
            "STATUS: READY TO LAUNCH\nGame folder: ${dir.absolutePath}\nFound: LFS.exe + data/shaders/" +
                if (hasLog) "\nDiagnostic logs available (tap Export Logs)" else ""
        } else {
            "STATUS: LFS DATA REQUIRED\nTarget folder: ${dir.absolutePath}\nTap 'Import LFS Folder' and select your Live for Speed directory (containing LFS.exe & data/)."
        }
        resBtn.text = "Res: ${settings.resolution.label}"
        steerBtn.text = "Steer: ${settings.steeringMode.label}"
        clutchBtn.text = "Clutch: ${if (settings.showClutch) "ON" else "OFF"}"
        launchBtn.alpha = if (ready) 1.0f else 0.55f
    }

    private fun buildDeviceInfo(): String {
        val am = getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
        val mi = ActivityManager.MemoryInfo()
        am.getMemoryInfo(mi)
        val soc = if (Build.VERSION.SDK_INT >= 31) Build.SOC_MODEL else Build.HARDWARE
        return buildString {
            appendLine("=== LFS-Android Diagnostics ===")
            appendLine("Timestamp: ${Date()}")
            appendLine("Device: ${Build.MANUFACTURER} ${Build.MODEL} (${Build.DEVICE})")
            appendLine("SoC / Hardware: $soc / ${Build.BOARD} / ${Build.HARDWARE}")
            appendLine("Android: ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})")
            appendLine("Supported ABIs: ${Build.SUPPORTED_ABIS.joinToString(", ")}")
            appendLine("RAM: avail=${mi.availMem / (1024 * 1024)} MB / total=${mi.totalMem / (1024 * 1024)} MB")
            appendLine("Resolution preset: ${settings.resolution.label} (${settings.resolution.width}x${settings.resolution.height})")
            appendLine("Steering mode: ${settings.steeringMode.label} (sens=${settings.steerSensitivity}, gamma=${settings.steerGamma})")
            appendLine("Game dir: ${settings.gameDir}")
            val dir = File(settings.gameDir)
            appendLine("LFS.exe exists: ${File(dir, "LFS.exe").isFile} (size=${File(dir, "LFS.exe").length()})")
            appendLine("data/shaders exists: ${File(dir, "data/shaders").isDirectory}")
            val shaderCacheDir = File(cacheDir, "shaders")
            val cacheFiles = shaderCacheDir.listFiles()?.sortedBy { it.name } ?: emptyList()
            val cacheTotalKb = cacheFiles.sumOf { it.length() } / 1024L
            appendLine("Shader binary cache: ${cacheFiles.size} files, ${cacheTotalKb} KB (${shaderCacheDir.absolutePath})")
            for (f in cacheFiles) {
                appendLine("  - ${f.name} (${f.length()} bytes)")
            }
        }
    }

    private fun writeDiagnosticsZip(outUri: Uri) {
        thread {
            try {
                val gameDir = File(settings.gameDir)
                contentResolver.openOutputStream(outUri)?.use { os ->
                    ZipOutputStream(os).use { zos ->
                        fun addText(name: String, content: String) {
                            zos.putNextEntry(ZipEntry(name))
                            zos.write(content.toByteArray(Charsets.UTF_8))
                            zos.closeEntry()
                        }
                        fun addFile(name: String, file: File) {
                            if (file.isFile && file.canRead()) {
                                zos.putNextEntry(ZipEntry(name))
                                file.inputStream().use { it.copyTo(zos) }
                                zos.closeEntry()
                            }
                        }

                        addText("device_info.txt", buildDeviceInfo())
                        addFile("lfs_runtime.log", File(cacheDir, "lfs_runtime.log"))
                        addFile("deb.log", File(gameDir, "deb.log"))
                        addFile("cfg.txt", File(gameDir, "cfg.txt"))

                        // Capture full app-scoped logcat snapshot (no -t 500 truncation; no root needed)
                        val pid = android.os.Process.myPid()
                        val logcatOut = try {
                            val proc = ProcessBuilder("logcat", "-d", "--pid=$pid").start()
                            proc.inputStream.bufferedReader().readText()
                        } catch (e: Exception) {
                            "logcat unavailable: ${e.message}"
                        }
                        addText("logcat_lfs.txt", logcatOut)
                    }
                }
                runOnUiThread {
                    Toast.makeText(this, "Diagnostics archive saved!", Toast.LENGTH_LONG).show()
                }
            } catch (e: Exception) {
                runOnUiThread {
                    Toast.makeText(this, "Export failed: ${e.message}", Toast.LENGTH_LONG).show()
                }
            }
        }
    }

    private fun importLfsFolder(treeUri: Uri) {
        val srcRoot = DocumentFile.fromTreeUri(this, treeUri) ?: return
        val dstRoot = File(getExternalFilesDir(null), "LFS")
        dstRoot.mkdirs()
        statusText.text = "Importing LFS files to ${dstRoot.absolutePath}...\nThis runs once and preserves original game assets."

        thread {
            var copied = 0
            fun copyTree(src: DocumentFile, dstDir: File) {
                dstDir.mkdirs()
                for (child in src.listFiles()) {
                    val name = child.name ?: continue
                    if (child.isDirectory) {
                        copyTree(child, File(dstDir, name))
                    } else if (child.isFile) {
                        val outFile = File(dstDir, name)
                        contentResolver.openInputStream(child.uri)?.use { ins ->
                            FileOutputStream(outFile).use { outs -> ins.copyTo(outs) }
                        }
                        copied++
                        if (copied % 50 == 0) {
                            runOnUiThread { statusText.text = "Importing LFS files... ($copied files copied)" }
                        }
                    }
                }
            }
            copyTree(srcRoot, dstRoot)
            settings.gameDir = dstRoot.absolutePath
            runOnUiThread {
                Toast.makeText(this, "Imported $copied LFS files", Toast.LENGTH_SHORT).show()
                refreshUi()
            }
        }
    }
}
