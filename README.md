# LFS-Android (Live for Speed ARM64 Android Port)

Native Android (ARM64 / `arm64-v8a`) runtime and launcher for **Live for Speed (0.7G)**, engineered for original physics accuracy, native OpenGL ES 3.2 rendering (targeting Mali-G57 MC2 / Helio G99), low-latency AAudio sound, and multi-touch sim-racing controls.

> **Legal Notice:** This repository and all release APKs contain **zero** Live for Speed executables, shaders, textures, tracks, cars, or other copyrighted game assets. Users must supply their own legally obtained Live for Speed installation.

## Architecture

- **`runtime/` (Shared C++20 core — compiles for Linux x86_64 & Android `arm64-v8a`)**
  - `GuestMemory`: 32-bit guest virtual address arena with `O(log N)` coalescing best-fit heap/VirtualAlloc allocator and strict W^X memory splitting.
  - `CpuContext` (`cpu_unicorn.cpp`): Pluggable x86-32 CPU backend (currently Unicorn 2 with AArch64 TCG JIT, GDT/`FS:` TEB setup, x87 FPU, and zero-overhead ranged API thunks).
  - `pe_loader.cpp`: PE32 i386 loader resolving all 220/220 `LFS.exe` static imports (including WS2_32 and DSOUND ordinals).
  - `win32_*.cpp`: Native Win32 shims for `KERNEL32`, `USER32`, `GDI32` (with real `stb_truetype` glyph rasterization into DIBs), `WINMM`, `WS2_32` (POSIX sockets), `ADVAPI32`, `IMM32`, `RPCRT4`, `SHELL32`.
  - `d3d9_gles3.cpp` + `d3dx9.cpp` + `hlsl_to_glsl.cpp`: Native **Direct3D 9 → OpenGL ES 3.2** translation layer with Mali-G57 dirty-state caching, DDS/DXT1/DXT3/DXT5 software texture decoding, `stb_image` support, and runtime **HLSL SM2/SM3 → GLSL ES 3.00** compiler (35/35 real LFS shader entry points & macro variants verified on OpenGL ES 3.2).
  - `dinput8.cpp`: Native DirectInput8 exposing a 5-axis virtual analog racing wheel (`LFS Android Touch Wheel`: Steering, Throttle, Brake, Clutch, Handbrake) + 16 buttons + keyboard/mouse.
  - `dsound8.cpp`: Native DirectSound8 multi-channel 44.1 kHz stereo PCM software mixer with frequency pitch resampling.
- **`android/` (Android Studio / Gradle Kotlin + NDK `arm64-v8a` app)**
  - `MainActivity.kt`: Launcher, SAF folder importer for user's LFS files, Helio G99 presets, and 1-tap **Export Logs (.zip)** diagnostics exporter.
  - `GameActivity.kt`: Immersive landscape EGL `SurfaceView`, accelerometer/gravity tilt steering, USB/Bluetooth gamepad passthrough.
  - `TouchControlsView.kt`: Multi-touch racing HUD with 4 steering modes (Analog Slider, Virtual Wheel, Gyro Tilt, Buttons), progressive analog Gas/Brake/Clutch pedals, Gear +/- paddles, Handbrake, and Drive/Menu Touch mode toggle.
  - `jni_bridge.cpp` + `android_audio_aaudio.cpp`: Native EGL + AAudio low-latency backend with persistent `lfs_runtime.log` capture.

## Building

### Linux Headless Test & Verification Runner
```bash
cmake -S runtime -B work/build/linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
ninja -C work/build/linux test_core test_boot test_shaders lfs_runner
./work/build/linux/test_core
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 ./work/build/linux/test_shaders
```

### Android ARM64 APK
```bash
./scripts/build_android_apk.sh
```

See [docs/IMPORT_AND_DIAGNOSTICS.md](docs/IMPORT_AND_DIAGNOSTICS.md) for importing game files and exporting diagnostic logs on Android.
