package com.lfsandroid;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.Properties;

/**
 * Resumable HTTP downloader (Range / If-Range) writing to {@code <dest>.part}; on success the part
 * file is renamed to {@code dest}. Blocking: call {@link #run(ProgressCallback)} from a worker
 * thread, stop it with {@link #pause()} or {@link #cancel()} from any thread.
 */
public final class LfsDownloader {
    public enum Outcome {
        COMPLETED, PAUSED, CANCELLED
    }

    public static final class Progress {
        public final long downloaded;
        public final long total;
        public final long bytesPerSec;

        public Progress(long downloaded, long total, long bytesPerSec) {
            this.downloaded = downloaded;
            this.total = total;
            this.bytesPerSec = bytesPerSec;
        }
    }

    public interface ProgressCallback {
        void onProgress(Progress progress);
    }

    private final String url;
    private final File dest;
    private final String userAgent;
    private final File part;
    private final File meta;

    private volatile int stopRequest = 0; // 0 = none, 1 = pause, 2 = cancel
    private volatile HttpURLConnection conn = null;

    public LfsDownloader(String url, File dest, String userAgent) {
        this.url = url;
        this.dest = dest;
        this.userAgent = userAgent;
        this.part = new File(dest.getPath() + ".part");
        this.meta = new File(dest.getPath() + ".meta");
    }

    public void pause() {
        stop(1);
    }

    public void cancel() {
        stop(2);
    }

    private void stop(int kind) {
        stopRequest = kind;
        HttpURLConnection c = conn;
        if (c != null) {
            try {
                c.disconnect();
            } catch (Throwable ignored) {}
        }
    }

    public long partialBytes() {
        if (dest.isFile()) return dest.length();
        if (part.isFile()) return part.length();
        return 0L;
    }

    public long knownTotal() {
        String s = loadMeta().getProperty("total");
        if (s == null) return 0L;
        try {
            return Long.parseLong(s);
        } catch (NumberFormatException ignored) {
            return 0L;
        }
    }

    public void deletePartial() {
        part.delete();
        meta.delete();
    }

    private Properties loadMeta() {
        Properties p = new Properties();
        if (meta.isFile()) {
            try (FileInputStream fis = new FileInputStream(meta)) {
                p.load(fis);
            } catch (Throwable ignored) {}
        }
        return p;
    }

    private void saveMeta(long total, String etag, String lastModified) {
        Properties p = new Properties();
        p.setProperty("url", url);
        p.setProperty("total", Long.toString(total));
        if (etag != null) p.setProperty("etag", etag);
        if (lastModified != null) p.setProperty("lastModified", lastModified);
        try (FileOutputStream fos = new FileOutputStream(meta)) {
            p.store(fos, null);
        } catch (Throwable ignored) {}
    }

