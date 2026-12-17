# HANDOFF.md — Live for Speed 0.7G Native Android ARM64 Port (`lfs-android`)

Updated: 2026-12-17 10:12 +07 (`v0.1.0-alpha.4`)

---

## 1. Mission & Non-Negotiable Constraints
- **Target**: Real, playable Android ARM64 (`arm64-v8a`) port of unmodified **Live for Speed 0.7G** (`LFS.exe`, PE32 i386, fixed base `0x00400000`) targeting **MediaTek Helio G99 (Cortex-A76 + Mali-G57 MC2, Android 12+)** and universal ARM64 devices.
- **Physics**: 100% original `LFS.exe` physics engine (no toy re-implementation, no fake API bypasses).
- **Legal**: Zero proprietary LFS binaries, assets, shaders, tracks, or installers in Git or inside APKs. Users import their own legally obtained LFS 0.7G folder via Android SAF (no root required).
- **Repository & Signing**:
  - Private GitHub repository: `LekFall/lfs-android` (**must stay private**).
  - APK signing keystore: `~/.android/debug.keystore` (`SHA-256: 7742752fff8ee2f577790f6a7cb77f3be0d49090e9e58bdb6b8721c2cbfd9054`). **Never regenerate or delete it** so in-place upgrades preserve imported LFS data in `Android/data/com.lfsandroid/files/LFS/`.
- **Build Host**: Debian 12 VPS, **1 vCPU, 1.9 GiB RAM (+2 GiB swap)**. Always run heavy CMake/Ninja/Gradle builds sequentially (`-j1`, `gradle --no-daemon`).

---

