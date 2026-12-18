package com.lfsandroid;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.text.TextUtils;
import android.text.format.Formatter;
import android.view.Gravity;
import android.view.View;
import android.widget.CheckBox;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

public final class MainActivity extends Activity implements InstallManager.Listener {
    private static final int REQ_NOTIF_PERM = 1001;
    private static final int REQ_PICK_FOLDER = 1002;
    private static final int REQ_EXPORT_DIAG = 1003;

    private interface FloatFormatter {
        String format(float v);
    }

    private interface FloatSetter {
        void set(float v);
    }

    private interface BoolSetter {
        void set(boolean v);
    }

    private interface TextSanitizer {
        String sanitize(String text);
    }

    private static final class DocEntry {
        final Uri uri;
        final String relPath;

        DocEntry(Uri uri, String relPath) {
            this.uri = uri;
            this.relPath = relPath;
        }
    }

    private SettingsStore settings;
    private DeviceHardwareInfo hwInfo;

    private TextView statusBadge;
    private TextView statusDetail;
    private LinearLayout importProgressBox;
    private ProgressBar importProgressBar;
    private TextView importProgressText;
    private TextView driveCta;
    private TextView closeSessionBtn;
    private TextView importBtn;
    private TextView exportBtn;

    private final List<TextView> profileButtons = new ArrayList<>();
    private final List<TextView> steerButtons = new ArrayList<>();
    private TextView gearboxPill;
    private TextView autoClutchPill;
    private TextView clutchPedalPill;
    private TextView profileDetailText;

    private volatile boolean importing = false;

    private LinearLayout installBox;
    private TextView installTitle;
    private ProgressBar installBar;
    private TextView installDetail;
    private TextView installFile;
    private TextView installPrimaryBtn;
    private TextView installCancelBtn;

