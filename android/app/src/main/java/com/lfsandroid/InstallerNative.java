package com.lfsandroid;

/** JNI facade for the native NSIS extractor (LFS_S3_*_setup.exe -> game folder). */
public final class InstallerNative {
    public interface ProgressListener {
        /** Return false to cancel. Called from the extraction thread. */
        boolean onProgress(
                long inputDone,
                long inputTotal,
                long bytesWritten,
                int filesDone,
                int filesTotal,
                String currentFile
        );
    }

    public static final String CANCELLED = "CANCELLED";

    static {
        System.loadLibrary("lfs_runtime");
    }

    private InstallerNative() {}

    /** Returns "" on success, CANCELLED if cancelled, otherwise an English error text. */
    public static native String nativeExtract(
            String archive,
            String destDir,
            long minFreeBytes,
            ProgressListener listener
    );
}