## 2. Architecture Overview
1. **Shared C++20 Runtime (`runtime/`)**:
   - `GuestMemory` (`runtime/src/memory.cpp`): 32-bit guest virtual arena (`IMAGE_BASE=0x00400000`, `SYS`, `STACK`, `THUNK`, `COM`, 1 GB `MAP_NORESERVE` demand-paged `HEAP=0x10000000..0x50000000`) with `O(log N)` coalescing best-fit allocator (16-byte + 4KB page-aligned reuse, `heap_bump_` reclamation) and strict W^X PE mapping (`0x00400000..0x00587000` R|X, rest R|W).
   - `ThunkTable` (`runtime/src/thunks.cpp`): Fixed-capacity (`8192` slots) ranged `RET imm16` thunk table at `0x08000000` with **lock-free** `get_by_id()`/`get_by_addr()`.
   - `UnicornCpuContext` (`runtime/src/cpu_unicorn.cpp`) + **Reproducible Unicorn 2.0.1 Performance Patch (`scripts/patch_unicorn.py`)**:
     - `cputlb.c` W^X fast-path store fix (eliminates upstream `TLB_NOTDIRTY` slow-path `malloc`/`g_tree` on every guest store!).
     - `cpu-defs.h` 2048-entry default SoftMMU TLB (`CPU_TLB_DYN_DEFAULT_BITS = 11`).
     - **Hardware IEEE-754 FP64 x87 acceleration**: `double f64` inside 16-byte `union FPReg`, `floatx80 <-> double` conversion at `unicorn.c` (`UC_X86_REG_ST0..ST7`) & `fldt`/`fstt`/`fsave`/`frstor`/`fxsave`/`fxrstor`, `FPU_RC_*` rounding support, **`TCG_CALL_NO_RWG`** on all pure non-faulting x87 helpers, **fused single-call memory/pop helpers**, inlined TCG stack/move/const/sign/`fnstsw` ops, and removal of dead `update_fip`/`update_fdp` stores.
   - `pe_loader` (`runtime/src/pe_loader.cpp`): Resolves **220/220** `LFS.exe` static imports (0 stubbed).
   - Win32 shims (`win32_kernel32.cpp`, `win32_user32.cpp`, `win32_gdi32.cpp`, `win32_misc.cpp`): `VirtualAlloc(MEM_COMMIT)` reuse, single-thread `CriticalSection` fast-path, full monitor/display mode APIs (`MonitorFromRect`/`EnumDisplayMonitors`/`GetMonitorInfoA/W`), `stb_truetype` font rasterization, POSIX `WS2_32` sockets, `MessageBoxA` / `ExitProcess` host callbacks.
   - **HLSL SM2/SM3 → GLSL ES 3.00 Compiler (`runtime/src/hlsl_to_glsl.cpp`)**:
     - Emits `invariant gl_Position;` on all vertex shaders (prevents Mali-G57 `GL_EQUAL` Z-fighting).
     - Splits pixel shaders into **opaque** (zero `discard` → preserves Mali Early-Z / Forward Pixel Kill) and **alpha-test** (`discard`) variants.
     - Trims varyings & `u_vc`/`u_pc` constant register uploads to exact shader usage; promotes integer macros (`HIGHLIGHT_EXP`/`HIGHLIGHT_MUL`) to GLSL float literals.
   - **Native D3D9 → OpenGL ES 3.2 Renderer (`runtime/src/d3d9_gles3.cpp`, `runtime/src/d3dx9.cpp`)**:
     - Compliant D3D9 adapter/mode enumeration (`>= 640×480` normalized desktop + 6 modes), `IDirect3DQuery9` (`EventQueries`), `D3DFMT_G16R16 → GL_RG16_EXT / GL_RG16F` high-precision car shadow maps, full `StretchRect` sub-rect / filter / backbuffer Y-flip blits.
     - Full DDS mip chain decoding + exact opaque DXT1 (`GL_RGB565`) + Android `>=2048` mip1 cap (~448 MB VRAM including full mipmaps vs ~1.29 GB in alpha.3).
     - GLES 3.0 Sampler Objects (`glGenSamplers`/`glBindSampler`) with full trilinear mipmaps, 8× anisotropy, and GLES 3.2 `GL_CLAMP_TO_BORDER`.
     - 2 MB streaming ring VBO + 512 KB streaming ring IBO for UP draws & `D3DLOCK_DISCARD` slices (~20× less `glBufferData` bandwidth).
     - Disk-backed atomic GLES 3.0 binary program cache (`GL_PROGRAM_BINARY_RETRIEVABLE_HINT`, lazy `glCompileShader`, `.tmp` + `rename` in `<cache_dir>/shaders/`).
     - Per-frame `D3d9FrameStats` telemetry (`gl_draw_ms`, `gl_bufdata_bytes`/`calls`, `gl_link_ms`, `cache_hits`/`misses`, `swap_ms`, `draws`, `shader_draws`, `fbo_switches`, `tex_vram_bytes`) + `glInvalidateFramebuffer` on FBO leaves/present.
   - **DirectInput8 (`dinput8.cpp`) & DirectSound8 (`dsound8.cpp`)**: 5-axis `LFS Android Touch Wheel` (`Added 5 axes` verified on Helio G99), `IDirectSoundBuffer8` `QueryInterface` + refcounting, RT-safe pre-allocated `mix_accum_` buffer for AAudio.
2. **Android App (`android/`)**:
   - `jni_bridge.cpp`: Early EGL/GLES capability logging, per-frame `[TELEM]` logging (first 15 3D frames, slow frames `>= 150 ms`, every 60 frames), 1s-tick game-thread **watchdog** (warns every 3s on stall with phase/draws/vs/ps/last_thunk/tex/rss), safe `nativeDetachSurface()` / `egl_mtx` / `nativeStop()` lifecycle.
   - `MainActivity.kt`, `GameActivity.kt`, `TouchControlsView.kt`, `SettingsStore.kt`: SAF importer, `MessageBoxA` `AlertDialog`, clean `ExitProcess` return, always-visible red `EXIT` button, HUD FPS + `STALL Xs` alert, 1-tap **Export Logs (.zip)** with full `--pid` logcat and `<cacheDir>/shaders/` inventory.

---

## 3. Measured Progression (`alpha.1` → `alpha.4`)

