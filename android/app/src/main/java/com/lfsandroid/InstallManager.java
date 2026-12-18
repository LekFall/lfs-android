package com.lfsandroid;

import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;

import java.io.File;
import java.io.IOException;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Download -> SHA-256 verify -> extract -> verify -> activate pipeline for the official LFS installer.
 */
public final class InstallManager {
    public interface Listener {
        void onInstallStateChanged(InstallState state);
    }

    private static final Handler main = new Handler(Looper.getMainLooper());
    private static final CopyOnWriteArrayList<Listener> listeners = new CopyOnWriteArrayList<>();
    private static final AtomicBoolean running = new AtomicBoolean(false);

    private static volatile InstallState state = new InstallState();
    private static volatile boolean pauseRequested = false;
    private static volatile boolean cancelRequested = false;
    private static volatile LfsDownloader downloader = null;

    private InstallManager() {}

    public static InstallState getState() {
        return state;
    }

    public static void addListener(Listener l) {
        listeners.addIfAbsent(l);
    }

    public static void removeListener(Listener l) {
        listeners.remove(l);
    }

    private static void publish(final InstallState s) {
        state = s;
        main.post(() -> {
            for (Listener l : listeners) {
                l.onInstallStateChanged(s);
            }
        });
    }

    private static File baseDir(Context ctx) {
        File ext = ctx.getExternalFilesDir(null);
        return ext != null ? ext : ctx.getFilesDir();
    }

    public static File installerFile(Context ctx) {
        return new File(new File(baseDir(ctx), "installer"), InstallerSource.FILE_NAME);
    }

    public static File stagingDir(Context ctx) {
        return new File(baseDir(ctx), "LFS_staging");
    }

    public static File targetDir(Context ctx) {
        return new File(baseDir(ctx), "LFS");
    }

    public static void refreshFromDisk(Context ctx) {
        if (!BuildConfig.ENABLE_AUTO_INSTALLER) return;
        if (running.get() || state.stage == InstallStage.READY) return;
        LfsDownloader dl = new LfsDownloader(InstallerSource.URL, installerFile(ctx), userAgent());
        long bytes = dl.partialBytes();
        long total = dl.knownTotal();
        File installer = installerFile(ctx);
        boolean complete = installer.isFile() && installer.length() == InstallerSource.EXPECTED_SIZE
                && (total == 0L || total == installer.length());
        if (complete) {
            publish(new InstallState(InstallStage.PAUSED, installer.length(), installer.length(),
                    0, -1, 0, 0, "", null, "", 0, 0, InstallStage.EXTRACTING, ""));
        } else if (bytes > 0 && total > 0) {
            publish(new InstallState(InstallStage.PAUSED, bytes, total,
                    0, -1, 0, 0, "", null, "", 0, 0, InstallStage.DOWNLOADING, ""));
        } else {
            publish(new InstallState());
        }
    }

    private static String userAgent() {
        return "LFS-Android/" + BuildConfig.APP_VERSION + " (Android " + Build.VERSION.RELEASE + ")";
    }

