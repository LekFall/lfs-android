package com.lfsandroid

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.ComponentCallbacks2
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.util.Log
import androidx.core.app.NotificationCompat
import java.util.concurrent.CopyOnWriteArrayList
import kotlin.concurrent.thread

/**
 * Foreground service keeping an active/suspended Live for Speed session alive when the user
 * switches apps or locks the screen, with Resume and Close actions in the notification.
 */
class GameSessionService : Service() {

    interface CloseListener {
        fun onSessionClosedExternally()
    }

    companion object {
        private const val TAG = "LFS-BgService"
        private const val CHANNEL = "lfs_session"
        private const val NOTIF_ID = 4201

        const val ACTION_ACTIVE = "com.lfsandroid.session.ACTIVE"
        const val ACTION_PAUSED = "com.lfsandroid.session.PAUSED"
        const val ACTION_RESUME = "com.lfsandroid.session.RESUME"
        const val ACTION_CLOSE = "com.lfsandroid.session.CLOSE"
        const val ACTION_STOP_SERVICE = "com.lfsandroid.session.STOP_SERVICE"
        const val EXTRA_ONLINE = "com.lfsandroid.session.ONLINE"

        private val closeListeners = CopyOnWriteArrayList<CloseListener>()

        fun addCloseListener(l: CloseListener) {
            closeListeners.addIfAbsent(l)
        }

        fun removeCloseListener(l: CloseListener) {
            closeListeners.remove(l)
        }

        fun notifyActive(ctx: Context, online: Boolean = false) =
            sendAction(ctx, ACTION_ACTIVE, allowFgsStart = true, online = online)
        fun notifyPaused(ctx: Context, online: Boolean = false) =
            sendAction(ctx, ACTION_PAUSED, allowFgsStart = false, online = online)
        fun requestClose(ctx: Context) = sendAction(ctx, ACTION_CLOSE, allowFgsStart = false)
        fun stopService(ctx: Context) = sendAction(ctx, ACTION_STOP_SERVICE, allowFgsStart = false)

        private fun sendAction(ctx: Context, action: String, allowFgsStart: Boolean, online: Boolean = false) {
            val intent = Intent(ctx, GameSessionService::class.java)
                .setAction(action)
                .putExtra(EXTRA_ONLINE, online)
            try {
                if (allowFgsStart && Build.VERSION.SDK_INT >= 26) {
                    ctx.startForegroundService(intent)
                } else {
                    ctx.startService(intent)
                }
            } catch (e: Exception) {
                Log.w(TAG, "sendAction($action) skipped: ${e.message}")
            }
        }
    }