| Metric | `alpha.1` / `alpha.2` (Infinix X676C / Xeon) | `alpha.3` (cputlb W^X fix) | `alpha.4` (x87 FP64 + GLES/Shadow/VRAM overhaul) | Speedup vs `alpha.2` |
|---|---|---|---|---|
| Boot to Frame 1 (Xeon) | `6,055 ms` | `1,482 ms` | **`895–1,039 ms`** | **~6× faster** |
| Blackwood `Rebuilding` (47,305 objs, Xeon) | `~480 s` (>10 min on G99) | `~65 s` (`62 s` on G99) | **`~30–35 s`** | **~14× faster** |
| 100 Hz Physics Tick `C_physics_tick` (Xeon) | n/a (never reached 3D) | `19.6 ± 0.5 ms` ($p=1.96 > 1.0$, catch-up collapse to 0.015–0.1 FPS) | **`5.9–6.3 ms`** ($p \approx 0.60 < 1.0$, converges to real-time!) | **3.2× faster physics** |
| 3D Frame 2 (`3d=2`) wall time (Xeon llvmpipe) | n/a | `64,460 ms` (`0.0155 FPS`) | **`6,698 ms`** (`3,585 ms` CPU + `3,100 ms` llvmpipe software GL) | **9.6× faster** |
| Main Menu CPU time (`f=734..741`, Xeon) | n/a | n/a | **`2.6–4.2 ms/frame`** (~250–380 FPS CPU capacity) | — |
| Dynamic VB/IB upload (`3d=2` steady frame) | n/a | `14,560 KB/frame` | **`725.7 KB/frame`** (ring VBO/IBO) | **20× lower bandwidth** |
| Texture VRAM footprint (Android / `CAP_1024`) | n/a | `~1,290 MB` (no mipmaps used) | **`448.2 MB`** (WITH full 11-level mipmaps + RGB565 DXT1) | **2.9× lower VRAM** |
| Shader binary cache (warm start) | n/a | broken (missing hint) | **`19/19` hits, `0` misses** (`44.0 ms` vs `103.6 ms`) | **0 warm GLSL compiles** |
| Asphalt & Car Shadows (`frame_3d_001/003.png`) | n/a | Noisy aliased asphalt; missing car cast shadows | **Crisp smooth asphalt (mipmaps + 8× aniso) + accurate real-time car shadows (`RG16`/`RG16F` + `StretchRect` subrects)** | All 6 visual bugs fixed |

---

## 4. Regression Tests & Verification Commands
```bash
# 1. Apply reproducible Unicorn 2.0.1 patches & build Linux runtime + tests
python3 scripts/patch_unicorn.py
ninja -C work/build/unicorn-linux -j1 unicorn
ninja -C work/build/linux test_core test_shaders test_d3d9_modes lfs_runner

# 2. Run automated regression tests
./work/build/linux/test_core                                              # 5/5 (stdcall, TEB/FS, PE32, VirtualAlloc 1GB churn, x87 FP64 suite)
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 ./work/build/linux/test_shaders # 38/38 (opaque no-discard + alpha-test + invariant gl_Position)
./work/build/linux/test_d3d9_modes                                        # 6 resolutions + G16R16 + real LFS.exe boot at 800x450 & 854x480

# 3. Run 3D headless benchmark with telemetry
LFS_CAP_TEX_1024=1 ./work/build/linux/lfs_runner --out-dir work/frames_a4 --cache-dir work/tmp/shader_cache --width 854 --height 480 --frames 2000 --stop-after-3d 15

# 4. Build signed ARM64 APK (sequential -j1; updates ARM64 Unicorn automatically)
./scripts/build_android_apk.sh
```

---

## 5. Next Milestones After `v0.1.0-alpha.4`
1. **Validate `v0.1.0-alpha.4` on Infinix X676C (Helio G99 / Mali-G57 MC2)**:
   - Inspect exported `[TELEM]` logs (`wall`, `cpu`, `gl`, `buf`, `link hit/miss`, `tex`, `rss`), actual 3D FPS on hardware Mali-G57 MC2, asphalt/shadow rendering quality, AAudio engine/tire sound, and touch driving ergonomics.
2. **Multi-Car Race Grid Scaling & Further CPU Optimization**:
   - Measure $C_\text{physics\_tick}$ with 1-car hotlap vs 8–12 AI cars on Helio G99; if larger AI grids push $p \to 1.0$, add TCG direct-dispatch indirect-jump optimization or native AArch64 hot-block JIT behind `CpuContext`.
3. **Interactive Driving & Menu UX Polish**:
   - Test menu navigation, setup screens, Pit/Garage, shift paddles, tilt steering, and external Bluetooth/USB gamepad tuning on real hardware.
