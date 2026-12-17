package com.lfsandroid

/** JNI facade for the native NSIS extractor (LFS_S3_*_setup.exe -> game folder). */
object InstallerNative {
    fun interface ProgressListener {
        /** Return false to cancel. Called from the extraction thread. */
        fun onProgress(
            inputDone: Long,
            inputTotal: Long,
            bytesWritten: Long,
            filesDone: Int,
            filesTotal: Int,
            currentFile: String
        ): Boolean
    }

    const val CANCELLED = "CANCELLED"

    init {
        System.loadLibrary("lfs_runtime")
    }

    /** Returns "" on success, [CANCELLED] if cancelled, otherwise an English error text. */
    @JvmStatic
    external fun nativeExtract(
        archive: String,
        destDir: String,
        minFreeBytes: Long,
        listener: ProgressListener
    ): String
}
