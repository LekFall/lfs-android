package com.lfsandroid;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ComponentCallbacks2;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.drawable.Icon;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

import java.util.concurrent.CopyOnWriteArrayList;

/**
 * Foreground service keeping an active/suspended Live for Speed session alive when the user
 * switches apps or locks the screen, with Resume and Close actions in the notification.
 */
public final class GameSessionService extends Service {
    public interface CloseListener {
        void onSessionClosedExternally();
    }

    private static final String TAG = "LFS-BgService";
    private static final String CHANNEL = "lfs_session";
    private static final int NOTIF_ID = 4201;

    public static final String ACTION_ACTIVE = "com.lfsandroid.session.ACTIVE";
    public static final String ACTION_PAUSED = "com.lfsandroid.session.PAUSED";
    public static final String ACTION_RESUME = "com.lfsandroid.session.RESUME";
    public static final String ACTION_CLOSE = "com.lfsandroid.session.CLOSE";
    public static final String ACTION_STOP_SERVICE = "com.lfsandroid.session.STOP_SERVICE";
    public static final String EXTRA_ONLINE = "com.lfsandroid.session.ONLINE";

    private static final CopyOnWriteArrayList<CloseListener> closeListeners = new CopyOnWriteArrayList<>();

    public static void addCloseListener(CloseListener l) {
        closeListeners.addIfAbsent(l);
    }

    public static void removeCloseListener(CloseListener l) {
        closeListeners.remove(l);
    }

    public static void notifyActive(Context ctx, boolean online) {
        sendAction(ctx, ACTION_ACTIVE, true, online);
    }

    public static void notifyPaused(Context ctx, boolean online) {
        sendAction(ctx, ACTION_PAUSED, false, online);
    }

    public static void requestClose(Context ctx) {
        sendAction(ctx, ACTION_CLOSE, false, false);
    }

    public static void stopService(Context ctx) {
        sendAction(ctx, ACTION_STOP_SERVICE, false, false);
    }

    private static void sendAction(Context ctx, String action, boolean allowFgsStart, boolean online) {
        Intent intent = new Intent(ctx, GameSessionService.class)
                .setAction(action)
                .putExtra(EXTRA_ONLINE, online);
        try {
            if (allowFgsStart && Build.VERSION.SDK_INT >= 26) {
                ctx.startForegroundService(intent);
            } else {
                ctx.startService(intent);
            }
        } catch (Exception e) {
            Log.w(TAG, "sendAction(" + action + ") skipped: " + e.getMessage());
        }
    }

    private volatile boolean pausedState = false;
    private volatile boolean onlineState = false;
    private volatile boolean closing = false;

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        if (Build.VERSION.SDK_INT >= 26) {
            NotificationManager nm = getSystemService(NotificationManager.class);
            if (nm != null) {
                NotificationChannel ch = new NotificationChannel(
                        CHANNEL, getString(R.string.bg_channel), NotificationManager.IMPORTANCE_LOW);
                ch.setShowBadge(false);
                nm.createNotificationChannel(ch);
            }
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent != null ? intent.getAction() : null;
        if (ACTION_STOP_SERVICE.equals(action)) {
            stopForegroundCompat();
            stopSelf();
            return START_NOT_STICKY;
        }
        if (ACTION_CLOSE.equals(action)) {
            closeSessionCleanly("notification close");
            return START_NOT_STICKY;
        }
        if (ACTION_RESUME.equals(action)) {
            Intent launch = new Intent(this, GameActivity.class);
            launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                    | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT
                    | Intent.FLAG_ACTIVITY_SINGLE_TOP);
            try {
                startActivity(launch);
            } catch (Throwable ignored) {}
            return START_STICKY;
        }
        if (ACTION_PAUSED.equals(action)) {
            pausedState = true;
            onlineState = intent.getBooleanExtra(EXTRA_ONLINE, false);
            startOrUpdateForeground(true, onlineState);
            return START_STICKY;
        }
        pausedState = false;
        onlineState = intent != null && intent.getBooleanExtra(EXTRA_ONLINE, false);
        startOrUpdateForeground(false, onlineState);
        return START_STICKY;
    }

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        Log.i(TAG, "onTaskRemoved -> closing LFS session cleanly");
        closeSessionCleanly("task removed");
        super.onTaskRemoved(rootIntent);
    }

    @Override
    public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (!LfsNative.nativeIsRunning()) return;
        SettingsStore settings = new SettingsStore(this);
        boolean suspended = LfsNative.nativeIsSuspended();
        Log.i(TAG, "onTrimMemory(level=" + level + ", suspended=" + suspended
                + ", stopOnLowMem=" + settings.isStopOnLowMemory() + ")");
        if (suspended && settings.isStopOnLowMemory()
                && (level >= ComponentCallbacks2.TRIM_MEMORY_COMPLETE
                || level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL)) {
            Log.w(TAG, "Critical memory pressure (level=" + level + ") while suspended -> stopping session cleanly");
            closeSessionCleanly("low memory trim level=" + level);
        }
    }

    private void closeSessionCleanly(String reason) {
        if (closing) return;
        closing = true;
        Log.i(TAG, "Closing LFS session (" + reason + ")");
        for (CloseListener l : closeListeners) {
            try {
                l.onSessionClosedExternally();
            } catch (Throwable ignored) {}
        }
        new Thread(() -> {
            try {
                LfsNative.nativeStop();
            } catch (Throwable ignored) {}
            stopForegroundCompat();
            stopSelf();
            closing = false;
        }, "lfs-bg-stop").start();
    }

    private void startOrUpdateForeground(boolean paused, boolean online) {
        Notification notif = buildNotification(paused, online);
        try {
            if (Build.VERSION.SDK_INT >= 34) {
                startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            } else {
                startForeground(NOTIF_ID, notif);
            }
        } catch (Exception e) {
            Log.w(TAG, "startForeground failed: " + e.getMessage());
            try {
                NotificationManager nm = getSystemService(NotificationManager.class);
                if (nm != null) nm.notify(NOTIF_ID, notif);
            } catch (Throwable ignored) {}
        }
    }

    private void stopForegroundCompat() {
        try {
            stopForeground(STOP_FOREGROUND_REMOVE);
        } catch (Throwable ignored) {}
    }

    private PendingIntent servicePi(String action, int code) {
        Intent i = new Intent(this, GameSessionService.class).setAction(action);
        return PendingIntent.getService(this, code, i,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
    }

    private PendingIntent resumeActivityPi() {
        Intent i = new Intent(this, GameActivity.class);
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT
                | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        return PendingIntent.getActivity(this, 10, i,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
    }

    private Notification.Action makeAction(String title, PendingIntent pi) {
        return new Notification.Action.Builder((Icon) null, title, pi).build();
    }

    private Notification buildNotification(boolean paused, boolean online) {
        String title = getString(R.string.bg_notif_title);
        int textRes;
        if (paused && online) textRes = R.string.bg_notif_paused_online;
        else if (paused) textRes = R.string.bg_notif_paused;
        else if (online) textRes = R.string.bg_notif_running_online;
        else textRes = R.string.bg_notif_running;

        Notification.Builder b = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_stat_lfs)
                .setContentTitle(title)
                .setContentText(getString(textRes))
                .setContentIntent(resumeActivityPi())
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setCategory(Notification.CATEGORY_SERVICE);
        if (paused) {
            b.addAction(makeAction(getString(R.string.bg_action_resume), resumeActivityPi()));
        }
        b.addAction(makeAction(getString(R.string.bg_action_close), servicePi(ACTION_CLOSE, 11)));
        return b.build();
    }
}