    @Volatile private var pausedState = false
    @Volatile private var onlineState = false
    @Volatile private var closing = false

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        if (Build.VERSION.SDK_INT >= 26) {
            val nm = getSystemService(NotificationManager::class.java)
            nm.createNotificationChannel(
                NotificationChannel(
                    CHANNEL,
                    getString(R.string.bg_channel),
                    NotificationManager.IMPORTANCE_LOW
                ).apply {
                    setShowBadge(false)
                }
            )
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP_SERVICE -> {
                stopForegroundCompat()
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_CLOSE -> {
                closeSessionCleanly("notification close")
                return START_NOT_STICKY
            }
            ACTION_RESUME -> {
                val launch = Intent(this, GameActivity::class.java).apply {
                    addFlags(
                        Intent.FLAG_ACTIVITY_NEW_TASK or
                            Intent.FLAG_ACTIVITY_REORDER_TO_FRONT or
                            Intent.FLAG_ACTIVITY_SINGLE_TOP
                    )
                }
                runCatching { startActivity(launch) }
                return START_STICKY
            }
            ACTION_PAUSED -> {
                pausedState = true
                onlineState = intent.getBooleanExtra(EXTRA_ONLINE, false)
                startOrUpdateForeground(paused = true, online = onlineState)
                return START_STICKY
            }
            else -> { // ACTION_ACTIVE or null
                pausedState = false
                onlineState = intent?.getBooleanExtra(EXTRA_ONLINE, false) ?: false
                startOrUpdateForeground(paused = false, online = onlineState)
                return START_STICKY
            }
        }
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        // User swiped the app away from Recents: stop cleanly so cfg.txt is preserved and no orphan remains.
        Log.i(TAG, "onTaskRemoved -> closing LFS session cleanly")
        closeSessionCleanly("task removed")
        super.onTaskRemoved(rootIntent)
    }

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        if (!LfsNative.nativeIsRunning()) return
        val settings = SettingsStore(this)
        val suspended = LfsNative.nativeIsSuspended()
        Log.i(TAG, "onTrimMemory(level=$level, suspended=$suspended, stopOnLowMem=${settings.stopOnLowMemory})")
        if (suspended && settings.stopOnLowMemory &&
            (level >= ComponentCallbacks2.TRIM_MEMORY_COMPLETE ||
                level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL)
        ) {
            Log.w(TAG, "Critical memory pressure (level=$level) while suspended -> stopping session cleanly")
            closeSessionCleanly("low memory trim level=$level")
        }
    }

    private fun closeSessionCleanly(reason: String) {
        if (closing) return
        closing = true
        Log.i(TAG, "Closing LFS session ($reason)")
        for (l in closeListeners) {
            runCatching { l.onSessionClosedExternally() }
        }
        thread(name = "lfs-bg-stop") {
            runCatching { LfsNative.nativeStop() }
            stopForegroundCompat()
            stopSelf()
            closing = false
        }
    }

    private fun startOrUpdateForeground(paused: Boolean, online: Boolean) {
        val notif = buildNotification(paused, online)
        try {
            if (Build.VERSION.SDK_INT >= 34) {
                startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
            } else {
                startForeground(NOTIF_ID, notif)
            }
        } catch (e: Exception) {
            Log.w(TAG, "startForeground failed: ${e.message}")
            runCatching { getSystemService(NotificationManager::class.java).notify(NOTIF_ID, notif) }
        }
    }

    private fun stopForegroundCompat() {
        runCatching {
            if (Build.VERSION.SDK_INT >= 24) {
                stopForeground(STOP_FOREGROUND_REMOVE)
            } else {
                @Suppress("DEPRECATION")
                stopForeground(true)
            }
        }
    }

    private fun servicePi(action: String, code: Int): PendingIntent {
        val i = Intent(this, GameSessionService::class.java).setAction(action)
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or
            (if (Build.VERSION.SDK_INT >= 23) PendingIntent.FLAG_IMMUTABLE else 0)
        return PendingIntent.getService(this, code, i, flags)
    }

    private fun resumeActivityPi(): PendingIntent {
        val i = Intent(this, GameActivity::class.java).apply {
            addFlags(
                Intent.FLAG_ACTIVITY_NEW_TASK or
                    Intent.FLAG_ACTIVITY_REORDER_TO_FRONT or
                    Intent.FLAG_ACTIVITY_SINGLE_TOP
            )
        }
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or
            (if (Build.VERSION.SDK_INT >= 23) PendingIntent.FLAG_IMMUTABLE else 0)
        return PendingIntent.getActivity(this, 10, i, flags)
    }

    private fun buildNotification(paused: Boolean, online: Boolean): Notification {
        val title = getString(R.string.bg_notif_title)
        val text = getString(
            when {
                paused && online -> R.string.bg_notif_paused_online
                paused -> R.string.bg_notif_paused
                online -> R.string.bg_notif_running_online
                else -> R.string.bg_notif_running
            }
        )
        val b = NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_stat_lfs)
            .setContentTitle(title)
            .setContentText(text)
            .setContentIntent(resumeActivityPi())
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .setCategory(NotificationCompat.CATEGORY_SERVICE)
        if (paused) {
            b.addAction(0, getString(R.string.bg_action_resume), resumeActivityPi())
        }
        b.addAction(0, getString(R.string.bg_action_close), servicePi(ACTION_CLOSE, 11))
        return b.build()
    }
}
