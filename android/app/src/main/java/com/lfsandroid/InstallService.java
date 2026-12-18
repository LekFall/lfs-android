package com.lfsandroid;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.drawable.Icon;
import android.os.Build;
import android.os.IBinder;
import android.text.format.Formatter;

/** Foreground service hosting the download/extract pipeline so it survives leaving the app. */
public final class InstallService extends Service implements InstallManager.Listener {
    public static final String ACTION_START = "com.lfsandroid.installer.START";
    public static final String ACTION_PAUSE = "com.lfsandroid.installer.PAUSE";
    public static final String ACTION_CANCEL = "com.lfsandroid.installer.CANCEL";
    private static final String CHANNEL = "installer";
    private static final int NOTIF_ID = 4101;

    private Thread worker = null;
    private long lastNotify = 0L;
    private InstallStage lastStage = null;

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
                nm.createNotificationChannel(
                        new NotificationChannel(CHANNEL, getString(R.string.inst_channel),
                                NotificationManager.IMPORTANCE_LOW));
            }
        }
        InstallManager.addListener(this);
    }

    @Override
    public void onDestroy() {
        InstallManager.removeListener(this);
        super.onDestroy();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent != null ? intent.getAction() : null;
        if (ACTION_PAUSE.equals(action)) {
            InstallManager.pause();
            return START_NOT_STICKY;
        }
        if (ACTION_CANCEL.equals(action)) {
            InstallManager.cancel(this);
            if (worker == null || !worker.isAlive()) {
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf();
            }
            return START_NOT_STICKY;
        }

        startForegroundCompat(buildNotification(InstallManager.getState().withStage(InstallStage.PREPARING)));
        if (worker == null || !worker.isAlive()) {
            worker = new Thread(() -> {
                InstallManager.runPipeline(getApplicationContext());
                InstallState st = InstallManager.getState();
                if (st.stage == InstallStage.IDLE) {
                    stopForeground(STOP_FOREGROUND_REMOVE);
                } else {
                    stopForeground(STOP_FOREGROUND_DETACH);
                    notifyNow(st);
                }
                stopSelf();
            }, "lfs-installer");
            worker.start();
        }
        return START_NOT_STICKY;
    }

    private void startForegroundCompat(Notification n) {
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(NOTIF_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        } else {
            startForeground(NOTIF_ID, n);
        }
    }

    @Override
    public void onInstallStateChanged(InstallState state) {
        long now = System.currentTimeMillis();
        if (state.stage != lastStage || now - lastNotify >= 1000) {
            lastStage = state.stage;
            lastNotify = now;
            if (state.isActive()) {
                notifyNow(state);
            }
        }
    }

    private void notifyNow(InstallState state) {
        try {
            NotificationManager nm = getSystemService(NotificationManager.class);
            if (nm != null) nm.notify(NOTIF_ID, buildNotification(state));
        } catch (Throwable ignored) {}
    }

    private PendingIntent pi(String action, int code) {
        Intent i = new Intent(this, InstallService.class).setAction(action);
        int flags = PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE;
        if (ACTION_START.equals(action) && Build.VERSION.SDK_INT >= 26) {
            return PendingIntent.getForegroundService(this, code, i, flags);
        }
        return PendingIntent.getService(this, code, i, flags);
    }

    private Notification.Action makeAction(String title, PendingIntent intent) {
        return new Notification.Action.Builder((Icon) null, title, intent).build();
    }

    private Notification buildNotification(InstallState s) {
        PendingIntent open = PendingIntent.getActivity(
                this, 0,
                new Intent(this, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE
        );
        Notification.Builder b = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_stat_lfs)
                .setContentTitle(getString(R.string.inst_notif_title))
                .setContentIntent(open)
                .setOnlyAlertOnce(true)
                .setCategory(Notification.CATEGORY_PROGRESS);

        switch (s.stage) {
            case PREPARING:
                b.setContentText(getString(R.string.inst_preparing))
                        .setProgress(0, 0, true)
                        .setOngoing(true);
                break;
            case DOWNLOADING: {
                String speed = Formatter.formatFileSize(this, s.bytesPerSec);
                b.setContentText(getString(R.string.inst_notif_downloading, s.getPercent(), speed))
                        .setProgress(100, s.getPercent(), s.total <= 0)
                        .setOngoing(true)
                        .addAction(makeAction(getString(R.string.inst_pause), pi(ACTION_PAUSE, 1)))
                        .addAction(makeAction(getString(R.string.inst_cancel), pi(ACTION_CANCEL, 2)));
                break;
            }
            case EXTRACTING:
                b.setContentText(getString(R.string.inst_notif_extracting, s.getPercent(), s.filesDone, s.filesTotal))
                        .setProgress(100, s.getPercent(), s.total <= 0)
                        .setOngoing(true)
                        .addAction(makeAction(getString(R.string.inst_pause), pi(ACTION_PAUSE, 1)))
                        .addAction(makeAction(getString(R.string.inst_cancel), pi(ACTION_CANCEL, 2)));
                break;
            case VERIFYING:
                b.setContentText(getString(R.string.inst_verifying))
                        .setProgress(0, 0, true)
                        .setOngoing(true);
                break;
            case PAUSED:
                b.setContentText(getString(R.string.inst_notif_paused, s.getPercent()))
                        .setProgress(100, s.getPercent(), false)
                        .setOngoing(false)
                        .addAction(makeAction(getString(R.string.inst_resume), pi(ACTION_START, 3)))
                        .addAction(makeAction(getString(R.string.inst_cancel), pi(ACTION_CANCEL, 2)));
                break;
            case READY:
                b.setContentText(getString(R.string.inst_ready))
                        .setProgress(0, 0, false)
                        .setAutoCancel(true)
                        .setOngoing(false);
                break;
            case ERROR:
                b.setContentText(getString(R.string.inst_failed))
                        .setProgress(0, 0, false)
                        .setAutoCancel(true)
                        .setOngoing(false)
                        .addAction(makeAction(getString(R.string.inst_retry), pi(ACTION_START, 3)));
                break;
            case IDLE:
            default:
                b.setContentText("");
                break;
        }
        return b.build();
    }
}