    public static void start(Context ctx) {
        if (!BuildConfig.ENABLE_AUTO_INSTALLER) {
            publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                    InstallError.OTHER,
                    "Automatic installer is disabled in this build; use Import LFS Folder.",
                    0, 0, InstallStage.DOWNLOADING, ""));
            return;
        }
        Intent i = new Intent(ctx, InstallService.class).setAction(InstallService.ACTION_START);
        try {
            if (Build.VERSION.SDK_INT >= 26) {
                ctx.startForegroundService(i);
            } else {
                ctx.startService(i);
            }
        } catch (Exception e) {
            publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                    InstallError.OTHER, e.getMessage() != null ? e.getMessage() : "service start failed",
                    0, 0, InstallStage.DOWNLOADING, ""));
        }
    }

    public static void pause() {
        pauseRequested = true;
        LfsDownloader dl = downloader;
        if (dl != null) dl.pause();
    }

    public static void cancel(Context ctx) {
        cancelRequested = true;
        LfsDownloader dl = downloader;
        if (dl != null) dl.cancel();
        if (!running.get()) {
            cleanup(ctx.getApplicationContext());
            publish(new InstallState());
        }
    }

    public static void dismissError() {
        if (state.stage == InstallStage.ERROR || state.stage == InstallStage.READY) {
            publish(new InstallState());
        }
    }

    private static void cleanup(Context ctx) {
        new LfsDownloader(InstallerSource.URL, installerFile(ctx), userAgent()).deletePartial();
        installerFile(ctx).delete();
        deleteRecursively(stagingDir(ctx));
    }

    public static void runPipeline(Context appCtx) {
        if (!running.compareAndSet(false, true)) return;
        pauseRequested = false;
        cancelRequested = false;
        PowerManager pm = (PowerManager) appCtx.getSystemService(Context.POWER_SERVICE);
        PowerManager.WakeLock wl = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "lfsandroid:installer");
        wl.setReferenceCounted(false);
        wl.acquire(6L * 60 * 60 * 1000);
        try {
            execute(appCtx);
        } catch (Throwable t) {
            publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                    InstallError.OTHER, t.toString(), 0, 0, InstallStage.DOWNLOADING, ""));
        } finally {
            try {
                if (wl.isHeld()) wl.release();
            } catch (Throwable ignored) {}
            downloader = null;
            running.set(false);
        }
    }

    private static boolean stopped(Context ctx, InstallStage during) {
        if (cancelRequested) {
            cleanup(ctx);
            publish(new InstallState());
            return true;
        }
        if (pauseRequested) {
            publish(state.asPaused(during));
            return true;
        }
        return false;
    }

    private static void execute(Context ctx) {
        publish(new InstallState().withStage(InstallStage.PREPARING));
        File installer = installerFile(ctx);
        File parent = installer.getParentFile();
        if (parent != null) parent.mkdirs();
        File staging = stagingDir(ctx);
        LfsDownloader dl = new LfsDownloader(InstallerSource.URL, installer, userAgent());
        downloader = dl;

        // Space check
        {
            long partial = dl.partialBytes();
            long known = dl.knownTotal();
            long total = known > 0 ? known : InstallerSource.EXPECTED_SIZE;
            boolean installerComplete = installer.isFile() && installer.length() == InstallerSource.EXPECTED_SIZE;
            long stagedAlready = staging.isDirectory() ? dirSize(staging) : 0L;
            long need = (installerComplete ? 0L : Math.max(0L, total - partial))
                    + Math.max(0L, InstallerSource.INSTALLED_SIZE_ESTIMATE - stagedAlready);
            long free = parent != null ? parent.getUsableSpace() : 0L;
            if (free < need) {
                publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                        InstallError.NO_SPACE, "", need, free, InstallStage.DOWNLOADING, ""));
                return;
            }
        }

        // Download
        int attempt = 0;
        while (true) {
            if (stopped(ctx, InstallStage.DOWNLOADING)) return;
            long t0 = System.currentTimeMillis();
            try {
                LfsDownloader.Outcome outcome = dl.run(p -> {
                    long eta = p.bytesPerSec > 0 ? (p.total - p.downloaded) / p.bytesPerSec : -1L;
                    publish(new InstallState(InstallStage.DOWNLOADING, p.downloaded, p.total,
                            p.bytesPerSec, eta, 0, 0, "", null, "", 0, 0, InstallStage.DOWNLOADING, ""));
                });
                if (outcome == LfsDownloader.Outcome.COMPLETED) {
                    break;
                } else if (outcome == LfsDownloader.Outcome.PAUSED) {
                    pauseRequested = true;
                    stopped(ctx, InstallStage.DOWNLOADING);
                    return;
                } else {
                    cancelRequested = true;
                    stopped(ctx, InstallStage.DOWNLOADING);
                    return;
                }
            } catch (IOException e) {
                if (stopped(ctx, InstallStage.DOWNLOADING)) return;
                if (System.currentTimeMillis() - t0 > 60_000) attempt = 0;
                attempt++;
                if (attempt > 8) {
                    publish(state.asNetworkError(e.getMessage() != null ? e.getMessage() : ""));
                    return;
                }
                publish(state.asRetrying("retry " + attempt));
                long waitMs = Math.min(30_000L, 1_000L << attempt);
                while (waitMs > 0 && !pauseRequested && !cancelRequested) {
                    try {
                        Thread.sleep(250);
                    } catch (InterruptedException ignored) {}
                    waitMs -= 250;
                }
            }
        }
        downloader = null;
        if (stopped(ctx, InstallStage.VERIFYING)) return;

        // Verify installer exact size & SHA-256 before extraction
        publish(new InstallState(InstallStage.VERIFYING, installer.length(), installer.length(),
                0, -1, 0, 0, "", null, "", 0, 0, InstallStage.EXTRACTING, ""));
        if (!installer.isFile() || installer.length() != InstallerSource.EXPECTED_SIZE) {
            installer.delete();
            dl.deletePartial();
            publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                    InstallError.VERIFY,
                    "Installer size mismatch (expected " + InstallerSource.EXPECTED_SIZE + " bytes)",
                    0, 0, InstallStage.DOWNLOADING, ""));
            return;
        }
        String actualSha256;
        try {
            actualSha256 = InstallerSource.computeSha256(installer, () -> !(pauseRequested || cancelRequested));
        } catch (IOException e) {
            publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                    InstallError.VERIFY, e.getMessage() != null ? e.getMessage() : "SHA-256 read failed",
                    0, 0, InstallStage.DOWNLOADING, ""));
            return;
        }
        if (actualSha256 == null) {
            stopped(ctx, InstallStage.EXTRACTING);
            return;
        }
        if (!actualSha256.equalsIgnoreCase(InstallerSource.EXPECTED_SHA256)) {
            installer.delete();
            dl.deletePartial();
            publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                    InstallError.VERIFY, "Installer SHA-256 mismatch (corrupted or tampered file)",
                    0, 0, InstallStage.DOWNLOADING, ""));
            return;
        }
        if (stopped(ctx, InstallStage.EXTRACTING)) return;

        // Extract
        publish(new InstallState(InstallStage.EXTRACTING, 0, installer.length(),
                0, -1, 0, 0, "", null, "", 0, 0, InstallStage.EXTRACTING, ""));
        final int[] lastFilesTotal = new int[]{0};
        InstallerNative.ProgressListener listener = (inDone, inTotal, bytesWritten, filesDone, filesTotal, current) -> {
            lastFilesTotal[0] = filesTotal;
            publish(new InstallState(InstallStage.EXTRACTING, inDone, inTotal,
                    0, -1, filesDone, filesTotal, current, null, "", 0, 0, InstallStage.EXTRACTING, ""));
            return !(pauseRequested || cancelRequested);
        };
        String err = InstallerNative.nativeExtract(
                installer.getAbsolutePath(), staging.getAbsolutePath(), 128L * 1024 * 1024, listener);
        if (InstallerNative.CANCELLED.equals(err)) {
            stopped(ctx, InstallStage.EXTRACTING);
            return;
        }
        if (err != null && !err.isEmpty()) {
            String lo = err.toLowerCase(Locale.US);
            boolean noSpace = lo.contains("free storage") || lo.contains("no space");
            File sp = staging.getParentFile();
            publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                    noSpace ? InstallError.NO_SPACE : InstallError.EXTRACT, err,
                    noSpace ? InstallerSource.INSTALLED_SIZE_ESTIMATE : 0,
                    (noSpace && sp != null) ? sp.getUsableSpace() : 0,
                    InstallStage.EXTRACTING, ""));
            return;
        }

        // Verify extracted tree
        publish(new InstallState(InstallStage.VERIFYING, 0, 0, 0, -1, 0, lastFilesTotal[0],
                "", null, "", 0, 0, InstallStage.EXTRACTING, ""));
        int found = countFiles(staging);
        String problem = null;
        File lfsExe = new File(staging, "LFS.exe");
        if (!lfsExe.isFile() || lfsExe.length() == 0L) {
            problem = "LFS.exe missing";
        } else if (!new File(staging, "data/shaders").isDirectory()) {
            problem = "data/shaders missing";
        } else if (found < lastFilesTotal[0]) {
            problem = "expected " + lastFilesTotal[0] + " files, found " + found;
        }
        if (problem != null) {
            publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                    InstallError.VERIFY, problem, 0, 0, InstallStage.EXTRACTING, ""));
            return;
        }

        // Activate atomically with rollback if activation fails
        File target = targetDir(ctx);
        File backup = null;
        String note = "";
        if (target.exists()) {
            String ts = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
            File bk = new File(target.getParentFile(), "LFS.backup-" + ts);
            if (!target.renameTo(bk)) {
                publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                        InstallError.STORAGE, "cannot move existing LFS folder",
                        0, 0, InstallStage.EXTRACTING, ""));
                return;
            }
            backup = bk;
            note = bk.getName();
        }
        if (!staging.renameTo(target)) {
            if (backup != null && !target.exists()) {
                backup.renameTo(target);
            }
            publish(new InstallState(InstallStage.ERROR, 0, 0, 0, -1, 0, 0, "",
                    InstallError.STORAGE, "cannot activate installed folder",
                    0, 0, InstallStage.EXTRACTING, ""));
            return;
        }

        new SettingsStore(ctx).setGameDir(target.getAbsolutePath());
        installer.delete();
        new LfsDownloader(InstallerSource.URL, installer, userAgent()).deletePartial();
        publish(new InstallState(InstallStage.READY, 0, 0, 0, -1, found, found,
                "", null, "", 0, 0, InstallStage.EXTRACTING, note));
    }

    private static long dirSize(File d) {
        long s = 0L;
        File[] children = d.listFiles();
        if (children == null) return 0L;
        for (File f : children) {
            if (f.isDirectory()) s += dirSize(f);
            else if (f.isFile()) s += f.length();
        }
        return s;
    }

    private static int countFiles(File d) {
        int c = 0;
        File[] children = d.listFiles();
        if (children == null) return 0;
        for (File f : children) {
            if (f.isDirectory()) c += countFiles(f);
            else if (f.isFile() && !f.getName().endsWith(".lfspart")) c++;
        }
        return c;
    }

    private static void deleteRecursively(File f) {
        if (f == null || !f.exists()) return;
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File child : children) deleteRecursively(child);
            }
        }
        f.delete();
    }
}
