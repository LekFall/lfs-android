package com.lfsandroid;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Locale;

/** Official LFS installer location (user-initiated download only). */
public final class InstallerSource {
    public static final String URL = "https://www.lfs.net/file_lfs.php?name=LFS_S3_7G_setup.exe";
    public static final String FILE_NAME = "LFS_S3_7G_setup.exe";

    /** Verified exact byte length of the official LFS_S3_7G_setup.exe installer. */
    public static final long EXPECTED_SIZE = 547_029_815L;

    /** Verified SHA-256 of the official LFS_S3_7G_setup.exe installer (checked prior to extraction). */
    public static final String EXPECTED_SHA256 =
            "95f5af14cc79d0a0b1452d5cd257755f912b73dc06417434954ea06889848662";

    /** Sanity lower bound for a complete installer (the real one is ~547 MB). */
    public static final long MIN_VALID_SIZE = 100L * 1024 * 1024;

    /** Approximate unpacked size of LFS S3 (1.56 GB) plus slack. */
    public static final long INSTALLED_SIZE_ESTIMATE = 1_700L * 1024 * 1024;

    public interface ContinueCheck {
        boolean shouldContinue();
    }

    private InstallerSource() {}

    public static String computeSha256(File file) throws IOException {
        return computeSha256(file, () -> true);
    }

    /** Computes streaming SHA-256 of file; returns null if check aborts or file missing. */
    public static String computeSha256(File file, ContinueCheck check) throws IOException {
        if (file == null || !file.isFile()) return null;
        MessageDigest md;
        try {
            md = MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IOException("SHA-256 unavailable", e);
        }
        byte[] buf = new byte[256 * 1024];
        try (FileInputStream ins = new FileInputStream(file)) {
            while (true) {
                if (check != null && !check.shouldContinue()) return null;
                int n = ins.read(buf);
                if (n < 0) break;
                md.update(buf, 0, n);
            }
        }
        byte[] digest = md.digest();
        StringBuilder sb = new StringBuilder(digest.length * 2);
        for (byte b : digest) {
            sb.append(String.format(Locale.US, "%02x", b & 0xFF));
        }
        return sb.toString();
    }
}