    private int dp(int v) {
        return (int) (v * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable roundedBg(String fillHex, String strokeHex, int radiusDp, int strokeDp) {
        GradientDrawable d = new GradientDrawable();
        d.setCornerRadius(dp(radiusDp));
        d.setColor(Color.parseColor(fillHex));
        if (strokeHex != null) {
            d.setStroke(dp(strokeDp), Color.parseColor(strokeHex));
        }
        return d;
    }

    private GradientDrawable roundedBg(String fillHex, String strokeHex, int radiusDp) {
        return roundedBg(fillHex, strokeHex, radiusDp, 1);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        setTheme(R.style.Theme_LfsAndroid);
        super.onCreate(savedInstanceState);
        CrashDiagnostics.install(this);
        try {
            LfsNative.nativeInstallCrashHandler(CrashDiagnostics.dir().getAbsolutePath());
        } catch (Throwable ignored) {}

        settings = new SettingsStore(this);
        hwInfo = DeviceProfileDetector.detect(this);
        settings.ensureAutoConfigured(hwInfo);

        File defaultDir = new File(getExternalFilesDir(null), "LFS");
        if (settings.getGameDir().isEmpty() || !isValidLfsDir(new File(settings.getGameDir()))) {
            if (isValidLfsDir(defaultDir) || settings.getGameDir().isEmpty()) {
                settings.setGameDir(defaultDir.getAbsolutePath());
            }
        }

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.parseColor("#0A0E14"));
        scroll.setFillViewport(true);

        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(dp(20), dp(14), dp(20), dp(14));

        // --- TOP LFS HEADER ---
        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        header.setPadding(0, 0, 0, dp(12));

        ImageView logoView = new ImageView(this);
        logoView.setImageResource(R.drawable.lfs_logo);
        logoView.setAdjustViewBounds(true);
        logoView.setScaleType(ImageView.ScaleType.FIT_CENTER);
        logoView.setContentDescription("Live for Speed");

        LinearLayout brandCol = new LinearLayout(this);
        brandCol.setOrientation(LinearLayout.VERTICAL);
        TextView wordmark = new TextView(this);
        wordmark.setText("LIVE FOR SPEED");
        wordmark.setTextSize(22f);
        wordmark.setTypeface(Typeface.DEFAULT_BOLD);
        wordmark.setLetterSpacing(0.08f);
        wordmark.setTextColor(Color.WHITE);

        TextView subBrand = new TextView(this);
        subBrand.setText("ANDROID ARM64  •  v" + BuildConfig.APP_VERSION + "  •  Original 100 Hz Physics");
        subBrand.setTextSize(11.5f);
        subBrand.setTextColor(Color.parseColor("#F59E0B"));
        brandCol.addView(wordmark);
        brandCol.addView(subBrand);

        TextView hwChip = new TextView(this);
        hwChip.setText(hwInfo.summaryLine);
        hwChip.setTextSize(11.5f);
        hwChip.setTextColor(Color.parseColor("#94A3B8"));
        hwChip.setBackground(roundedBg("#121A26", "#233044", 20));
        hwChip.setPadding(dp(12), dp(6), dp(12), dp(6));

        LinearLayout.LayoutParams logoLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, dp(36));
        logoLp.rightMargin = dp(12);
        header.addView(logoView, logoLp);
        header.addView(brandCol, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        header.addView(hwChip);
        page.addView(header);

        // --- TWO-COLUMN MODERN DASHBOARD ---
        LinearLayout columns = new LinearLayout(this);
        columns.setOrientation(LinearLayout.HORIZONTAL);
        columns.setBaselineAligned(false);

        // LEFT COLUMN
        LinearLayout leftCard = new LinearLayout(this);
        leftCard.setOrientation(LinearLayout.VERTICAL);
        leftCard.setBackground(roundedBg("#121923", "#223044", 16));
        leftCard.setPadding(dp(16), dp(14), dp(16), dp(14));

        statusBadge = new TextView(this);
        statusBadge.setTextSize(12f);
        statusBadge.setTypeface(Typeface.DEFAULT_BOLD);
        statusBadge.setPadding(dp(10), dp(4), dp(10), dp(4));

        statusDetail = new TextView(this);
        statusDetail.setTextSize(12.5f);
        statusDetail.setTextColor(Color.parseColor("#9BA8BC"));
        statusDetail.setPadding(0, dp(8), 0, dp(12));

        importProgressBox = new LinearLayout(this);
        importProgressBox.setOrientation(LinearLayout.VERTICAL);
        importProgressBox.setVisibility(View.GONE);
        importProgressBox.setBackground(roundedBg("#0E1520", "#2A3B54", 10));
        importProgressBox.setPadding(dp(12), dp(10), dp(12), dp(10));

        importProgressText = new TextView(this);
        importProgressText.setTextSize(12f);
        importProgressText.setTextColor(Color.parseColor("#E2E8F0"));
        importProgressText.setPadding(0, 0, 0, dp(6));
        importProgressBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        importProgressBar.setMax(100);
        importProgressBar.setIndeterminate(false);
        importProgressBox.addView(importProgressText);
        importProgressBox.addView(importProgressBar);

        installBox = new LinearLayout(this);
        installBox.setOrientation(LinearLayout.VERTICAL);
        installBox.setVisibility(View.GONE);
        installBox.setBackground(roundedBg("#0E1520", "#2A3B54", 10));
        installBox.setPadding(dp(12), dp(10), dp(12), dp(10));

        installTitle = new TextView(this);
        installTitle.setTextSize(13f);
        installTitle.setTypeface(Typeface.DEFAULT_BOLD);
        installTitle.setTextColor(Color.parseColor("#E2E8F0"));
        installTitle.setPadding(0, 0, 0, dp(6));

        installBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        installBar.setMax(1000);
        installBar.setIndeterminate(false);

        installDetail = new TextView(this);
        installDetail.setTextSize(12f);
        installDetail.setTextColor(Color.parseColor("#9BA8BC"));
        installDetail.setPadding(0, dp(6), 0, 0);

        installFile = new TextView(this);
        installFile.setTextSize(10.5f);
        installFile.setTextColor(Color.parseColor("#64748B"));
        installFile.setMaxLines(1);
        installFile.setEllipsize(TextUtils.TruncateAt.MIDDLE);

        installPrimaryBtn = makeChip("", "#1A2434", "#2E3F58", this::onInstallPrimaryClicked);
        installCancelBtn = makeChip(getString(R.string.inst_cancel), "#2A1616", "#6B2B2B", this::onInstallCancelClicked);
        LinearLayout installBtnRow = new LinearLayout(this);
        installBtnRow.setOrientation(LinearLayout.HORIZONTAL);
        installBtnRow.setPadding(0, dp(10), 0, 0);
        LinearLayout.LayoutParams ipLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        ipLp.rightMargin = dp(8);
        installBtnRow.addView(installPrimaryBtn, ipLp);
        installBtnRow.addView(installCancelBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        installBox.addView(installTitle);
        installBox.addView(installBar);
        installBox.addView(installDetail);
        installBox.addView(installFile);
        installBox.addView(installBtnRow);

        driveCta = new TextView(this);
        driveCta.setText("DRIVE");
        driveCta.setTextSize(17f);
        driveCta.setTypeface(Typeface.DEFAULT_BOLD);
        driveCta.setLetterSpacing(0.08f);
        driveCta.setGravity(Gravity.CENTER);
        driveCta.setTextColor(Color.parseColor("#0A0E14"));
        driveCta.setBackground(roundedBg("#22C55E", "#4ADE80", 12));
        driveCta.setPadding(dp(16), dp(14), dp(16), dp(14));
        driveCta.setOnClickListener(v -> onPrimaryCtaClicked());

        closeSessionBtn = makeChip(getString(R.string.btn_close_session), "#2A1616", "#6B2B2B", () -> {
            GameSessionService.requestClose(this);
            new Thread(() -> {
                try {
                    LfsNative.nativeStop();
                } catch (Throwable ignored) {}
                runOnUiThread(this::refreshUi);
            }).start();
        });
        closeSessionBtn.setVisibility(View.GONE);

        LinearLayout utilRow = new LinearLayout(this);
        utilRow.setOrientation(LinearLayout.HORIZONTAL);
        utilRow.setPadding(0, dp(10), 0, 0);
        importBtn = makeChip(getString(R.string.btn_import_files), "#1A2434", "#2E3F58", () -> {
            if (!importing && !InstallManager.getState().isActive()) launchFolderPicker();
        });
        exportBtn = makeChip("Export Logs", "#162A27", "#27534B", this::launchExportDiagnostics);
        LinearLayout.LayoutParams impLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        impLp.rightMargin = dp(8);
        utilRow.addView(importBtn, impLp);
        utilRow.addView(exportBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        TextView legalText = new TextView(this);
        legalText.setText(BuildConfig.ENABLE_AUTO_INSTALLER
                ? "Requires Live for Speed 0.7G PC files (LFS.exe + data/): download the official installer in the app or import an existing folder. No game assets are bundled."
                : "Requires your legally obtained Live for Speed 0.7G PC folder (LFS.exe + data/). Use Import LFS Folder. No game assets are bundled.");
        legalText.setTextSize(10.5f);
        legalText.setTextColor(Color.parseColor("#64748B"));
        legalText.setPadding(0, dp(10), 0, 0);

        leftCard.addView(statusBadge, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        leftCard.addView(statusDetail);
        LinearLayout.LayoutParams boxLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        boxLp.bottomMargin = dp(10);
        leftCard.addView(installBox, boxLp);
        LinearLayout.LayoutParams impBoxLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        impBoxLp.bottomMargin = dp(10);
        leftCard.addView(importProgressBox, impBoxLp);
        leftCard.addView(driveCta, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams closeLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        closeLp.topMargin = dp(8);
        leftCard.addView(closeSessionBtn, closeLp);
        leftCard.addView(utilRow);
        leftCard.addView(legalText);

        // RIGHT COLUMN
        LinearLayout rightCard = new LinearLayout(this);
        rightCard.setOrientation(LinearLayout.VERTICAL);
        rightCard.setBackground(roundedBg("#121923", "#223044", 16));
        rightCard.setPadding(dp(16), dp(14), dp(16), dp(14));

        rightCard.addView(makeSectionLabel("GRAPHICS PROFILE"));
        LinearLayout profRow = new LinearLayout(this);
        profRow.setOrientation(LinearLayout.HORIZONTAL);
        profRow.setPadding(0, dp(6), 0, dp(4));
        profileButtons.clear();
        GraphicsProfile[] profiles = GraphicsProfile.values();
        for (int i = 0; i < profiles.length; i++) {
            final GraphicsProfile p = profiles[i];
            boolean isRec = (p == hwInfo.recommendedProfile);
            TextView btn = makeChip(isRec ? (p.title + " ★") : p.title, "#192230", "#29384D", () -> {
                settings.setGraphicsProfile(p);
                refreshUi();
            });
            profileButtons.add(btn);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i < profiles.length - 1) lp.rightMargin = dp(6);
            profRow.addView(btn, lp);
        }
        profileDetailText = new TextView(this);
        profileDetailText.setTextSize(11.5f);
        profileDetailText.setTextColor(Color.parseColor("#94A3B8"));
        profileDetailText.setPadding(0, dp(2), 0, dp(10));
        rightCard.addView(profRow);
        rightCard.addView(profileDetailText);

        rightCard.addView(makeSectionLabel("STEERING"));
        LinearLayout steerRow = new LinearLayout(this);
        steerRow.setOrientation(LinearLayout.HORIZONTAL);
        steerRow.setPadding(0, dp(6), 0, dp(10));
        steerButtons.clear();
        SteeringMode[] sModes = SteeringMode.values();
        for (int i = 0; i < sModes.length; i++) {
            final SteeringMode m = sModes[i];
            TextView btn = makeChip(m.shortLabel, "#192230", "#29384D", () -> {
                settings.setSteeringMode(m);
                refreshUi();
            });
            steerButtons.add(btn);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i < sModes.length - 1) lp.rightMargin = dp(6);
            steerRow.addView(btn, lp);
        }
        rightCard.addView(steerRow);

        rightCard.addView(makeSectionLabel("TRANSMISSION & ASSISTS"));
        LinearLayout transRow = new LinearLayout(this);
        transRow.setOrientation(LinearLayout.HORIZONTAL);
        transRow.setPadding(0, dp(6), 0, dp(10));
        gearboxPill = makeChip("", "#192230", "#29384D", () -> {
            settings.setGearboxMode(settings.getGearboxMode() == GearboxMode.AUTO
                    ? GearboxMode.MANUAL : GearboxMode.AUTO);
            refreshUi();
        });
        autoClutchPill = makeChip("", "#192230", "#29384D", () -> {
            settings.setAutoClutch(!settings.isAutoClutch());
            refreshUi();
        });
        clutchPedalPill = makeChip("", "#192230", "#29384D", () -> {
            settings.setShowClutch(!settings.isShowClutch());
            refreshUi();
        });
        LinearLayout.LayoutParams gLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.25f);
        gLp.rightMargin = dp(6);
        LinearLayout.LayoutParams acLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.0f);
        acLp.rightMargin = dp(6);
        transRow.addView(gearboxPill, gLp);
        transRow.addView(autoClutchPill, acLp);
        transRow.addView(clutchPedalPill, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.9f));
        rightCard.addView(transRow);

        TextView customizeBtn = makeChip("Customize Sensitivity & Control Layout", "#182334", "#334A6B",
                this::showControlCustomizationDialog);
        rightCard.addView(customizeBtn);

        LinearLayout.LayoutParams leftLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.95f);
        leftLp.rightMargin = dp(12);
        columns.addView(leftCard, leftLp);
        columns.addView(rightCard, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.15f));
        page.addView(columns);

        scroll.addView(page);
        setContentView(scroll);
        refreshUi();
    }

    private void launchFolderPicker() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        startActivityForResult(i, REQ_PICK_FOLDER);
    }

    private void launchExportDiagnostics() {
        String stamp = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
        Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("application/zip");
        i.putExtra(Intent.EXTRA_TITLE, "lfs_android_diag_" + stamp + ".zip");
        startActivityForResult(i, REQ_EXPORT_DIAG);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        if (requestCode == REQ_PICK_FOLDER) {
            importLfsFolder(uri);
        } else if (requestCode == REQ_EXPORT_DIAG) {
            writeDiagnosticsZip(uri);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_NOTIF_PERM) {
            InstallManager.start(this);
        }
    }

    @Override
    protected void onStart() {
        super.onStart();
        InstallManager.addListener(this);
    }

    @Override
    protected void onStop() {
        InstallManager.removeListener(this);
        super.onStop();
    }

    @Override
    protected void onResume() {
        super.onResume();
        InstallManager.refreshFromDisk(this);
        renderInstall(InstallManager.getState());
        refreshUi();
    }

    @Override
    public void onInstallStateChanged(InstallState state) {
        renderInstall(state);
    }

    private static String fmtDuration(long sec) {
        if (sec < 0) return "--:--";
        long h = sec / 3600;
        long m = (sec % 3600) / 60;
        long s = sec % 60;
        if (h > 0) return String.format(Locale.US, "%d:%02d:%02d", h, m, s);
        return String.format(Locale.US, "%d:%02d", m, s);
    }

    private void renderInstall(InstallState st) {
        boolean show = st.stage != InstallStage.IDLE && st.stage != InstallStage.READY;
        installBox.setVisibility(show ? View.VISIBLE : View.GONE);
        installDetail.setTextColor(Color.parseColor("#9BA8BC"));
        installFile.setText("");
        installPrimaryBtn.setVisibility(View.GONE);
        installCancelBtn.setVisibility(View.VISIBLE);

        switch (st.stage) {
            case PREPARING:
                installTitle.setText(getString(R.string.inst_preparing));
                installBar.setIndeterminate(true);
                installDetail.setText("");
                break;
            case DOWNLOADING: {
                installTitle.setText(getString(R.string.inst_downloading));
                if (st.total > 0) setDeterminate(installBar, (double) st.done / st.total);
                else installBar.setIndeterminate(true);
                String sizes = getString(R.string.inst_progress_download,
                        Formatter.formatFileSize(this, st.done),
                        Formatter.formatFileSize(this, st.total),
                        st.getPercent());
                String speed = "";
                if (st.bytesPerSec > 0) {
                    speed = "\n" + (st.etaSeconds >= 0
                            ? getString(R.string.inst_speed_eta, Formatter.formatFileSize(this, st.bytesPerSec), fmtDuration(st.etaSeconds))
                            : getString(R.string.inst_speed_only, Formatter.formatFileSize(this, st.bytesPerSec)));
                } else if (!st.note.isEmpty()) {
                    speed = "\n" + getString(R.string.inst_retrying, st.note);
                }
                installDetail.setText(sizes + speed);
                installPrimaryBtn.setVisibility(View.VISIBLE);
                installPrimaryBtn.setText(getString(R.string.inst_pause));
                break;
            }
            case EXTRACTING:
                installTitle.setText(getString(R.string.inst_extracting));
                setDeterminate(installBar, st.total > 0 ? (double) st.done / st.total : 0.0);
                installDetail.setText(getString(R.string.inst_progress_extract, st.getPercent(), st.filesDone, st.filesTotal));
                installFile.setText(st.currentFile);
                installPrimaryBtn.setVisibility(View.VISIBLE);
                installPrimaryBtn.setText(getString(R.string.inst_pause));
                break;
            case VERIFYING:
                installTitle.setText(getString(R.string.inst_verifying));
                installBar.setIndeterminate(true);
                installDetail.setText("");
                installCancelBtn.setVisibility(View.GONE);
                break;
            case PAUSED:
                installTitle.setText(getString(st.pausedDuring == InstallStage.EXTRACTING
                        ? R.string.inst_paused_extract : R.string.inst_paused_download));
                setDeterminate(installBar, st.total > 0 ? (double) st.done / st.total : 0.0);
                installDetail.setText(st.pausedDuring == InstallStage.DOWNLOADING
                        ? getString(R.string.inst_progress_download,
                        Formatter.formatFileSize(this, st.done),
                        Formatter.formatFileSize(this, st.total),
                        st.getPercent())
                        : "");
                installPrimaryBtn.setVisibility(View.VISIBLE);
                installPrimaryBtn.setText(getString(R.string.inst_resume));
                break;
            case ERROR: {
                installTitle.setText(getString(R.string.inst_failed));
                installBar.setIndeterminate(false);
                installBar.setProgress(0);
                installDetail.setTextColor(Color.parseColor("#F87171"));
                String msg;
                if (st.error == InstallError.NO_SPACE) {
                    msg = getString(R.string.inst_err_space,
                            Formatter.formatFileSize(this, st.needBytes),
                            Formatter.formatFileSize(this, st.freeBytes));
                } else if (st.error == InstallError.NETWORK) {
                    msg = getString(R.string.inst_err_network, st.errorDetail);
                } else if (st.error == InstallError.EXTRACT) {
                    msg = getString(R.string.inst_err_extract, st.errorDetail);
                } else if (st.error == InstallError.VERIFY) {
                    msg = getString(R.string.inst_err_verify, st.errorDetail);
                } else if (st.error == InstallError.STORAGE) {
                    msg = getString(R.string.inst_err_storage, st.errorDetail);
                } else {
                    msg = getString(R.string.inst_err_other, st.errorDetail);
                }
                installDetail.setText(msg);
                installPrimaryBtn.setVisibility(View.VISIBLE);
                installPrimaryBtn.setText(getString(R.string.inst_retry));
                installCancelBtn.setText(getString(R.string.inst_dismiss));
                break;
            }
            case READY: {
                String note = st.note;
                InstallManager.dismissError();
                Toast.makeText(this, getString(R.string.inst_ready), Toast.LENGTH_LONG).show();
                if (!note.isEmpty()) {
                    Toast.makeText(this, getString(R.string.inst_backup_note, note), Toast.LENGTH_LONG).show();
                }
                break;
            }
            case IDLE:
            default:
                break;
        }
        if (st.stage != InstallStage.ERROR) {
            installCancelBtn.setText(getString(R.string.inst_cancel));
        }
        if (driveCta != null) refreshUi();
    }

    private static void setDeterminate(ProgressBar bar, double frac) {
        bar.setIndeterminate(false);
        int p = (int) Math.max(0, Math.min(1000, Math.round(frac * 1000.0)));
        bar.setProgress(p);
    }

    private void onInstallPrimaryClicked() {
        InstallState st = InstallManager.getState();
        if (st.stage == InstallStage.DOWNLOADING || st.stage == InstallStage.EXTRACTING) {
            InstallManager.pause();
        } else if (st.stage == InstallStage.PAUSED || st.stage == InstallStage.ERROR) {
            startInstall();
        }
    }

    private void onInstallCancelClicked() {
        InstallState st = InstallManager.getState();
        if (st.stage == InstallStage.ERROR) {
            InstallManager.dismissError();
            InstallManager.refreshFromDisk(this);
            return;
        }
        new AlertDialog.Builder(this)
                .setMessage(R.string.inst_cancel)
                .setPositiveButton(android.R.string.ok, (d, w) -> InstallManager.cancel(this))
                .setNegativeButton(android.R.string.cancel, null)
                .show();
    }

    private void startInstall() {
        if (Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, REQ_NOTIF_PERM);
        } else {
            InstallManager.start(this);
        }
    }

    private void confirmAndDownload() {
        new AlertDialog.Builder(this)
                .setTitle(R.string.btn_download_lfs)
                .setMessage(getString(R.string.inst_legal) + "\n\n" + getString(R.string.inst_mobile_data_hint))
                .setPositiveButton(R.string.btn_download_lfs, (d, w) -> startInstall())
                .setNegativeButton(android.R.string.cancel, null)
                .show();
    }

    private TextView makeSectionLabel(String title) {
        TextView tv = new TextView(this);
        tv.setText(title);
        tv.setTextSize(11f);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setLetterSpacing(0.08f);
        tv.setTextColor(Color.parseColor("#64748B"));
        return tv;
    }

    private TextView makeChip(String label, String bgHex, String strokeHex, Runnable onClick) {
        TextView tv = new TextView(this);
        tv.setText(label);
        tv.setTextSize(12.5f);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setGravity(Gravity.CENTER);
        tv.setTextColor(Color.parseColor("#E2E8F0"));
        tv.setBackground(roundedBg(bgHex, strokeHex, 10));
        tv.setPadding(dp(8), dp(10), dp(8), dp(10));
        tv.setOnClickListener(v -> onClick.run());
        return tv;
    }

    private void onPrimaryCtaClicked() {
        if (importing) return;
        File dir = new File(settings.getGameDir());
        if (!isValidLfsDir(dir)) {
            if (!BuildConfig.ENABLE_AUTO_INSTALLER) {
                launchFolderPicker();
                return;
            }
            InstallState st = InstallManager.getState();
            if (st.isActive()) return;
            if (st.stage == InstallStage.PAUSED || st.stage == InstallStage.ERROR) {
                startInstall();
            } else {
                confirmAndDownload();
            }
            return;
        }
        Intent launch = new Intent(this, GameActivity.class);
        if (LfsNative.nativeIsRunning()) {
            launch.addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        }
        startActivity(launch);
    }

    private static boolean isValidLfsDir(File dir) {
        return new File(dir, "LFS.exe").isFile() && new File(dir, "data/shaders").isDirectory();
    }

    private static String readSavedDriverSummary(File dir) {
        File cfg = new File(dir, "cfg.txt");
        if (!cfg.isFile()) return "Clean install • First-run wizard ready";
        String driver = "";
        String car = "";
        try (BufferedReader br = new BufferedReader(new FileReader(cfg))) {
            String line;
            while ((line = br.readLine()) != null) {
                if (line.startsWith("Ply Name ")) {
                    driver = line.substring("Ply Name ".length()).trim();
                } else if (line.startsWith("Selected Car ")) {
                    car = line.substring("Selected Car ".length()).trim();
                }
            }
        } catch (Throwable ignored) {}
        StringBuilder sb = new StringBuilder();
        if (!driver.isEmpty()) sb.append("Driver: ").append(driver);
        if (!car.isEmpty()) {
            if (sb.length() > 0) sb.append("  •  ");
            sb.append("Car: ").append(car);
        }
        return sb.length() > 0 ? sb.toString() : "Configured & ready to drive";
    }

    private void refreshUi() {
        File dir = new File(settings.getGameDir());
        boolean ready = isValidLfsDir(dir);
        boolean sessionRunning = false;
        try {
            sessionRunning = LfsNative.nativeIsRunning();
        } catch (Throwable ignored) {}

        if (ready && sessionRunning) {
            statusBadge.setText(getString(R.string.status_paused_bg));
            statusBadge.setTextColor(Color.parseColor("#38BDF8"));
            statusBadge.setBackground(roundedBg("#0C2233", "#38BDF8", 20));
            statusDetail.setText(readSavedDriverSummary(dir) + "\nSimulation suspended in memory • Instant resume ready");
            driveCta.setText(getString(R.string.btn_resume_race));
            driveCta.setBackground(roundedBg("#0EA5E9", "#38BDF8", 12));
            driveCta.setTextColor(Color.parseColor("#04131E"));
            closeSessionBtn.setVisibility(View.VISIBLE);
        } else if (ready) {
            statusBadge.setText("●  READY TO RACE");
            statusBadge.setTextColor(Color.parseColor("#4ADE80"));
            statusBadge.setBackground(roundedBg("#0F291A", "#22C55E", 20));
            statusDetail.setText(readSavedDriverSummary(dir) + "\nAuto-configured virtual wheel • Zero calibration needed");
            driveCta.setText("DRIVE NOW");
            driveCta.setBackground(roundedBg("#22C55E", "#4ADE80", 12));
            driveCta.setTextColor(Color.parseColor("#06130B"));
            closeSessionBtn.setVisibility(View.GONE);
        } else {
            statusBadge.setText("●  LFS FILES REQUIRED");
            statusBadge.setTextColor(Color.parseColor("#FBBF24"));
            statusBadge.setBackground(roundedBg("#2B1F0B", "#F59E0B", 20));
            if (BuildConfig.ENABLE_AUTO_INSTALLER) {
                statusDetail.setText("Download the official LFS installer or import your Live for Speed 0.7G folder (LFS.exe + data/).\nInstalled files persist across APK updates.");
                driveCta.setText(getString(R.string.btn_download_lfs));
            } else {
                statusDetail.setText("Import your legally obtained Live for Speed 0.7G folder (LFS.exe + data/).\nInstalled files persist across APK updates.");
                driveCta.setText(getString(R.string.btn_import_lfs));
            }
            driveCta.setBackground(roundedBg("#F59E0B", "#FBBF24", 12));
            driveCta.setTextColor(Color.parseColor("#140D02"));
            closeSessionBtn.setVisibility(View.GONE);
        }

        importBtn.setText(getString(ready ? R.string.btn_import_files : R.string.btn_import_lfs));
        boolean busy = importing || InstallManager.getState().isActive();
        driveCta.setAlpha((busy && !ready) ? 0.5f : 1.0f);
        importBtn.setAlpha(busy ? 0.5f : 1.0f);

        GraphicsProfile activeProf = settings.getGraphicsProfile();
        GraphicsProfile[] profiles = GraphicsProfile.values();
        for (int i = 0; i < profiles.length; i++) {
            boolean active = (profiles[i] == activeProf);
            profileButtons.get(i).setBackground(active
                    ? roundedBg("#2A2210", "#F59E0B", 10, 2)
                    : roundedBg("#192230", "#29384D", 10, 1));
            profileButtons.get(i).setTextColor(Color.parseColor(active ? "#FBBF24" : "#CBD5E1"));
        }
        String recTag = (activeProf == hwInfo.recommendedProfile) ? " (Recommended for this device)" : "";
        profileDetailText.setText(activeProf.subtitle + recTag);

        SteeringMode activeSteer = settings.getSteeringMode();
        SteeringMode[] sModes = SteeringMode.values();
        for (int i = 0; i < sModes.length; i++) {
            boolean active = (sModes[i] == activeSteer);
            steerButtons.get(i).setBackground(active
                    ? roundedBg("#12263A", "#38BDF8", 10, 2)
                    : roundedBg("#192230", "#29384D", 10, 1));
            steerButtons.get(i).setTextColor(Color.parseColor(active ? "#7DD3FC" : "#CBD5E1"));
        }

        boolean isAuto = settings.getGearboxMode() == GearboxMode.AUTO;
        gearboxPill.setText(isAuto ? "Gear: Auto" : "Gear: Manual");
        gearboxPill.setBackground(roundedBg(isAuto ? "#12263A" : "#2A2210", isAuto ? "#38BDF8" : "#F59E0B", 10));
        gearboxPill.setTextColor(Color.WHITE);

        boolean ac = settings.isAutoClutch();
        autoClutchPill.setText(ac ? "Auto Clutch: ON" : "Auto Clutch: OFF");
        autoClutchPill.setBackground(roundedBg(ac ? "#0F291A" : "#192230", ac ? "#22C55E" : "#29384D", 10));
        autoClutchPill.setTextColor(Color.parseColor(ac ? "#86EFAC" : "#94A3B8"));

        boolean sc = settings.isShowClutch();
        clutchPedalPill.setText(sc ? "Pedal: ON" : "Pedal: OFF");
        clutchPedalPill.setBackground(roundedBg(sc ? "#12263A" : "#192230", sc ? "#38BDF8" : "#29384D", 10));
        clutchPedalPill.setTextColor(Color.parseColor(sc ? "#7DD3FC" : "#94A3B8"));
    }

    private void showControlCustomizationDialog() {
        ScrollView scroll = new ScrollView(this);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(20), dp(14), dp(20), dp(8));

        addCustomSlider(box, "Steering Sensitivity", 0.5f, 2.0f, settings.getSteerSensitivity(),
                v -> ((int) (v * 100f)) + "%", settings::setSteerSensitivity);
        addCustomSlider(box, "Steering Linearity (Gamma)", 0.8f, 2.2f, settings.getSteerGamma(),
                v -> String.format(Locale.US, "%.2f", v), settings::setSteerGamma);
        addCustomSlider(box, "Tilt Deadzone", 0.0f, 0.15f, settings.getTiltDeadzone(),
                v -> ((int) (v * 100f)) + "%", settings::setTiltDeadzone);
        addCustomSlider(box, "Button / Pedal Size", 0.8f, 1.3f, settings.getControlScale(),
                v -> ((int) (v * 100f)) + "%", settings::setControlScale);
        addCustomSlider(box, "HUD Opacity", 0.4f, 1.0f, settings.getControlOpacity(),
                v -> ((int) (v * 100f)) + "%", settings::setControlOpacity);

        final TextView layoutBtn = new TextView(this);
        layoutBtn.setText("Layout: " + settings.getControlLayout().label + "  (tap to change)");
        layoutBtn.setTextSize(13.5f);
        layoutBtn.setPadding(dp(12), dp(12), dp(12), dp(12));
        layoutBtn.setBackground(roundedBg("#1E293B", "#38BDF8", 8));
        layoutBtn.setTextColor(Color.WHITE);
        layoutBtn.setOnClickListener(v -> {
            ControlLayout[] vals = ControlLayout.values();
            ControlLayout next = vals[(settings.getControlLayout().ordinal() + 1) % vals.length];
            settings.setControlLayout(next);
            layoutBtn.setText("Layout: " + next.label + "  (tap to change)");
        });
        LinearLayout.LayoutParams lLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lLp.topMargin = dp(12);
        lLp.bottomMargin = dp(8);
        box.addView(layoutBtn, lLp);

        addCheck(box, "Auto-switch Menu / Driving controls", settings.isAutoSwitchHud(), settings::setAutoSwitchHud);
        addCheck(box, "Invert Tilt Steering", settings.isTiltInvert(), settings::setTiltInvert);
        addCheck(box, "Show FPS Counter", settings.isShowFps(), settings::setShowFps);
        addCheck(box, getString(R.string.pref_keep_in_bg), settings.isKeepInBackground(), settings::setKeepInBackground);
        addCheck(box, getString(R.string.pref_stop_low_mem), settings.isStopOnLowMemory(), settings::setStopOnLowMemory);

        scroll.addView(box);
        new AlertDialog.Builder(this)
                .setTitle("Controls & HUD Layout")
                .setView(scroll)
                .setPositiveButton("Save", null)
                .show();
    }

    private void addCustomSlider(
            LinearLayout box,
            String label,
            float min,
            float max,
            float current,
            FloatFormatter fmt,
            FloatSetter setter
    ) {
        TextView tv = new TextView(this);
        tv.setText(label + ": " + fmt.format(current));
        tv.setTextSize(13.5f);
        tv.setPadding(0, dp(8), 0, dp(2));

        SeekBar sb = new SeekBar(this);
        sb.setMax(100);
        int initP = (int) (((current - min) / (max - min)) * 100f);
        sb.setProgress(Math.max(0, Math.min(100, initP)));
        sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar s, int p, boolean fromUser) {
                float v = min + (max - min) * (p / 100f);
                tv.setText(label + ": " + fmt.format(v));
                setter.set(v);
            }
            @Override
            public void onStartTrackingTouch(SeekBar s) {}
            @Override
            public void onStopTrackingTouch(SeekBar s) {}
        });
        box.addView(tv);
        box.addView(sb);
    }

    private void addCheck(LinearLayout box, String label, boolean init, BoolSetter setter) {
        CheckBox cb = new CheckBox(this);
        cb.setText(label);
        cb.setChecked(init);
        cb.setOnCheckedChangeListener((btn, checked) -> setter.set(checked));
        box.addView(cb);
    }

    private String buildDeviceInfo() {
        File dir = new File(settings.getGameDir());
        File shaderCacheDir = new File(getCacheDir(), "shaders");
        File[] cacheFiles = shaderCacheDir.listFiles();
        int cacheCount = cacheFiles != null ? cacheFiles.length : 0;
        long cacheTotalKb = 0L;
        if (cacheFiles != null) {
            for (File f : cacheFiles) cacheTotalKb += f.length();
            cacheTotalKb /= 1024L;
        }
        StringBuilder abis = new StringBuilder();
        for (int i = 0; i < Build.SUPPORTED_ABIS.length; i++) {
            if (i > 0) abis.append(", ");
            abis.append(Build.SUPPORTED_ABIS[i]);
        }
        ResolutionPreset res = settings.getResolution();
        return "=== LFS-Android Diagnostics (v" + BuildConfig.APP_VERSION + ", code=" + BuildConfig.VERSION_CODE + ") ===\n"
                + "Timestamp: " + new Date() + "\n"
                + "Device: " + Build.MANUFACTURER + " " + Build.MODEL + " (" + Build.DEVICE + ")\n"
                + "SoC / Hardware: " + hwInfo.socName + " / " + Build.BOARD + " / " + Build.HARDWARE + "\n"
                + "GPU: " + (hwInfo.gpuRenderer.isEmpty() ? "unknown" : hwInfo.gpuRenderer)
                + " (tier=" + hwInfo.gpuTier + ", maxTex=" + hwInfo.maxTextureSize + ")\n"
                + "CPU: " + hwInfo.cpuCores + " cores, max=" + hwInfo.maxCoreMhz + " MHz | RAM=" + hwInfo.totalRamMb + " MB\n"
                + "Android: " + Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + ")\n"
                + "Supported ABIs: " + abis + "\n"
                + "Profile: " + settings.getGraphicsProfile().title + " (rec=" + hwInfo.recommendedProfile.title + ") -> "
                + res.width + "x" + res.height + "\n"
                + "Steering: " + settings.getSteeringMode().label
                + " (sens=" + settings.getSteerSensitivity() + ", gamma=" + settings.getSteerGamma()
                + ", dz=" + settings.getTiltDeadzone() + ", layout=" + settings.getControlLayout().name() + ")\n"
                + "Gearbox: " + settings.getGearboxMode().label + " | AutoClutch=" + settings.isAutoClutch()
                + " | ShowClutch=" + settings.isShowClutch() + " | AutoHUD=" + settings.isAutoSwitchHud()
                + " | KeepBg=" + settings.isKeepInBackground() + "\n"
                + "Game dir: " + settings.getGameDir() + "\n"
                + "LFS.exe exists: " + new File(dir, "LFS.exe").isFile()
                + " (size=" + new File(dir, "LFS.exe").length() + ")\n"
                + "data/shaders exists: " + new File(dir, "data/shaders").isDirectory() + "\n"
                + "Shader binary cache: " + cacheCount + " files, " + cacheTotalKb + " KB\n"
                + "Crash diagnostics: " + CrashDiagnostics.summary() + "\n";
    }

    private void writeDiagnosticsZip(Uri outUri) {
        new Thread(() -> {
            try {
                File gameDir = new File(settings.getGameDir());
                OutputStream os = getContentResolver().openOutputStream(outUri);
                if (os == null) throw new Exception("Cannot open output stream");
                try (ZipOutputStream zos = new ZipOutputStream(os)) {
                    addZipText(zos, "PRIVACY_NOTE.txt",
                            "Automatic redaction was applied to cfg.txt, deb.log, runtime logs, crash reports, and logcat\n"
                                    + "(passwords, player/account names, emails, and non-loopback IPs were replaced with <REDACTED>).\n"
                                    + "Please review this archive before sharing it publicly.\n");
                    addZipText(zos, "device_info.txt", DiagnosticsSanitizer.sanitizeDeviceInfo(buildDeviceInfo()));
                    addSanitizedFile(zos, "lfs_runtime.log", new File(getCacheDir(), "lfs_runtime.log"),
                            DiagnosticsSanitizer::sanitizeLogText);
                    addSanitizedFile(zos, "lfs_runtime_prev.log", new File(getCacheDir(), "lfs_runtime_prev.log"),
                            DiagnosticsSanitizer::sanitizeLogText);
                    addSanitizedFile(zos, "deb.log", new File(gameDir, "deb.log"),
                            DiagnosticsSanitizer::sanitizeLogText);
                    addSanitizedFile(zos, "cfg.txt", new File(gameDir, "cfg.txt"),
                            DiagnosticsSanitizer::sanitizeCfgTxt);
                    addRawFile(zos, "LFS_Android_Touch_Wheel.con",
                            new File(gameDir, "data/misc/LFS_Android_Touch_Wheel.con"));

                    for (File f : CrashDiagnostics.filesForExport()) {
                        addSanitizedFile(zos, "crash_diagnostics/" + f.getName(), f,
                                DiagnosticsSanitizer::sanitizeLogText);
                    }

                    int pid = android.os.Process.myPid();
                    String logcatOut;
                    try {
                        Process proc = new ProcessBuilder("logcat", "-d", "--pid=" + pid).start();
                        logcatOut = readStreamUtf8(proc.getInputStream());
                    } catch (Exception e) {
                        logcatOut = "logcat unavailable: " + e.getMessage();
                    }
                    addZipText(zos, "logcat_lfs.txt", DiagnosticsSanitizer.sanitizeLogText(logcatOut));
                }
                runOnUiThread(() ->
                        Toast.makeText(this, "Diagnostics archive saved!", Toast.LENGTH_LONG).show());
            } catch (Exception e) {
                runOnUiThread(() ->
                        Toast.makeText(this, "Export failed: " + e.getMessage(), Toast.LENGTH_LONG).show());
            }
        }).start();
    }

    private static void addZipText(ZipOutputStream zos, String name, String content) throws Exception {
        zos.putNextEntry(new ZipEntry(name));
        zos.write(content.getBytes(StandardCharsets.UTF_8));
        zos.closeEntry();
    }

    private static void addSanitizedFile(ZipOutputStream zos, String name, File f, TextSanitizer san) throws Exception {
        if (!f.isFile() || !f.canRead()) return;
        try (FileInputStream fis = new FileInputStream(f)) {
            String raw = readStreamUtf8(fis);
            addZipText(zos, name, san.sanitize(raw));
        }
    }

    private static void addRawFile(ZipOutputStream zos, String name, File f) throws Exception {
        if (!f.isFile() || !f.canRead()) return;
        zos.putNextEntry(new ZipEntry(name));
        byte[] buf = new byte[32768];
        try (FileInputStream fis = new FileInputStream(f)) {
            int n;
            while ((n = fis.read(buf)) > 0) zos.write(buf, 0, n);
        }
        zos.closeEntry();
    }

    private static String readStreamUtf8(InputStream ins) throws Exception {
        StringBuilder sb = new StringBuilder();
        try (BufferedReader br = new BufferedReader(new InputStreamReader(ins, StandardCharsets.UTF_8))) {
            char[] buf = new char[8192];
            int n;
            while ((n = br.read(buf)) > 0) sb.append(buf, 0, n);
        }
        return sb.toString();
    }

    private void importLfsFolder(Uri treeUri) {
        final String rootDocId;
        try {
            rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
        } catch (Exception e) {
            Toast.makeText(this, "Invalid folder selected", Toast.LENGTH_SHORT).show();
            return;
        }
        final File dstRoot = new File(getExternalFilesDir(null), "LFS");
        dstRoot.mkdirs();
        importing = true;
        importProgressBox.setVisibility(View.VISIBLE);
        importProgressBar.setIndeterminate(true);
        importProgressText.setText("Scanning Live for Speed folder...");
        driveCta.setAlpha(0.5f);

        new Thread(() -> {
            List<DocEntry> files = new ArrayList<>();
            scanDocumentTree(treeUri, rootDocId, "", files);
            final int total = Math.max(1, files.size());

            runOnUiThread(() -> {
                importProgressBar.setIndeterminate(false);
                importProgressBar.setMax(total);
                importProgressBar.setProgress(0);
                importProgressText.setText("Importing 0 / " + total + " files...");
            });

            String dstCanonical;
            try {
                dstCanonical = dstRoot.getCanonicalPath() + File.separator;
            } catch (Exception e) {
                dstCanonical = dstRoot.getAbsolutePath() + File.separator;
            }

            int copied = 0;
            long totalBytes = 0L;
            byte[] buf = new byte[65536];
            for (DocEntry entry : files) {
                File outFile = new File(dstRoot, entry.relPath);
                try {
                    if (!outFile.getCanonicalPath().startsWith(dstCanonical)) {
                        continue;
                    }
                    File parent = outFile.getParentFile();
                    if (parent != null) parent.mkdirs();
                    try (InputStream ins = getContentResolver().openInputStream(entry.uri);
                         FileOutputStream outs = new FileOutputStream(outFile)) {
                        if (ins != null) {
                            int n;
                            while ((n = ins.read(buf)) > 0) {
                                outs.write(buf, 0, n);
                                totalBytes += n;
                            }
                        }
                    }
                } catch (Throwable ignored) {}
                copied++;
                if (copied % 15 == 0 || copied == total) {
                    final int c = copied;
                    final double mb = totalBytes / (1024.0 * 1024.0);
                    runOnUiThread(() -> {
                        importProgressBar.setProgress(c);
                        importProgressText.setText(String.format(Locale.US,
                                "Importing %d / %d files (%.1f MB)...", c, total, mb));
                    });
                }
            }

            settings.setGameDir(dstRoot.getAbsolutePath());
            importing = false;
            final int finalCopied = copied;
            runOnUiThread(() -> {
                importProgressBox.setVisibility(View.GONE);
                Toast.makeText(this, "Imported " + finalCopied + " LFS files!", Toast.LENGTH_SHORT).show();
                refreshUi();
            });
        }).start();
    }

    private void scanDocumentTree(Uri treeUri, String parentDocId, String relPrefix, List<DocEntry> out) {
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, parentDocId);
        String[] projection = new String[]{
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE
        };
        try (Cursor c = getContentResolver().query(childrenUri, projection, null, null, null)) {
            if (c == null) return;
            while (c.moveToNext()) {
                String docId = c.getString(0);
                String name = c.getString(1);
                String mime = c.getString(2);
                if (docId == null || name == null || name.isEmpty()
                        || ".".equals(name) || "..".equals(name)
                        || name.contains("/") || name.contains("\\")) {
                    continue;
                }
                String sub = relPrefix.isEmpty() ? name : (relPrefix + "/" + name);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)) {
                    scanDocumentTree(treeUri, docId, sub, out);
                } else {
                    Uri docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId);
                    out.add(new DocEntry(docUri, sub));
                }
            }
        } catch (Throwable ignored) {}
    }
}
