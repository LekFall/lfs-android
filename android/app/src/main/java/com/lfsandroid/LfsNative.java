package com.lfsandroid;

import android.view.Surface;

public final class LfsNative {
    public interface Listener {
        int onMessageBox(String caption, String text, int flags);
        void onProcessExit(int exitCode, String reason);
    }

    public static volatile Listener listener = null;

    static {
        System.loadLibrary("lfs_runtime");
    }

    private LfsNative() {}

    public static int onNativeMessageBox(String caption, String text, int flags) {
        Listener l = listener;
        return l != null ? l.onMessageBox(caption, text, flags) : 1;
    }

    public static void onNativeExit(int exitCode, String reason) {
        Listener l = listener;
        if (l != null) {
            l.onProcessExit(exitCode, reason);
        }
    }

    public static native boolean nativeStart(
            Surface surface,
            String gameDir,
            String cacheDir,
            int width,
            int height,
            int graphicsProfile,
            boolean applyGraphicsProfile,
            boolean autoClutch,
            int gearboxMode
    );

    public static native boolean nativeIsRunning();

    public static native boolean nativeIsSuspended();

    public static native void nativeSuspend();

    public static native void nativeResume();

    public static native void nativeDetachSurface();

    public static native boolean nativeAttachSurfaceAndResume(Surface surface);

    public static native void nativeStop();

    public static native void nativeUpdateControls(
            float steer,
            float throttle,
            float brake,
            float clutch,
            float handbrake,
            int buttons
    );

    // action: 0 = down, 1 = up, 2 = move; button: 0 = left, 1 = right
    public static native void nativeMouseEvent(int action, int x, int y, int button);

    public static native void nativeKeyEvent(int vk, boolean down, int charCode);

    public static native float nativeGetFps();

    public static native int nativeGetFrames();

    public static native int nativeGetStallSeconds();

    public static native int nativeGetPhase();

    public static native boolean nativeIsDrivingMode();

    public static native boolean nativeHasActiveRemoteConnection();

    public static native float nativeGetSpeedKmh();

    public static native int nativeGetGear();

    // Installs SIGSEGV/SIGABRT/SIGBUS/SIGFPE/SIGILL + std::terminate handlers that
    // persist a native backtrace to <dir>/crash_native_*.txt before the app dies.
    public static native void nativeInstallCrashHandler(String dir);
}
