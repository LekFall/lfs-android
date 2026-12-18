package com.lfsandroid;

import java.util.Arrays;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Redacts credentials, player/account identifiers, email addresses, and non-loopback
 * host/IP details from exported diagnostic files while keeping graphics, performance,
 * EGL/GLES, D3D9, and crash troubleshooting data intact.
 */
public final class DiagnosticsSanitizer {
    private static final Set<String> SAFE_PUBLIC_IPS = new HashSet<>(Arrays.asList(
            "127.0.0.1",
            "0.0.0.0",
            "162.244.55.41",  // master.lfs.net
            "104.21.20.29",   // game.lfs.net / www.lfs.net
            "172.67.191.1",   // game.lfs.net / www.lfs.net
            "188.122.74.146"  // updates.lfs.net
    ));

    private static final String[] SENSITIVE_CFG_PREFIXES = new String[]{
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
    };

    private static final String[] SENSITIVE_CFG_KEY_FRAGMENTS = new String[]{
            "pass", "admin", "unlock", "token", "secret", "serial", "license", "licence", "email", "auth"
    };

    private static final String[] IP_CFG_PREFIXES = new String[]{
            "Game IP", "OutSim IP", "OutGauge IP"
    };

    private static final Pattern EMAIL_RX =
            Pattern.compile("[A-Za-z0-9._%+\\-]+@[A-Za-z0-9.\\-]+\\.[A-Za-z]{2,}");
    private static final Pattern KV_SECRET_RX = Pattern.compile(
            "(?i)\\b(password|passwd|pass|unlock[_ -]?code|unlock|token|secret|api[_ -]?key|auth[_ -]?token|authorization|cookie)\\b(\\s*[:=]\\s*)([^\\s,;'\"]+)");
    private static final Pattern IPV4_RX =
            Pattern.compile("\\b(\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3})\\b");
    private static final Pattern PLY_SYNC_RX =
            Pattern.compile("(?i)Synced\\s+[^\\s(]+\\.ply");
    private static final Pattern USER_HOME_PATH_RX =
            Pattern.compile("/storage/emulated/\\d+/[^/\\s]+/");

    private DiagnosticsSanitizer() {}

    public static String sanitizeCfgTxt(String raw) {
        if (raw == null) return "";
        StringBuilder sb = new StringBuilder(raw.length());
        String[] lines = raw.split("\n", -1);
        for (int i = 0; i < lines.length; i++) {
            String line = lines[i];
            if (line.endsWith("\r")) line = line.substring(0, line.length() - 1);
            sb.append(sanitizeCfgLine(line)).append('\n');
        }
        return sb.toString();
    }

    private static String sanitizeCfgLine(String line) {
        if (line.trim().isEmpty()) return line;
        String lower = line.toLowerCase(Locale.US);

        for (String prefix : SENSITIVE_CFG_PREFIXES) {
            String prefLo = prefix.toLowerCase(Locale.US);
            if (lower.startsWith(prefLo + " ") || lower.equals(prefLo)) {
                String value = line.substring(prefix.length()).trim();
                if (value.isEmpty() || "unnamed".equalsIgnoreCase(value)) {
                    return line;
                }
                return prefix + " <REDACTED>";
            }
        }

        for (String prefix : IP_CFG_PREFIXES) {
            String prefLo = prefix.toLowerCase(Locale.US);
            if (lower.startsWith(prefLo + " ")) {
                String value = line.substring(prefix.length()).trim();
                if (value.isEmpty() || "auto".equalsIgnoreCase(value)
                        || "127.0.0.1".equals(value) || "localhost".equalsIgnoreCase(value)) {
                    return line;
                }
                return prefix + " <REDACTED_IP>";
            }
        }

        int firstSpace = lower.indexOf(' ');
        if (firstSpace > 0) {
            String keyPart = lower.substring(0, firstSpace);
            for (String frag : SENSITIVE_CFG_KEY_FRAGMENTS) {
                if (keyPart.contains(frag)) {
                    return line.substring(0, firstSpace) + " <REDACTED>";
                }
            }
        }

        return sanitizeLogLine(line);
    }

    public static String sanitizeLogText(String raw) {
        if (raw == null) return "";
        StringBuilder sb = new StringBuilder(raw.length());
        String[] lines = raw.split("\n", -1);
        for (String rawLine : lines) {
            String line = rawLine.endsWith("\r") ? rawLine.substring(0, rawLine.length() - 1) : rawLine;
            sb.append(sanitizeLogLine(line)).append('\n');
        }
        return sb.toString();
    }

    private static String sanitizeLogLine(String line) {
        String out = replaceKvSecrets(line);
        out = EMAIL_RX.matcher(out).replaceAll("<REDACTED_EMAIL>");
        out = replaceNonSafeIps(out);
        out = PLY_SYNC_RX.matcher(out).replaceAll("Synced <REDACTED>.ply");
        return out;
    }

    private static String replaceKvSecrets(String input) {
        Matcher m = KV_SECRET_RX.matcher(input);
        StringBuffer sb = new StringBuffer();
        while (m.find()) {
            m.appendReplacement(sb, Matcher.quoteReplacement(m.group(1) + m.group(2) + "<REDACTED>"));
        }
        m.appendTail(sb);
        return sb.toString();
    }

    private static String replaceNonSafeIps(String input) {
        Matcher m = IPV4_RX.matcher(input);
        StringBuffer sb = new StringBuffer();
        while (m.find()) {
            String ip = m.group(1);
            String repl = SAFE_PUBLIC_IPS.contains(ip) ? ip : "<REDACTED_IP>";
            m.appendReplacement(sb, Matcher.quoteReplacement(repl));
        }
        m.appendTail(sb);
        return sb.toString();
    }

    public static String sanitizeDeviceInfo(String raw) {
        String out = sanitizeLogText(raw);
        return USER_HOME_PATH_RX.matcher(out).replaceAll("/storage/emulated/0/<USER_DIR>/");
    }
}
