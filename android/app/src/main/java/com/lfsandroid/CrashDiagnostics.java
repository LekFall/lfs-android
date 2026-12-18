package com.lfsandroid;

import android.content.Context;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Persistent crash diagnostics for Java, native crashes and ANRs.
 *
 * Files live in cacheDir/diagnostics/ and survive process death / app restarts:
 *   crash_java_<stamp>.txt    full Java stack + device/build info
 *   crash_native_<stamp>.txt  native signal + backtrace captured by the native crash handler
 *   anr_<stamp>.txt           main-thread stack when the UI thread hangs > 5 s
 *   app_death_<stamp>.txt     abnormal termination without an exception (SIGKILL/OOM/low-memory kill)
 *   last_start.txt            start marker; deleted on clean shutdown
 */
public final class CrashDiagnostics {
    private static final String DIR_NAME = "diagnostics";
    private static final int MAX_FILES = 24;
    private static final int MAX_EXPORT = 12;
    private static final long KEEP_DAYS = 14L;
    private static final long ANR_TIMEOUT_MS = 5000L;
    private static final Pattern PID_RX = Pattern.compile("pid=(\\d+)");

    private static volatile boolean installed = false;
    private static Context appContext;

    private static volatile long dispatchStartMs = 0L;
    private static volatile boolean anrWrittenForDispatch = false;

    private CrashDiagnostics() {}

