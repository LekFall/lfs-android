package com.lfsandroid

/**
 * Redacts credentials, player/account identifiers, email addresses, and non-loopback
 * host/IP details from exported diagnostic files while keeping graphics, performance,
 * EGL/GLES, D3D9, and crash troubleshooting data intact.
 */
object DiagnosticsSanitizer {

    // Known public official LFS infrastructure IPs that are safe and useful for network diagnostics
    private val safePublicIps = setOf(
        "127.0.0.1",
        "0.0.0.0",
        "162.244.55.41",  // master.lfs.net
        "104.21.20.29",   // game.lfs.net / www.lfs.net
        "172.67.191.1",   // game.lfs.net / www.lfs.net
        "188.122.74.146"  // updates.lfs.net
    )

    // LFS cfg.txt keys that may hold player/account names, passwords, or private host addresses
    private val sensitiveCfgPrefixes = listOf(
        "Ply Name",
        "Game Pass",
        "Game Admin",
        "Find User",
        "Server Name",
        "Game Name",
        "Master Pass",
        "Admin Pass",
        "User Name",
        "Username",
        "Unlock"
    )

    private val sensitiveCfgKeyFragments = listOf(
        "pass", "admin", "unlock", "token", "secret", "serial", "license", "licence", "email", "auth"
    )

    private val ipCfgPrefixes = listOf("Game IP", "OutSim IP", "OutGauge IP")

    private val emailRegex = Regex("""[A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,}""")
    private val kvSecretRegex = Regex(
        """(?i)\b(password|passwd|pass|unlock[_ -]?code|unlock|token|secret|api[_ -]?key|auth[_ -]?token|authorization|cookie)\b(\s*[:=]\s*)([^\s,;'"\]\}]+)"""
    )
    private val ipv4Regex = Regex("""\b(\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3})\b""")
    private val userHomePathRegex = Regex("""/storage/emulated/\d+/[^/\s]+/""")

    fun sanitizeCfgTxt(raw: String): String {
        val sb = StringBuilder(raw.length)
        for (line in raw.lineSequence()) {
            val trimmed = line.trimEnd('\r')
            sb.append(sanitizeCfgLine(trimmed)).append('\n')
        }
        return sb.toString()
    }

    private fun sanitizeCfgLine(line: String): String {
        if (line.isBlank()) return line

        for (prefix in sensitiveCfgPrefixes) {
            if (line.startsWith("$prefix ", ignoreCase = true) || line.equals(prefix, ignoreCase = true)) {
                val value = line.substring(prefix.length).trim()
                return if (value.isEmpty() || value.equals("unnamed", ignoreCase = true)) {
                    line
                } else {
                    "$prefix <REDACTED>"
                }
            }
        }

        for (prefix in ipCfgPrefixes) {
            if (line.startsWith("$prefix ", ignoreCase = true)) {
                val value = line.substring(prefix.length).trim()
                return if (value.isEmpty() || value.equals("auto", ignoreCase = true) ||
                    value == "127.0.0.1" || value.equals("localhost", ignoreCase = true)
                ) {
                    line
                } else {
                    "$prefix <REDACTED_IP>"
                }
            }
        }

        val lower = line.lowercase()
        val firstSpace = lower.indexOf(' ')
        if (firstSpace > 0) {
            val keyPart = lower.substring(0, firstSpace)
            if (sensitiveCfgKeyFragments.any { keyPart.contains(it) }) {
                return line.substring(0, firstSpace) + " <REDACTED>"
            }
        }

        return sanitizeLogLine(line)
    }

    fun sanitizeLogText(raw: String): String {
        val sb = StringBuilder(raw.length)
        for (line in raw.lineSequence()) {
            sb.append(sanitizeLogLine(line.trimEnd('\r'))).append('\n')
        }
        return sb.toString()
    }

    private fun sanitizeLogLine(line: String): String {
        var out = line
        out = kvSecretRegex.replace(out) { m -> "${m.groupValues[1]}${m.groupValues[2]}<REDACTED>" }
        out = emailRegex.replace(out, "<REDACTED_EMAIL>")
        out = ipv4Regex.replace(out) { m ->
            val ip = m.groupValues[1]
            if (ip in safePublicIps) ip else "<REDACTED_IP>"
        }
        // Redact .ply driver filenames (often contain the player's real handle/name)
        out = out.replace(Regex("""(?i)Synced\s+[^\s(]+\.ply"""), "Synced <REDACTED>.ply")
        return out
    }

    fun sanitizeDeviceInfo(raw: String): String {
        var out = sanitizeLogText(raw)
        out = userHomePathRegex.replace(out, "/storage/emulated/0/<USER_DIR>/")
        return out
    }
}
