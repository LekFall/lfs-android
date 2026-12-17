<p align="center">
  <img src="logo.png" alt="LFS-Android" width="220" />
</p>

# LFS-Android (Live for Speed ARM64 Android Port)

Native Android (ARM64 / `arm64-v8a`) runtime and launcher for **Live for Speed (0.7G)**, engineered for original 100 Hz physics accuracy, native OpenGL ES 3.2 rendering, low-latency AAudio sound, real Winsock networking, built-in official installer download & extraction, background suspend/resume, and multi-touch sim-racing controls.

> **Legal Notice:** This repository and all release APKs contain **zero** Live for Speed executables, shaders, textures, tracks, cars, or other copyrighted game assets. The app can download the official free LFS installer directly from `lfs.net` on user request and unpack it on-device, or import an existing legally obtained Live for Speed installation folder.

## Features (v1.0.0-alpha)

- **Built-in Official LFS Installer (`nsis_extract.cpp`, `LfsDownloader.kt`, `InstallManager.kt`, `InstallService.kt`)**:
  - Downloads `LFS_S3_7G_setup.exe` directly from `lfs.net` with HTTP `Range` / `If-Range` resume, pause/resume/cancel, speed/ETA, automatic retry with backoff, and foreground progress notification.
  - Native ARM64 solid-LZMA NSIS extractor (public-domain `LzmaDec`, path-traversal sanitisation, free-space check, atomic writes, post-extract verification).
  - Existing **Import LFS Folder** (SAF) option preserved; installed files persist across APK upgrades.
  - Localized RU / EN installer & background UI.
- **Background Suspend & Instant Resume (`cpu_unicorn.cpp`, `jni_bridge.cpp`, `GameSessionService.kt`)**:
  - Safe-point guest CPU pause/resume (with frozen monotonic guest clock and paused AAudio stream).
  - Preserves `EGLContext` (all textures, shaders, VBOs) when `Surface` is destroyed in background, re-attaching a new `EGLSurface` on return without restarting LFS.
  - Foreground session notification with **Resume** and **Close** actions, plus clean shutdown on critical `onTrimMemory` / task swipe-away.
- **Real Winsock Networking (`win32_misc.cpp`)**:
  - Real POSIX-backed `select`, `WSAEventSelect`, `WSAEnumNetworkEvents`, `WSACreateEvent`/`WaitForMultipleEvents`, non-blocking `connect` (`FD_CONNECT`), `getsockopt`/`getsockname`/`getpeername`/`shutdown`, and privacy-safe periodic network diagnostics.
- **Graphics & Sharpness (`d3d9_gles3.cpp`, `d3dx9.cpp`, `config_migrator.cpp`)**:
  - Direct3D 9 → OpenGL ES 3.2 translation with runtime HLSL SM2/SM3 → GLSL ES 3.00 compiler (38/38 real LFS shaders verified).
  - Synced `Screen Info` per profile (`Performance` 640×480, `Balanced` 854×480, `Quality` 1280×720), `MaxAnisotropy = 8` reported before `CreateDevice`, full-resolution 2048px DDS textures on `Quality`, and surface-resizing `IDirect3DDevice9::Reset`.
- **Controls & Diagnostics**:
  - Out-of-the-box DirectInput8 5-axis virtual wheel, automatic Menu ↔ Driving HUD switching via OutGauge, 4 steering modes (Touch Wheel, Slider, Gyro Tilt, Buttons), USB/BT gamepad support.
  - Persistent Java/native crash diagnostics (`CrashDiagnostics.kt`, `crash_handler.cpp`) and 1-tap **Export Logs (.zip)**.

## Architecture

- **`runtime/` (Shared C++20 core — compiles for Linux x86_64 & Android `arm64-v8a`)**:
  - `GuestMemory`, `CpuContext` (`cpu_unicorn.cpp` with Unicorn 2 AArch64 TCG JIT & native FP64 x87), `pe_loader.cpp` (220/220 `LFS.exe` imports), `win32_*.cpp`, `d3d9_gles3.cpp` + `d3dx9.cpp` + `hlsl_to_glsl.cpp`, `dinput8.cpp`, `dsound8.cpp`, `config_migrator.cpp`, `nsis_extract.cpp` (+ vendored public-domain `LzmaDec`).
- **`android/` (Gradle Kotlin + NDK `arm64-v8a` app)**:
  - `MainActivity.kt`, `GameActivity.kt`, `TouchControlsView.kt`, `LfsDownloader.kt`, `InstallManager.kt`, `InstallService.kt`, `GameSessionService.kt`, `CrashDiagnostics.kt`, `SettingsStore.kt`, `DeviceProfile.kt`, `jni_bridge.cpp`, `installer_jni.cpp`, `android_audio_aaudio.cpp`, `crash_handler.cpp`.

## Building & Testing

### Linux Regression Suite
```bash
cmake -S runtime -B work/build/linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
ninja -C work/build/linux test_core test_nsis test_d3d9_modes test_shaders
./work/build/linux/test_core
./work/build/linux/test_nsis
./work/build/linux/test_d3d9_modes
EGL_PLATFORM=surfaceless ./work/build/linux/test_shaders
```

### Android ARM64 APK
```bash
./scripts/build_android_apk.sh
```

See [docs/IMPORT_AND_DIAGNOSTICS.md](docs/IMPORT_AND_DIAGNOSTICS.md) for importing game files and exporting diagnostic logs on Android.