    public static synchronized void install(Context context) {
        if (installed) return;
        installed = true;
        appContext = context.getApplicationContext();
        File d = dir();
        d.mkdirs();
        recordStartMarker();
        prune();

        final Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, throwable) -> {
            try {
                writeJavaCrash(thread, throwable);
            } catch (Throwable ignored) {}
            if (prev != null) {
                prev.uncaughtException(thread, throwable);
            }
        });

        Looper.getMainLooper().setMessageLogging(msg -> {
            if (msg == null) return;
            if (msg.startsWith(">>>>> Dispatching")) {
                dispatchStartMs = System.currentTimeMillis();
                anrWrittenForDispatch = false;
            } else if (msg.startsWith("<<<<< Finished")) {
                dispatchStartMs = 0L;
            }
        });

        HandlerThread monitor = new HandlerThread("anr-monitor");
        monitor.start();
        final Handler h = new Handler(monitor.getLooper());
        Runnable tick = new Runnable() {
            @Override
            public void run() {
                long start = dispatchStartMs;
                if (start != 0L && !anrWrittenForDispatch
                        && System.currentTimeMillis() - start >= ANR_TIMEOUT_MS) {
                    anrWrittenForDispatch = true;
                    StackTraceElement[] elems = Looper.getMainLooper().getThread().getStackTrace();
                    StringBuilder stack = new StringBuilder();
                    for (int i = 0; i < elems.length; i++) {
                        if (i > 0) stack.append('\n');
                        stack.append("    at ").append(elems[i]);
                    }
                    long elapsed = System.currentTimeMillis() - start;
                    try {
                        String st = stamp();
                        writeFile("anr_" + st + ".txt",
                                "=== UI THREAD HANG " + st + " (" + elapsed + " ms without finishing dispatch) ===\n"
                                        + deviceHeader() + "\n"
                                        + "main thread stack:\n"
                                        + stack + "\n");
                    } catch (Throwable ignored) {}
                }
                h.postDelayed(this, 1000L);
            }
        };
        h.postDelayed(tick, 1000L);
    }

    public static File dir() {
        return new File(appContext.getCacheDir(), DIR_NAME);
    }

    private static String stamp() {
        return new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
    }

    private static String deviceHeader() {
        StringBuilder abis = new StringBuilder();
        for (int i = 0; i < Build.SUPPORTED_ABIS.length; i++) {
            if (i > 0) abis.append(", ");
            abis.append(Build.SUPPORTED_ABIS[i]);
        }
        return "Build: " + BuildConfig.APP_VERSION + " (" + BuildConfig.VERSION_CODE + ")\n"
                + "Device: " + Build.MANUFACTURER + " " + Build.MODEL + " (" + Build.DEVICE + ")\n"
                + "Android: " + Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + ") ABIs=" + abis + "\n"
                + "Time: " + new Date();
    }

    private static void recordStartMarker() {
        int pid = android.os.Process.myPid();
        File marker = new File(dir(), "last_start.txt");
        if (marker.isFile()) {
            String prevText = readSmallText(marker);
            Matcher m = PID_RX.matcher(prevText);
            if (m.find()) {
                try {
                    int prevPid = Integer.parseInt(m.group(1));
                    if (prevPid != pid && !isProcessAlive(prevPid)) {
                        String st = stamp();
                        writeFile("app_death_" + st + ".txt",
                                "=== ABNORMAL APP TERMINATION " + st + " ===\n"
                                        + deviceHeader() + "\n"
                                        + "previous session: " + prevText + "\n");
                    }
                } catch (Throwable ignored) {}
            }
            marker.delete();
        }
        try (FileOutputStream fos = new FileOutputStream(marker, false)) {
            String s = "started=" + new Date() + " pid=" + pid + " build=" + BuildConfig.APP_VERSION + "\n";
            fos.write(s.getBytes(StandardCharsets.UTF_8));
        } catch (Throwable ignored) {}
        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            try {
                new File(dir(), "last_start.txt").delete();
            } catch (Throwable ignored) {}
        }));
    }

    public static void writeJavaCrash(Thread thread, Throwable t) {
        StringWriter sw = new StringWriter();
        t.printStackTrace(new PrintWriter(sw));
        String st = stamp();
        writeFile("crash_java_" + st + ".txt",
                "=== JAVA CRASH " + st + " ===\n"
                        + "Thread: " + thread.getName() + " (id=" + thread.getId() + ")\n"
                        + deviceHeader() + "\n"
                        + "--- stack trace ---\n"
                        + sw);
    }

    public static void writeNativeCrash(int signal, int code, long faultAddr, String backtrace) {
        String st = stamp();
        writeFile("crash_native_" + st + ".txt",
                "=== NATIVE CRASH " + st + " ===\n"
                        + "Signal: " + signal + " code=" + code + " fault_addr=0x" + Long.toHexString(faultAddr) + "\n"
                        + deviceHeader() + "\n"
                        + "--- backtrace ---\n"
                        + backtrace);
    }

    private static void writeFile(String name, String content) {
        try (FileOutputStream fos = new FileOutputStream(new File(dir(), name), false)) {
            fos.write(content.getBytes(StandardCharsets.UTF_8));
        } catch (Throwable ignored) {}
        prune();
    }

    private static void prune() {
        long cutoff = System.currentTimeMillis() - KEEP_DAYS * 24L * 3600L * 1000L;
        File[] raw = dir().listFiles();
        if (raw == null) return;
        Arrays.sort(raw, (a, b) -> Long.compare(b.lastModified(), a.lastModified()));
        int kept = 0;
        for (File f : raw) {
            if ("last_start.txt".equals(f.getName())) continue;
            kept++;
            if (kept > MAX_FILES || f.lastModified() < cutoff) {
                f.delete();
            }
        }
    }

    /** Diagnostic files for the manual export zip (newest first). */
    public static List<File> filesForExport() {
        File[] raw = dir().listFiles();
        if (raw == null) return Collections.emptyList();
        List<File> list = new ArrayList<>();
        for (File f : raw) {
            if (!"last_start.txt".equals(f.getName()) && f.length() > 0) {
                list.add(f);
            }
        }
        list.sort((a, b) -> Long.compare(b.lastModified(), a.lastModified()));
        if (list.size() > MAX_EXPORT) {
            return list.subList(0, MAX_EXPORT);
        }
        return list;
    }

    /** One-line summary for device_info.txt. */
    public static String summary() {
        File[] raw = dir().listFiles();
        if (raw == null) return "none";
        List<File> list = new ArrayList<>();
        for (File f : raw) {
            if (!"last_start.txt".equals(f.getName())) list.add(f);
        }
        if (list.isEmpty()) return "none";
        list.sort(Comparator.comparingLong(File::lastModified).reversed());
        StringBuilder sb = new StringBuilder();
        int lim = Math.min(6, list.size());
        for (int i = 0; i < lim; i++) {
            if (i > 0) sb.append(", ");
            File f = list.get(i);
            sb.append(f.getName()).append('(').append(f.length()).append("B)");
        }
        return sb.toString();
    }

    static boolean isProcessAlive(int pid) {
        if (pid <= 0) return false;
        File stat = new File("/proc/" + pid + "/stat");
        if (!stat.isFile()) return false;
        try {
            String txt = readSmallText(stat);
            int idx = txt.lastIndexOf(')');
            if (idx < 0 || idx + 1 >= txt.length()) return false;
            String rest = txt.substring(idx + 1).trim();
            return !rest.isEmpty() && rest.charAt(0) != 'Z';
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static String readSmallText(File f) {
        try (FileInputStream fis = new FileInputStream(f)) {
            byte[] buf = new byte[(int) Math.min(f.length(), 65536)];
            int n = fis.read(buf);
            return n > 0 ? new String(buf, 0, n, StandardCharsets.UTF_8) : "";
        } catch (Throwable ignored) {
            return "";
        }
    }
}
