# LFS Android — User Guide, Diagnostics & Build Notes

## 1. Installing Live for Speed 0.7G

LFS Android does **not** include any copyrighted Live for Speed game files. You can install the game in two ways (no root required):

### A. Automatic In-App Installer (Recommended)
1. Install and open **LFS Android** (Android 8.0+ / API 26+, `arm64-v8a`).
2. Tap **DOWNLOAD LFS** on the main launcher screen.
3. The app downloads the official free Windows installer (`LFS_S3_7G_setup.exe`, ~520 MB / `547,029,815` bytes) over HTTPS directly from `https://www.lfs.net/file_lfs.php?name=LFS_S3_7G_setup.exe`.
   - Supports HTTP `Range` / `If-Range` resumable downloads, pause, resume, cancel, automatic retry on network drops, and background progress notifications.
4. Once downloaded, the native ARM64 NSIS/LZMA extractor unpacks the files into a staging directory, verifies integrity, atomically activates `Android/data/com.lfsandroid/files/LFS/` (preserving any previous installation as a timestamped backup folder), and deletes the temporary `.exe` installer.

### B. Manual Folder Import
1. Install **Live for Speed 0.7G** on a PC (from [lfs.net](https://www.lfs.net/)) and copy the entire `LFS` folder (containing `LFS.exe` and `data/`) to your Android device.
2. Open **LFS Android** and tap **IMPORT LFS FOLDER**.
3. Select the folder that directly contains `LFS.exe` and `data/`.
   - Files are copied once into `Android/data/com.lfsandroid/files/LFS/`.
   - Existing valid installations are detected automatically and are never re-downloaded without your action.

---

## 2. Graphics Profiles

LFS Android automatically selects a starting profile using your device's GPU tier (via OpenGL ES renderer & max texture size), available RAM, and CPU capabilities. You can change the profile anytime in the launcher:

| Profile | Resolution | Intended Hardware | Key Settings |
|---|---|---|---|
| **Performance** | `640×480` (4:3) | Entry-level / older ARM64 GPUs (e.g. Mali-G52/G31, Adreno 5xx/610, PowerVR GE8xxx, <4 GB RAM) | Half-res textures, 2× AF, basic shadows, no trees/flags |
| **Balanced** | `854×480` (16:9) | Mid-range ARM64 (e.g. Helio G99 / Mali-G57, Adreno 618–642, 4–6 GB RAM) | Full-res textures (2048px capped to 1024px), 8× AF, dynamic shadows & mirrors |
| **Quality** | `1280×720` (16:9) | High-end ARM64 GPUs (e.g. Adreno 650+/7xx, Mali-G77+/Immortalis, 6+ GB RAM) | Full 2048px DDS textures, 8× AF, full LOD, trees, flags, mirror AA |

The rendering surface preserves the selected aspect ratio (centered on a black background) so 4:3 and 16:9 modes are not stretched on tall widescreen phones, while touch controls remain positioned comfortably near the screen edges.

---

## 3. Controls & HUD

- **Steering modes:** Virtual Touch Wheel, Analog Slider, Tilt / Gyroscope (with orientation auto-detection and recenter calibration), or Left / Right buttons.
- **Pedals & shifting:** Progressive throttle & brake, optional clutch pedal, handbrake, Auto Clutch (enabled by default), and Automatic or Manual (`D/+` & `R/-` paddles) gearbox.
- **Multitouch:** Simultaneous steering, pedals, shifting, and handbrake are supported independently.
- **Auto Menu ↔ Driving HUD:** Automatically switches between full-screen direct menu taps and driving controls using LFS's loopback OutGauge telemetry and cursor state (can be toggled manually from the Quick Menu).
- **Text input:** Use the **KB** button or Quick Menu → *Send Text (Keyboard)* to enter driver names, chat messages, or setup names via the Android keyboard.
- **Physical controllers:** Standard Android gamepads (left stick steering, analog triggers for gas/brake, face/shoulder buttons) are supported out of the box.

All control settings and in-game LFS profiles (`.ply`, `.con`, `cfg.txt`, replays) are preserved across app updates.

---

## 4. Background Mode & Session Resume

When **Keep game paused in background** is enabled (default):

- **Single-player:** Switching to another app or locking the screen pauses the emulated CPU at a safe point, freezes guest monotonic clocks (preventing physics tick catch-up bursts), silences AAudio, resets active touch inputs, and detaches the `EGLSurface` while keeping the `EGLContext`, guest RAM, JIT cache, and loaded track intact. Returning resumes without restarting `LFS.exe` or re-running track rebuilding.
- **Multiplayer / Online:** During brief overlays (such as the notification shade) while the surface remains alive, the simulation is not frozen. If you fully switch apps and Android destroys the rendering surface, rendering must pause and the online server may disconnect you.
- **Low memory:** If **Close automatically on critical low memory** is enabled, Android `TRIM_MEMORY_COMPLETE` / `TRIM_MEMORY_RUNNING_CRITICAL` events cleanly shut down a backgrounded session. If Android terminates the process in the background, the next launch performs a normal cold start.
- Use the persistent notification's **Resume** or **Close** actions to return or exit cleanly at any time.

---

## 5. Exporting Diagnostics (No PC / No ADB)

1. Return to the **LFS Android** launcher screen.
2. Tap **Export Logs (.zip)** and save the archive (e.g. to `Download/lfs_android_diag_YYYYMMDD_HHMMSS.zip`).

The archive contains:
- `device_info.txt`: Build version/code, device model, SoC, GPU renderer & tier, RAM, CPU, selected profile, and LFS folder status.
- `lfs_runtime.log` & `lfs_runtime_prev.log`: Native C++ runtime telemetry (`[EGL]`, `[D3D9-GL]`, `[TELEM]`, `[NET]`, `[LIFECYCLE]`, `[WATCHDOG]`) — never logs passwords, unlock codes, or packet payloads.
- `deb.log` & `cfg.txt`: Live for Speed's own log and graphics configuration.
- `crash_java_*.txt` / `crash_native_*.txt`: Persistent uncaught Java exception and native signal backtraces (if any occurred).
- `logcat_lfs.txt`: App-scoped `logcat` tail.

> **Privacy:** Diagnostic archives may contain unfiltered `cfg.txt`, `deb.log`, device details, network addresses, and crash traces. Inspect the archive and remove personal information, credentials, or other sensitive material before sharing it publicly. Do not post an unreviewed archive in a public GitHub issue.

Optional ADB log capture:
```bash
adb logcat -s LFS-JNI:V LFS-AAudio:V LfsInstaller:V AndroidRuntime:E libc:F
```

---

## 6. Known Limitations

- **Online multiplayer and license activation are currently experimental and may not work.** Winsock2 networking (`WSAEventSelect`, `WSAEnumNetworkEvents`, `select`, `WaitForSingleObject`/`WaitForMultipleObjects`, `WS2_32` ordinals) has been fixed and verified against `master.lfs.net` on Linux, but has not yet been confirmed on physical Android devices.
- Background persistence cannot survive OS process termination and does not guarantee persistent online server connections while fully backgrounded.
- Performance on large AI grids depends heavily on single-core ARM64 CPU performance and thermal throttling.

---

## 7. Building & Signing Notes

### Building from source
See the **Building** section of [README.md](../README.md). Requirements:
- JDK 17, `git`, `python3`, `cmake`, `ninja`
- Android SDK (`platforms;android-34`, `build-tools;34.0.0`, `cmake;3.22.1`)
- Android NDK `26.3.11579264`
- Run `./scripts/bootstrap_deps.sh` then `./scripts/build_android_apk.sh` (uses `android/gradlew` Gradle Wrapper 8.5).

### Signing & Upgrades
- All `alpha` releases (`v0.1.0-alpha.*` and `v1.0.0-alpha`) use `applicationId = com.lfsandroid` and are built with `assembleDebug`, signed with the project's alpha debug keystore (certificate SHA-256: `7742752fff8ee2f577790f6a7cb77f3be0d49090e9e58bdb6b8721c2cbfd9054`).
- **Why this matters for public distribution:** `assembleDebug` sets `android:debuggable="true"` and uses a debug certificate, which is suitable for alpha testing and seamless in-place updates for existing testers, but is **not** recommended for final production / Play Store distribution.
- **Production release migration options (for future `1.0.0` stable):**
  1. **Clean break on stable `1.0.0`:** Switch to a dedicated offline-generated release keystore + `assembleRelease` (`android:debuggable="false"`) and instruct alpha testers to export/back up their `LFS` folder (or move it out of `Android/data/com.lfsandroid/files/LFS` before uninstalling) and re-import after installing the release-signed APK.
  2. **Parallel package ID:** Keep `com.lfsandroid.alpha` for debug alpha builds and publish release-signed stable builds under `com.lfsandroid` (note: existing testers already use `com.lfsandroid`, so Option 1 with backup/re-import is simpler when graduating from alpha to beta/stable).
