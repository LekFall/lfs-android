package com.lfsandroid;

public final class InstallState {
    public final InstallStage stage;
    public final long done;
    public final long total;
    public final long bytesPerSec;
    public final long etaSeconds;
    public final int filesDone;
    public final int filesTotal;
    public final String currentFile;
    public final InstallError error;
    public final String errorDetail;
    public final long needBytes;
    public final long freeBytes;
    public final InstallStage pausedDuring;
    public final String note;

    public InstallState() {
        this(InstallStage.IDLE, 0, 0, 0, -1, 0, 0, "", null, "", 0, 0, InstallStage.DOWNLOADING, "");
    }

    public InstallState(
            InstallStage stage,
            long done,
            long total,
            long bytesPerSec,
            long etaSeconds,
            int filesDone,
            int filesTotal,
            String currentFile,
            InstallError error,
            String errorDetail,
            long needBytes,
            long freeBytes,
            InstallStage pausedDuring,
            String note
    ) {
        this.stage = stage;
        this.done = done;
        this.total = total;
        this.bytesPerSec = bytesPerSec;
        this.etaSeconds = etaSeconds;
        this.filesDone = filesDone;
        this.filesTotal = filesTotal;
        this.currentFile = currentFile != null ? currentFile : "";
        this.error = error;
        this.errorDetail = errorDetail != null ? errorDetail : "";
        this.needBytes = needBytes;
        this.freeBytes = freeBytes;
        this.pausedDuring = pausedDuring != null ? pausedDuring : InstallStage.DOWNLOADING;
        this.note = note != null ? note : "";
    }

    public int getPercent() {
        if (total <= 0) return 0;
        long p = (done * 100L) / total;
        return (int) Math.max(0L, Math.min(100L, p));
    }

    public boolean isActive() {
        return stage == InstallStage.PREPARING
                || stage == InstallStage.DOWNLOADING
                || stage == InstallStage.EXTRACTING
                || stage == InstallStage.VERIFYING;
    }

    public InstallState withStage(InstallStage newStage) {
        return new InstallState(newStage, done, total, bytesPerSec, etaSeconds, filesDone, filesTotal,
                currentFile, error, errorDetail, needBytes, freeBytes, pausedDuring, note);
    }

    public InstallState asPaused(InstallStage during) {
        return new InstallState(InstallStage.PAUSED, done, total, 0, -1, filesDone, filesTotal,
                currentFile, error, errorDetail, needBytes, freeBytes, during, note);
    }

    public InstallState asNetworkError(String detail) {
        return new InstallState(InstallStage.ERROR, done, total, 0, etaSeconds, filesDone, filesTotal,
                currentFile, InstallError.NETWORK, detail, needBytes, freeBytes, pausedDuring, note);
    }

    public InstallState asRetrying(String retryNote) {
        return new InstallState(InstallStage.DOWNLOADING, done, total, 0, -1, filesDone, filesTotal,
                currentFile, error, errorDetail, needBytes, freeBytes, pausedDuring, retryNote);
    }
}