    private HttpURLConnection open(long startAt, String validator) throws IOException {
        URL target = new URL(url);
        int hops = 0;
        while (true) {
            if (!"https".equals(target.getProtocol())) {
                throw new IOException("Refusing non-HTTPS URL: " + target);
            }
            HttpURLConnection c = (HttpURLConnection) target.openConnection();
            c.setInstanceFollowRedirects(false);
            c.setConnectTimeout(20_000);
            c.setReadTimeout(30_000);
            c.setRequestProperty("User-Agent", userAgent);
            c.setRequestProperty("Accept-Encoding", "identity");
            if (startAt > 0) {
                c.setRequestProperty("Range", "bytes=" + startAt + "-");
                if (validator != null) {
                    c.setRequestProperty("If-Range", validator);
                }
            }
            conn = c;
            int code = c.getResponseCode();
            if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
                String loc = c.getHeaderField("Location");
                if (loc == null) throw new IOException("Redirect without Location");
                c.disconnect();
                if (++hops > 6) throw new IOException("Too many redirects");
                target = new URL(target, loc);
                continue;
            }
            return c;
        }
    }

    public Outcome run(ProgressCallback onProgress) throws IOException {
        stopRequest = 0;
        File parent = dest.getParentFile();
        if (parent != null) parent.mkdirs();

        if (dest.isFile() && dest.length() == InstallerSource.EXPECTED_SIZE) {
            long total = knownTotal();
            if (total == 0L || total == dest.length()) {
                onProgress.onProgress(new Progress(dest.length(), dest.length(), 0));
                return Outcome.COMPLETED;
            }
            dest.delete();
        } else if (dest.isFile()) {
            dest.delete();
        }

        Properties m = loadMeta();
        long existing = part.isFile() ? part.length() : 0L;
        if (!url.equals(m.getProperty("url"))) {
            deletePartial();
            existing = 0;
            m = new Properties();
        }
        String validator = m.getProperty("etag");
        if (validator == null) validator = m.getProperty("lastModified");
        if (existing > 0 && validator == null) {
            deletePartial();
            existing = 0;
        }

        HttpURLConnection c;
        try {
            c = open(existing, validator);
        } catch (IOException e) {
            if (stopRequest != 0) return stopOutcome();
            throw e;
        }

        try {
            int code = c.getResponseCode();
            long total;
            boolean append;
            if (code == 206) {
                String cr = c.getHeaderField("Content-Range");
                if (cr == null) throw new IOException("Missing Content-Range");
                String rest = cr.startsWith("bytes ") ? cr.substring(6).trim() : cr.trim();
                int dash = rest.indexOf('-');
                int slash = rest.indexOf('/');
                if (dash < 0 || slash < 0) throw new IOException("Malformed Content-Range: " + cr);
                long start = parseLongOr(rest.substring(0, dash), -1L);
                total = parseLongOr(rest.substring(slash + 1), -1L);
                if (start != existing) throw new IOException("Server returned unexpected range: " + cr);
                append = true;
            } else if (code == 200) {
                total = c.getContentLengthLong();
                append = false;
                existing = 0;
            } else if (code == 416) {
                long known = knownTotal();
                if (existing > 0 && known == existing) {
                    finish();
                    onProgress.onProgress(new Progress(existing, existing, 0));
                    return Outcome.COMPLETED;
                }
                deletePartial();
                throw new IOException("Resume rejected by server (HTTP 416), restarting");
            } else {
                throw new IOException("HTTP " + code);
            }

            if (total <= 0) throw new IOException("Server did not report the file size");
            if (total != InstallerSource.EXPECTED_SIZE) {
                throw new IOException("Unexpected installer size (" + total + " bytes; expected "
                        + InstallerSource.EXPECTED_SIZE + ")");
            }

            String etag = c.getHeaderField("ETag");
            if (etag != null && etag.startsWith("W/")) etag = null;
            saveMeta(total, etag, c.getHeaderField("Last-Modified"));

            long downloaded = existing;
            byte[] buf = new byte[128 * 1024];
            long lastTick = System.nanoTime();
            long lastBytes = downloaded;
            double speed = 0.0;
            onProgress.onProgress(new Progress(downloaded, total, 0));

            try (FileOutputStream out = new FileOutputStream(part, append);
                 InputStream ins = c.getInputStream()) {
                while (true) {
                    if (stopRequest != 0) return stopOutcome();
                    int n;
                    try {
                        n = ins.read(buf);
                    } catch (IOException e) {
                        if (stopRequest != 0) return stopOutcome();
                        throw e;
                    }
                    if (n < 0) break;
                    out.write(buf, 0, n);
                    downloaded += n;
                    long now = System.nanoTime();
                    double dt = (now - lastTick) / 1e9;
                    if (dt >= 0.5) {
                        double inst = (downloaded - lastBytes) / dt;
                        speed = (speed == 0.0) ? inst : (speed * 0.7 + inst * 0.3);
                        lastTick = now;
                        lastBytes = downloaded;
                        onProgress.onProgress(new Progress(downloaded, total, (long) speed));
                    }
                }
                out.flush();
                try {
                    out.getFD().sync();
                } catch (Throwable ignored) {}
            }

            if (downloaded != total) {
                throw new IOException("Connection closed early (" + downloaded + " of " + total + " bytes)");
            }
            finish();
            onProgress.onProgress(new Progress(total, total, 0));
            return Outcome.COMPLETED;
        } finally {
            try {
                c.disconnect();
            } catch (Throwable ignored) {}
            conn = null;
        }
    }

    private Outcome stopOutcome() {
        return stopRequest == 2 ? Outcome.CANCELLED : Outcome.PAUSED;
    }

    private void finish() throws IOException {
        if (dest.exists()) dest.delete();
        if (!part.renameTo(dest)) throw new IOException("Cannot finalize download");
    }

    private static long parseLongOr(String s, long fallback) {
        try {
            return Long.parseLong(s.trim());
        } catch (NumberFormatException ignored) {
            return fallback;
        }
    }
}
