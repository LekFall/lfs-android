# Importing Live for Speed Files & Exporting Diagnostics (Android)

## 1. Importing Your Legally Obtained LFS Files (No Root Required)

This APK does **not** include any copyrighted Live for Speed files.

1. Install **Live for Speed 0.7G** on your PC (from [lfs.net](https://www.lfs.net/)) and copy the entire LFS folder (containing `LFS.exe` and the `data/` folder) to your Android device (for example into `Download/LFS/`).
2. Install and open **LFS Android** on your ARM64 Android device (Android 8.0+ / API 26+).
3. Tap **Import LFS Folder** on the main screen.
4. Select your copied `LFS` folder (the folder that directly contains `LFS.exe` and `data/`).
   - The app copies the files once into its fast app-private external directory (`Android/data/com.lfsandroid/files/LFS/`).
   - Alternatively, you can place `LFS.exe` and `data/` directly into `Android/data/com.lfsandroid/files/LFS/` via USB/MTP.
5. Verify the launcher status reads:
   - `STATUS: READY TO LAUNCH`
   - `Found: LFS.exe + data/shaders/`
6. Recommended preset for **Helio G99 (Mali-G57 MC2)**:
   - Resolution: **800x450 (Helio G99 Balanced)** or **640x360 (Ultra Fast)**
   - Steering: **Analog Slider** (or **Virtual Wheel** / **Gyro Tilt**)
7. Tap **LAUNCH LFS**.
   - Use the top-left **MENU TOUCH / DRIVE MODE** button to switch between direct touchscreen menu taps and racing controls.

---

## 2. Exporting Diagnostic Logs Directly From the App (No PC / No ADB)

After running a test session (whether it succeeds, hangs, or exits), you can export a full diagnostics archive in one tap:

1. Return to the **LFS Android** launcher screen (`MainActivity`).
2. Tap **Export Logs (.zip)**.
3. Choose where to save the archive (e.g. `Download/lfs_android_diag_YYYYMMDD_HHMMSS.zip`).

### What the Diagnostic Archive Contains
- `device_info.txt`: Device model, SoC/hardware, Android API level, ABIs, RAM, selected resolution/steering preset, and LFS folder validation status.
- `lfs_runtime.log`: Full native C++ runtime output (`[PE]`, `[KERNEL32]`, `[USER32]`, `[EGL]`, `[D3D9-GL]`, `[DINPUT8]`, `[DSOUND8]`, `[Unicorn]`), including exact OpenGL ES version, GPU renderer string (e.g. `Mali-G57 MC2`), and any shader/API errors.
- `deb.log`: Live for Speed's own startup/runtime diagnostic log.
- `cfg.txt`: Live for Speed's graphics/window configuration file.
- `logcat_lfs.txt`: App-scoped Android `logcat` tail (last 500 lines for the app PID, no root required).

### Optional: Capturing Logs via ADB (if PC is connected)
```bash
adb logcat -s LFS-JNI:V LFS-AAudio:V AndroidRuntime:E libc:F
```
