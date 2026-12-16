# STATUS.md

Updated: 2026-12-17 01:20 +07

## Done
- **Core Native C++20 Runtime (`runtime/`)** built and verified on Linux x86_64:
  - `GuestMemory`: 32-bit virtual arena with `O(log N)` coalescing best-fit heap allocator and strict W^X PE mapping (`R|X` code, `R|W` data/heap).
  - `UnicornCpuContext`: x86-32 CPU backend with GDT/`FS:` TEB, x87 FPU, ranged zero-overhead API thunks, and re-entrant `call_stdcall()` callbacks (`test_core`: 3/3 passed).
  - `pe_loader`: loads unmodified `LFS.exe` (0.7G) at `0x00400000` with **220/220 static imports resolved (0 stubbed)**.
  - Win32 shims (`KERNEL32`, `USER32`, `GDI32` with `stb_truetype` glyph rasterization, `WINMM`, `WS2_32` POSIX sockets, `ADVAPI32`, `IMM32`, `RPCRT4`, `SHELL32`).
  - **HLSL SM2/SM3 → GLSL ES 3.00 compiler** (`hlsl_to_glsl.cpp`): **35/35 real LFS shader entry points & macro combinations** compile cleanly on real Mesa OpenGL ES 3.2 (`test_shaders`).
  - **Native D3D9 → OpenGL ES 3.2 backend** (`d3d9_gles3.cpp` + `d3dx9.cpp`): COM vtables verified against MinGW `d3d9.h`, DDS (DXT1/DXT3/DXT5 + uncompressed) + `stb_image` texture loader, Mali-G57 dirty-state caching.
  - **DirectInput8** (`dinput8.cpp`): `LFS Android Touch Wheel` detected by `LFS.exe` with **5 analog axes** (`Added 5 axes` verified in `deb.log`).
  - **DirectSound8** (`dsound8.cpp`): 44.1 kHz stereo PCM software mixer with frequency pitch shifting.
- **Hotfix `v0.1.0-alpha.2` (Infinix X676C / Helio G99 real hardware diagnostics)**:
  - Root-caused `adapter 0 : no valid modes` (`LFS.exe` at `0x5809a9`–`0x5809bd` rejects D3D9 display modes below `640x480`, which rejected the `v0.1.0-alpha.1` `800x450` mode).
  - Implemented compliant D3D9 adapter mode enumeration (`GetAdapterModeCount`, `EnumAdapterModes`, `GetAdapterDisplayMode`, `CheckDeviceType`, `CheckDeviceFormat`, `CheckDeviceMultiSampleType`, `CheckDepthStencilMatch`, `GetAdapterMonitor`) with normalized `>= 640x480` virtual desktop modes (`640x480`, `800x600`, `854x480`, `960x540`, `1024x576`, `1280x720`) and fixed `CheckDeviceMultiSampleType` stack arg offset bug.
  - Implemented Win32 monitor/display APIs (`MonitorFromRect`, `MonitorFromPoint`, `EnumDisplayMonitors`, `GetMonitorInfoA/W`, `EnumDisplaySettingsA`) consistent with virtual screen metrics (`GetSystemMetrics`, `GetClientRect`, `CreateWindowExW`).
  - Added early EGL/GLES/GPU diagnostic logging (`EGL version`, `Surface`, `RGB/D/S`, `GL_VENDOR`, `GL_RENDERER`, `GL_VERSION`, `GLSL`, `GL_MAX_TEXTURE_SIZE`) in `jni_bridge.cpp`.
  - Wired `MessageBoxA` → Android `AlertDialog` and `ExitProcess`/`TerminateProcess` → clean thread shutdown & return to launcher.
  - Added always-accessible red `EXIT` button on top-left HUD bar + Back-button exit confirmation.
  - Updated `ResolutionPreset` to LFS-valid `>= 640x480` presets (`854x480` default) and preserved imported LFS resources across in-place APK upgrades (same signing certificate).
  - Added comprehensive `test_d3d9_modes` regression suite covering D3D9/Monitor API contracts across 6 resolutions + real `LFS.exe` boot & Frame 1 presentation at `800x450` and `854x480`.
- **Real `LFS.exe` Linux Headless Verification**:
  - Boots unmodified `LFS.exe` through D3D9 init (`max texture size 4096`, `can do shadows`, `can do multi tex`), font loading, human/helmet/controllers (`Added 5 axes`), Blackwood `Reading objects` → `Light schemes` → `Loading textures` → `Rebuilding` (`state 16/16`, `47,305` objects), rendering crisp TrueType UI text on Mesa OpenGL ES 3.2.
- **Android ARM64 App & Signed Pre-Release APK (`v0.1.0-alpha.2`)**:
  - Cross-compiled Unicorn 2 (`x86` guest → `arm64-v8a` TCG JIT) with Android NDK r26d.
  - Built `liblfs_runtime.so` (`arm64-v8a`) with EGL/GLES 3.2, low-latency AAudio (`android_audio_aaudio.cpp`), and persistent native runtime logging (`lfs_runtime.log`).
  - Built Kotlin app (`MainActivity`, `GameActivity`, `TouchControlsView`, `SettingsStore`) with SAF LFS folder importer, 4 steering modes, progressive analog pedals, Menu Touch / Drive Mode toggle, `EXIT` button, native `MessageBoxA` dialog bridge, gamepad passthrough, and 1-tap **Export Logs (.zip)** diagnostics exporter.

## Known Bottlenecks & Next Engineering Priorities
1. **CPU Translation Performance (CRITICAL for Helio G99)**:
   - Under Unicorn 2 (QEMU SoftMMU + softfloat x87), Blackwood's `state 16 sub 2` (`47,305` track objects rebuild) runs at ~100 objects/sec (~6.5 min on 1-vCPU Xeon).
   - **Next major task**: Accelerate ARM64 CPU execution via hardware IEEE-754 FP64 x87 fast-path + Direct Flat-Memory x86-32 → AArch64 hot-block JIT dynarec behind `CpuContext` (with Unicorn fallback for rare opcodes).
2. **Full 3D Scene & Driving Verification**:
   - Complete Blackwood track rebuild to visually verify all 3D shaders (`World2`, `Car3`, `ShadowToWorld`, `CarToShadow`), 3D car rendering, physics loop, and driving controls end-to-end.
3. **On-Device Helio G99 Validation**:
   - Real Mali-G57 MC2 GLES 3.2 rendering, FPS, AAudio playback, and touch control ergonomics remain to be validated on Infinix X676C with `v0.1.0-alpha.2`.
