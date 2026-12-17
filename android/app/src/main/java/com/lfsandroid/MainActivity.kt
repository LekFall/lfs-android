package com.lfsandroid

import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.widget.CheckBox
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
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
    private lateinit var hwInfo: DeviceHardwareInfo

    private lateinit var statusBadge: TextView
    private lateinit var statusDetail: TextView
    private lateinit var importProgressBox: LinearLayout
    private lateinit var importProgressBar: ProgressBar
    private lateinit var importProgressText: TextView
    private lateinit var driveCta: TextView
    private lateinit var importBtn: TextView
    private lateinit var exportBtn: TextView

    private val profileButtons = mutableListOf<TextView>()
    private val steerButtons = mutableListOf<TextView>()
    private lateinit var gearboxPill: TextView
    private lateinit var autoClutchPill: TextView
    private lateinit var clutchPedalPill: TextView
    private lateinit var profileDetailText: TextView

    @Volatile private var importing = false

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

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()

    private fun roundedBg(fillHex: String, strokeHex: String? = null, radiusDp: Int = 12, strokeDp: Int = 1): GradientDrawable {
        return GradientDrawable().apply {
            cornerRadius = dp(radiusDp).toFloat()
            setColor(Color.parseColor(fillHex))
            if (strokeHex != null) setStroke(dp(strokeDp), Color.parseColor(strokeHex))
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashDiagnostics.install(this)
        runCatching { LfsNative.nativeInstallCrashHandler(CrashDiagnostics.dir().absolutePath) }
        settings = SettingsStore(this)
        hwInfo = DeviceProfileDetector.detect(this)
        settings.ensureAutoConfigured(hwInfo)

        // Preserve existing imported LFS game directory across APK upgrades
        val defaultDir = File(getExternalFilesDir(null), "LFS")
        if (settings.gameDir.isEmpty() || !isValidLfsDir(File(settings.gameDir))) {
            if (isValidLfsDir(defaultDir) || settings.gameDir.isEmpty()) {
                settings.gameDir = defaultDir.absolutePath
            }
        }

        val scroll = ScrollView(this).apply {
            setBackgroundColor(Color.parseColor("#0A0E14"))
            isFillViewport = true
        }
        val page = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(14), dp(20), dp(14))
        }

        // --- TOP LFS HEADER ---
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, dp(12))
        }
        val brandCol = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val wordmark = TextView(this).apply {
            text = "LIVE FOR SPEED"
            textSize = 22f
            typeface = Typeface.DEFAULT_BOLD
            letterSpacing = 0.08f
            setTextColor(Color.WHITE)
        }
        val subBrand = TextView(this).apply {
            text = "ANDROID ARM64  •  v0.1.0-alpha.8  •  Original 100 Hz Physics"
            textSize = 11.5f
            setTextColor(Color.parseColor("#F59E0B"))
        }
        brandCol.addView(wordmark)
        brandCol.addView(subBrand)

        val hwChip = TextView(this).apply {
            text = hwInfo.summaryLine
            textSize = 11.5f
            setTextColor(Color.parseColor("#94A3B8"))
            background = roundedBg("#121A26", "#233044", 20)
            setPadding(dp(12), dp(6), dp(12), dp(6))
        }

        header.addView(brandCol, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        header.addView(hwChip)
        page.addView(header)

        // --- TWO-COLUMN MODERN DASHBOARD ---
        val columns = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            isBaselineAligned = false
        }

        // LEFT COLUMN: Game Status, Import Progress & Primary DRIVE CTA
        val leftCard = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = roundedBg("#121923", "#223044", 16)
            setPadding(dp(16), dp(14), dp(16), dp(14))
        }

        statusBadge = TextView(this).apply {
            textSize = 12f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(dp(10), dp(4), dp(10), dp(4))
        }
        statusDetail = TextView(this).apply {
            textSize = 12.5f
            setTextColor(Color.parseColor("#9BA8BC"))
            setPadding(0, dp(8), 0, dp(12))
        }

        // Real SAF import progress indicator (hidden when idle)
        importProgressBox = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            visibility = View.GONE
            background = roundedBg("#0E1520", "#2A3B54", 10)
            setPadding(dp(12), dp(10), dp(12), dp(10))
        }
        importProgressText = TextView(this).apply {
            textSize = 12f
            setTextColor(Color.parseColor("#E2E8F0"))
            setPadding(0, 0, 0, dp(6))
        }
        importProgressBar = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 100
            isIndeterminate = false
        }
        importProgressBox.addView(importProgressText)
        importProgressBox.addView(importProgressBar)

        driveCta = TextView(this).apply {
            text = "DRIVE"
            textSize = 17f
            typeface = Typeface.DEFAULT_BOLD
            letterSpacing = 0.08f
            gravity = Gravity.CENTER
            setTextColor(Color.parseColor("#0A0E14"))
            background = roundedBg("#22C55E", "#4ADE80", 12)
            setPadding(dp(16), dp(14), dp(16), dp(14))
            setOnClickListener { onPrimaryCtaClicked() }
        }

        val utilRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(10), 0, 0)
        }
        importBtn = makeChip("Import Files", "#1A2434", "#2E3F58") {
            if (!importing) pickFolder.launch(null)
        }
        exportBtn = makeChip("Export Logs", "#162A27", "#27534B") {
            val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
            exportDiagZip.launch("lfs_android_diag_$stamp.zip")
        }
        utilRow.addView(importBtn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { rightMargin = dp(8) })
        utilRow.addView(exportBtn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))

        val legalText = TextView(this).apply {
            text = "Requires legally obtained Live for Speed 0.7G PC files (LFS.exe + data/). No game assets are bundled."
            textSize = 10.5f
            setTextColor(Color.parseColor("#64748B"))
            setPadding(0, dp(10), 0, 0)
        }

        leftCard.addView(statusBadge, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT))
        leftCard.addView(statusDetail)
        leftCard.addView(importProgressBox, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { bottomMargin = dp(10) })
        leftCard.addView(driveCta, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))
        leftCard.addView(utilRow)
        leftCard.addView(legalText)

        // RIGHT COLUMN: Graphics Profile + Ready-to-Drive Controls
        val rightCard = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = roundedBg("#121923", "#223044", 16)
            setPadding(dp(16), dp(14), dp(16), dp(14))
        }

        rightCard.addView(makeSectionLabel("GRAPHICS PROFILE"))
        val profRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(6), 0, dp(4))
        }
        profileButtons.clear()
        for (p in GraphicsProfile.entries) {
            val isRec = (p == hwInfo.recommendedProfile)
            val btn = makeChip(if (isRec) "${p.title} ★" else p.title, "#192230", "#29384D") {
                settings.graphicsProfile = p
                refreshUi()
            }
            profileButtons.add(btn)
            profRow.addView(btn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                if (p != GraphicsProfile.entries.last()) rightMargin = dp(6)
            })
        }
        profileDetailText = TextView(this).apply {
            textSize = 11.5f
            setTextColor(Color.parseColor("#94A3B8"))
            setPadding(0, dp(2), 0, dp(10))
        }
        rightCard.addView(profRow)
        rightCard.addView(profileDetailText)

        rightCard.addView(makeSectionLabel("STEERING"))
        val steerRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(6), 0, dp(10))
        }
        steerButtons.clear()
        for (m in SteeringMode.entries) {
            val btn = makeChip(m.shortLabel, "#192230", "#29384D") {
                settings.steeringMode = m
                refreshUi()
            }
            steerButtons.add(btn)
            steerRow.addView(btn, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                if (m != SteeringMode.entries.last()) rightMargin = dp(6)
            })
        }
        rightCard.addView(steerRow)

        rightCard.addView(makeSectionLabel("TRANSMISSION & ASSISTS"))
        val transRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(6), 0, dp(10))
        }
        gearboxPill = makeChip("", "#192230", "#29384D") {
            settings.gearboxMode = if (settings.gearboxMode == GearboxMode.AUTO) GearboxMode.MANUAL else GearboxMode.AUTO
            refreshUi()
        }
        autoClutchPill = makeChip("", "#192230", "#29384D") {
            settings.autoClutch = !settings.autoClutch
            refreshUi()
        }
        clutchPedalPill = makeChip("", "#192230", "#29384D") {
            settings.showClutch = !settings.showClutch
            refreshUi()
        }
        transRow.addView(gearboxPill, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.25f).apply { rightMargin = dp(6) })
        transRow.addView(autoClutchPill, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.0f).apply { rightMargin = dp(6) })
        transRow.addView(clutchPedalPill, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.9f))
        rightCard.addView(transRow)

        val customizeBtn = makeChip("Customize Sensitivity & Control Layout", "#182334", "#334A6B") {
            showControlCustomizationDialog()
        }
        rightCard.addView(customizeBtn)

        columns.addView(leftCard, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.95f).apply { rightMargin = dp(12) })
        columns.addView(rightCard, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.15f))
        page.addView(columns)

        scroll.addView(page)
        setContentView(scroll)
        refreshUi()
    }

    override fun onResume() {
        super.onResume()
        refreshUi()
    }

    private fun makeSectionLabel(title: String): TextView = TextView(this).apply {
        text = title
        textSize = 11f
        typeface = Typeface.DEFAULT_BOLD
        letterSpacing = 0.08f
        setTextColor(Color.parseColor("#64748B"))
    }

    private fun makeChip(label: String, bgHex: String, strokeHex: String, onClick: () -> Unit): TextView {
        return TextView(this).apply {
            text = label
            textSize = 12.5f
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            setTextColor(Color.parseColor("#E2E8F0"))
            background = roundedBg(bgHex, strokeHex, 10)
            setPadding(dp(8), dp(10), dp(8), dp(10))
            setOnClickListener { onClick() }
        }
    }

    private fun onPrimaryCtaClicked() {
        if (importing) return
        val dir = File(settings.gameDir)
        if (!isValidLfsDir(dir)) {
            pickFolder.launch(null)
            return
        }
        startActivity(Intent(this, GameActivity::class.java))
    }

    private fun isValidLfsDir(dir: File): Boolean =
        File(dir, "LFS.exe").isFile && File(dir, "data/shaders").isDirectory

    private fun readSavedDriverSummary(dir: File): String {
        val cfg = File(dir, "cfg.txt")
        if (!cfg.isFile) return "Clean install • First-run wizard ready"
        var driver = ""
        var car = ""
        runCatching {
            cfg.forEachLine { line ->
                when {
                    line.startsWith("Ply Name ") -> driver = line.removePrefix("Ply Name ").trim()
                    line.startsWith("Selected Car ") -> car = line.removePrefix("Selected Car ").trim()
                }
            }
        }
        return buildString {
            if (driver.isNotEmpty()) append("Driver: $driver")
            if (car.isNotEmpty()) {
                if (isNotEmpty()) append("  •  ")
                append("Car: $car")
            }
            if (isEmpty()) append("Configured & ready to drive")
        }
    }

    private fun refreshUi() {
        val dir = File(settings.gameDir)
        val ready = isValidLfsDir(dir)

        if (ready) {
            statusBadge.text = "●  READY TO RACE"
            statusBadge.setTextColor(Color.parseColor("#4ADE80"))
            statusBadge.background = roundedBg("#0F291A", "#22C55E", 20)
            statusDetail.text = "${readSavedDriverSummary(dir)}\nAuto-configured virtual wheel • Zero calibration needed"
            driveCta.text = "DRIVE NOW"
            driveCta.background = roundedBg("#22C55E", "#4ADE80", 12)
            driveCta.setTextColor(Color.parseColor("#06130B"))
        } else {
            statusBadge.text = "●  LFS FILES REQUIRED"
            statusBadge.setTextColor(Color.parseColor("#FBBF24"))
            statusBadge.background = roundedBg("#2B1F0B", "#F59E0B", 20)
            statusDetail.text = "Select your Live for Speed 0.7G folder containing LFS.exe and data/.\nImported files persist across APK updates."
            driveCta.text = "IMPORT LFS FOLDER"
            driveCta.background = roundedBg("#F59E0B", "#FBBF24", 12)
            driveCta.setTextColor(Color.parseColor("#140D02"))
        }

        // Highlight active graphics profile
        for ((i, p) in GraphicsProfile.entries.withIndex()) {
            val active = (p == settings.graphicsProfile)
            profileButtons[i].background = if (active) roundedBg("#2A2210", "#F59E0B", 10, 2) else roundedBg("#192230", "#29384D", 10, 1)
            profileButtons[i].setTextColor(if (active) Color.parseColor("#FBBF24") else Color.parseColor("#CBD5E1"))
        }
        val activeProf = settings.graphicsProfile
        val recTag = if (activeProf == hwInfo.recommendedProfile) " (Recommended for this device)" else ""
        profileDetailText.text = "${activeProf.subtitle}$recTag"

        // Highlight active steering mode
        for ((i, m) in SteeringMode.entries.withIndex()) {
            val active = (m == settings.steeringMode)
            steerButtons[i].background = if (active) roundedBg("#12263A", "#38BDF8", 10, 2) else roundedBg("#192230", "#29384D", 10, 1)
            steerButtons[i].setTextColor(if (active) Color.parseColor("#7DD3FC") else Color.parseColor("#CBD5E1"))
        }

        // Transmission & assists pills
        val isAuto = (settings.gearboxMode == GearboxMode.AUTO)
        gearboxPill.text = if (isAuto) "Gear: Auto" else "Gear: Manual"
        gearboxPill.background = roundedBg(if (isAuto) "#12263A" else "#2A2210", if (isAuto) "#38BDF8" else "#F59E0B", 10)
        gearboxPill.setTextColor(Color.WHITE)

        autoClutchPill.text = if (settings.autoClutch) "Auto Clutch: ON" else "Auto Clutch: OFF"
        autoClutchPill.background = roundedBg(if (settings.autoClutch) "#0F291A" else "#192230", if (settings.autoClutch) "#22C55E" else "#29384D", 10)
        autoClutchPill.setTextColor(if (settings.autoClutch) Color.parseColor("#86EFAC") else Color.parseColor("#94A3B8"))

        clutchPedalPill.text = if (settings.showClutch) "Pedal: ON" else "Pedal: OFF"
        clutchPedalPill.background = roundedBg(if (settings.showClutch) "#12263A" else "#192230", if (settings.showClutch) "#38BDF8" else "#29384D", 10)
        clutchPedalPill.setTextColor(if (settings.showClutch) Color.parseColor("#7DD3FC") else Color.parseColor("#94A3B8"))
    }

    private fun showControlCustomizationDialog() {
        val scroll = ScrollView(this)
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(14), dp(20), dp(8))
        }

        fun addSlider(label: String, min: Float, max: Float, current: Float, fmt: (Float) -> String, onVal: (Float) -> Unit) {
            val tv = TextView(this).apply {
                text = "$label: ${fmt(current)}"
                textSize = 13.5f
                setPadding(0, dp(8), 0, dp(2))
            }
            val sb = SeekBar(this).apply {
                this.max = 100
                progress = (((current - min) / (max - min)) * 100f).toInt().coerceIn(0, 100)
                setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                    override fun onProgressChanged(s: SeekBar?, p: Int, fromUser: Boolean) {
                        val v = min + (max - min) * (p / 100f)
                        tv.text = "$label: ${fmt(v)}"
                        onVal(v)
                    }
                    override fun onStartTrackingTouch(s: SeekBar?) {}
                    override fun onStopTrackingTouch(s: SeekBar?) {}
                })
            }
            box.addView(tv)
            box.addView(sb)
        }

        addSlider("Steering Sensitivity", 0.5f, 2.0f, settings.steerSensitivity, { "${(it * 100).toInt()}%" }) { settings.steerSensitivity = it }
        addSlider("Steering Linearity (Gamma)", 0.8f, 2.2f, settings.steerGamma, { String.format("%.2f", it) }) { settings.steerGamma = it }
        addSlider("Tilt Deadzone", 0.0f, 0.15f, settings.tiltDeadzone, { "${(it * 100).toInt()}%" }) { settings.tiltDeadzone = it }
        addSlider("Button / Pedal Size", 0.8f, 1.3f, settings.controlScale, { "${(it * 100).toInt()}%" }) { settings.controlScale = it }
        addSlider("HUD Opacity", 0.4f, 1.0f, settings.controlOpacity, { "${(it * 100).toInt()}%" }) { settings.controlOpacity = it }

        val layoutBtn = TextView(this).apply {
            text = "Layout: ${settings.controlLayout.label}  (tap to change)"
            textSize = 13.5f
            setPadding(dp(12), dp(12), dp(12), dp(12))
            background = roundedBg("#1E293B", "#38BDF8", 8)
            setTextColor(Color.WHITE)
            setOnClickListener {
                val next = (settings.controlLayout.ordinal + 1) % ControlLayout.entries.size
                settings.controlLayout = ControlLayout.entries[next]
                text = "Layout: ${settings.controlLayout.label}  (tap to change)"
            }
        }
        box.addView(layoutBtn, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply {
            topMargin = dp(12)
            bottomMargin = dp(8)
        })

        fun addCheck(label: String, init: Boolean, onSet: (Boolean) -> Unit) {
            box.addView(CheckBox(this).apply {
                text = label
                isChecked = init
                setOnCheckedChangeListener { _, checked -> onSet(checked) }
            })
        }
        addCheck("Auto-switch Menu / Driving controls", settings.autoSwitchHud) { settings.autoSwitchHud = it }
        addCheck("Invert Tilt Steering", settings.tiltInvert) { settings.tiltInvert = it }
        addCheck("Show FPS Counter", settings.showFps) { settings.showFps = it }

        scroll.addView(box)
        AlertDialog.Builder(this)
            .setTitle("Controls & HUD Layout")
            .setView(scroll)
            .setPositiveButton("Save", null)
            .show()
    }

    private fun buildDeviceInfo(): String {
        val dir = File(settings.gameDir)
        val shaderCacheDir = File(cacheDir, "shaders")
        val cacheFiles = shaderCacheDir.listFiles()?.sortedBy { it.name } ?: emptyList()
        val cacheTotalKb = cacheFiles.sumOf { it.length() } / 1024L
        return buildString {
            appendLine("=== LFS-Android Diagnostics (v0.1.0-alpha.8) ===")
            appendLine("Timestamp: ${Date()}")
            appendLine("Device: ${Build.MANUFACTURER} ${Build.MODEL} (${Build.DEVICE})")
            appendLine("SoC / Hardware: ${hwInfo.socName} / ${Build.BOARD} / ${Build.HARDWARE}")
            appendLine("CPU: ${hwInfo.cpuCores} cores, max=${hwInfo.maxCoreMhz} MHz | RAM=${hwInfo.totalRamMb} MB")
            appendLine("Android: ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})")
            appendLine("Supported ABIs: ${Build.SUPPORTED_ABIS.joinToString(", ")}")
            appendLine("Profile: ${settings.graphicsProfile.title} (rec=${hwInfo.recommendedProfile.title}) -> ${settings.resolution.width}x${settings.resolution.height}")
            appendLine("Steering: ${settings.steeringMode.label} (sens=${settings.steerSensitivity}, gamma=${settings.steerGamma}, dz=${settings.tiltDeadzone}, layout=${settings.controlLayout.name})")
            appendLine("Gearbox: ${settings.gearboxMode.label} | AutoClutch=${settings.autoClutch} | ShowClutch=${settings.showClutch} | AutoHUD=${settings.autoSwitchHud}")
            appendLine("Game dir: ${settings.gameDir}")
            appendLine("LFS.exe exists: ${File(dir, "LFS.exe").isFile} (size=${File(dir, "LFS.exe").length()})")
            appendLine("data/shaders exists: ${File(dir, "data/shaders").isDirectory}")
            appendLine("Shader binary cache: ${cacheFiles.size} files, ${cacheTotalKb} KB")
            appendLine("Crash diagnostics: ${CrashDiagnostics.summary()}")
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
                        addFile("lfs_runtime_prev.log", File(cacheDir, "lfs_runtime_prev.log"))
                        addFile("deb.log", File(gameDir, "deb.log"))
                        addFile("cfg.txt", File(gameDir, "cfg.txt"))
                        addFile("LFS_Android_Touch_Wheel.con", File(gameDir, "data/misc/LFS_Android_Touch_Wheel.con"))

                        // Persisted crash diagnostics (Java/Kotlin, native, ANR, abnormal deaths)
                        for (f in CrashDiagnostics.filesForExport()) {
                            addFile("crash_diagnostics/${f.name}", f)
                        }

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
        importing = true
        importProgressBox.visibility = View.VISIBLE
        importProgressBar.isIndeterminate = true
        importProgressText.text = "Scanning Live for Speed folder..."
        driveCta.alpha = 0.5f

        thread {
            // Phase 1: Count files so we can display real determinate progress
            val files = mutableListOf<Pair<DocumentFile, String>>()
            fun scan(dir: DocumentFile, rel: String) {
                for (child in dir.listFiles()) {
                    val name = child.name ?: continue
                    val sub = if (rel.isEmpty()) name else "$rel/$name"
                    if (child.isDirectory) scan(child, sub)
                    else if (child.isFile) files.add(child to sub)
                }
            }
            scan(srcRoot, "")
            val total = files.size.coerceAtLeast(1)

            runOnUiThread {
                importProgressBar.isIndeterminate = false
                importProgressBar.max = total
                importProgressBar.progress = 0
                importProgressText.text = "Importing 0 / $total files..."
            }

            var copied = 0
            var totalBytes = 0L
            for ((doc, relPath) in files) {
                val outFile = File(dstRoot, relPath)
                outFile.parentFile?.mkdirs()
                runCatching {
                    contentResolver.openInputStream(doc.uri)?.use { ins ->
                        FileOutputStream(outFile).use { outs ->
                            totalBytes += ins.copyTo(outs)
                        }
                    }
                }
                copied++
                if (copied % 15 == 0 || copied == total) {
                    val c = copied
                    val mb = totalBytes / (1024.0 * 1024.0)
                    runOnUiThread {
                        importProgressBar.progress = c
                        importProgressText.text = String.format("Importing %d / %d files (%.1f MB)...", c, total, mb)
                    }
                }
            }

            settings.gameDir = dstRoot.absolutePath
            importing = false
            runOnUiThread {
                importProgressBox.visibility = View.GONE
                driveCta.alpha = 1.0f
                Toast.makeText(this, "Imported $copied LFS files!", Toast.LENGTH_SHORT).show()
                refreshUi()
            }
        }
    }
}
