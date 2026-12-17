package com.lfsandroid

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.text.format.Formatter
import androidx.core.app.NotificationCompat
import kotlin.concurrent.thread

/** Foreground service hosting the download/extract pipeline so it survives leaving the app. */
class InstallService : Service(), InstallManager.Listener {
    companion object {
        const val ACTION_START = "com.lfsandroid.installer.START"
        const val ACTION_PAUSE = "com.lfsandroid.installer.PAUSE"
        const val ACTION_CANCEL = "com.lfsandroid.installer.CANCEL"
        private const val CHANNEL = "installer"
        private const val NOTIF_ID = 4101
    }

    private var worker: Thread? = null
    private var lastNotify = 0L
    private var lastStage: InstallStage? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        if (Build.VERSION.SDK_INT >= 26) {
            val nm = getSystemService(NotificationManager::class.java)
            nm.createNotificationChannel(
                NotificationChannel(CHANNEL, getString(R.string.inst_channel), NotificationManager.IMPORTANCE_LOW)
            )
        }
        InstallManager.addListener(this)
    }

    override fun onDestroy() {
        InstallManager.removeListener(this)
        super.onDestroy()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_PAUSE -> {
                InstallManager.pause()
                return START_NOT_STICKY
            }
            ACTION_CANCEL -> {
                InstallManager.cancel(this)
                if (worker?.isAlive != true) {
                    stopForeground(STOP_FOREGROUND_REMOVE)
                    stopSelf()
                }
                return START_NOT_STICKY
            }
        }
        startForegroundCompat(buildNotification(InstallManager.state.copy(stage = InstallStage.PREPARING)))
        if (worker?.isAlive != true) {
            worker = thread(name = "lfs-installer") {
                InstallManager.runPipeline(applicationContext)
                // Pipeline ended (done, paused, failed or cancelled).
                val st = InstallManager.state
                if (st.stage == InstallStage.IDLE) {
                    stopForeground(STOP_FOREGROUND_REMOVE)
                } else {
                    // Keep a final, dismissible notification (Resume / result).
                    stopForeground(STOP_FOREGROUND_DETACH)
                    notifyNow(st)
                }
                stopSelf()
            }
        }
        return START_NOT_STICKY
    }

    private fun startForegroundCompat(n: Notification) {
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(NOTIF_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        } else {
            startForeground(NOTIF_ID, n)
        }
    }

    override fun onInstallStateChanged(state: InstallState) {
        val now = System.currentTimeMillis()
        if (state.stage != lastStage || now - lastNotify >= 1000) {
            lastStage = state.stage
            lastNotify = now
            if (state.active) notifyNow(state)
        }
    }

    private fun notifyNow(state: InstallState) {
        runCatching { getSystemService(NotificationManager::class.java).notify(NOTIF_ID, buildNotification(state)) }
    }

    private fun pi(action: String, code: Int): PendingIntent {
        val i = Intent(this, InstallService::class.java).setAction(action)
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or (if (Build.VERSION.SDK_INT >= 23) PendingIntent.FLAG_IMMUTABLE else 0)
        return if (action == ACTION_START && Build.VERSION.SDK_INT >= 26) {
            PendingIntent.getForegroundService(this, code, i, flags)
        } else {
            PendingIntent.getService(this, code, i, flags)
        }
    }

    private fun buildNotification(s: InstallState): Notification {
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_UPDATE_CURRENT or (if (Build.VERSION.SDK_INT >= 23) PendingIntent.FLAG_IMMUTABLE else 0)
        )
        val b = NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle(getString(R.string.inst_notif_title))
            .setContentIntent(open)
            .setOnlyAlertOnce(true)
            .setCategory(NotificationCompat.CATEGORY_PROGRESS)
        when (s.stage) {
            InstallStage.PREPARING -> b.setContentText(getString(R.string.inst_preparing)).setProgress(0, 0, true).setOngoing(true)
            InstallStage.DOWNLOADING -> {
                val speed = Formatter.formatFileSize(this, s.bytesPerSec)
                b.setContentText(getString(R.string.inst_notif_downloading, s.percent, speed))
                    .setProgress(100, s.percent, s.total <= 0)
                    .setOngoing(true)
                    .addAction(0, getString(R.string.inst_pause), pi(ACTION_PAUSE, 1))
                    .addAction(0, getString(R.string.inst_cancel), pi(ACTION_CANCEL, 2))
            }
            InstallStage.EXTRACTING -> {
                b.setContentText(getString(R.string.inst_notif_extracting, s.percent, s.filesDone, s.filesTotal))
                    .setProgress(100, s.percent, s.total <= 0)
                    .setOngoing(true)
                    .addAction(0, getString(R.string.inst_pause), pi(ACTION_PAUSE, 1))
                    .addAction(0, getString(R.string.inst_cancel), pi(ACTION_CANCEL, 2))
            }
            InstallStage.VERIFYING -> b.setContentText(getString(R.string.inst_verifying)).setProgress(0, 0, true).setOngoing(true)
            InstallStage.PAUSED -> b.setContentText(getString(R.string.inst_notif_paused, s.percent))
                .setSmallIcon(android.R.drawable.ic_media_pause)
                .setProgress(100, s.percent, false)
                .setOngoing(false)
                .addAction(0, getString(R.string.inst_resume), pi(ACTION_START, 3))
                .addAction(0, getString(R.string.inst_cancel), pi(ACTION_CANCEL, 2))
            InstallStage.READY -> b.setContentText(getString(R.string.inst_ready)).setProgress(0, 0, false)
                .setSmallIcon(android.R.drawable.stat_sys_download_done).setAutoCancel(true).setOngoing(false)
            InstallStage.ERROR -> b.setContentText(getString(R.string.inst_failed)).setProgress(0, 0, false)
                .setSmallIcon(android.R.drawable.stat_notify_error).setAutoCancel(true).setOngoing(false)
                .addAction(0, getString(R.string.inst_retry), pi(ACTION_START, 3))
            InstallStage.IDLE -> b.setContentText("")
        }
        return b.build()
    }
}
