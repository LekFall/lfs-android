# HANDOFF.md — Live for Speed 0.7G Native Android ARM64 Port (`lfs-android`)

Updated: 2026-12-17 12:16 +07 (`v0.1.0-alpha.6`)

> **`v0.1.0-alpha.6` Summary (Out-of-the-box Experience)**:
> - Real Helio G99 `alpha.5` log confirmed ARM64 Flat Arena + Inline FP64 JIT working (`base=0x7addec7000`, `f=1` boot `665.2 ms`, `mhz=1500`, `40` cached shaders).
> - Fixed `dinput8.cpp` `GUID_RzAxis` (`0xE5 -> 0xE3`) + inverted pedal polarity (`1.0f - val`, resting `65535`, matching LFS default `invert=1`) so clean installs auto-configure Steer/Throttle/Brake/Clutch/Handbrake/Paddles with zero manual calibration and zero self-pressing gas/stuck clutch.
> - Added non-destructive `runtime/src/config_migrator.cpp` (repairs legacy `alpha.1..5` `.con` without wiping user data, syncs `Auto Clutch=ON` & `Auto/Manual` gearbox in `.ply`, applies `Performance/Balanced/Quality` graphics profiles, enables loopback `OutGauge`).
> - Added zero-overhead `OutGauge`/`OutSim` decoding + `ShowCursor` auto Menu↔Driving HUD switching, modern minimalist LFS-styled launcher (`MainActivity.kt`, `DeviceProfile.kt`), real SAF import progress, loading banner, edge-to-edge fullscreen, smooth delta Touch Wheel, orientation-safe smoothed Tilt steering, multitouch, and customizable sensitivity/layout.
> - Verified via `test_core` 8/8 (flat & SoftMMU), `test_shaders` 38/38, `test_d3d9_modes`, and full 8-step clean-config driving test on unmodified `LFS.exe` (`0 → 87.14 km/h`, `>330 m` `OutSim` coordinate movement, `N→1→2`, turning, brake/handbrake to `0.00 km/h`, `ESC` `drv=1→0`, zero perf regression vs `alpha.5`).

---

## 1. Mission & Non-Negotiable Constraints
- **Target**: Real, playable Android ARM64 (`arm64-v8a`) port of unmodified **Live for Speed 0.7G** (`LFS.exe`, PE32 i386, fixed base `0x00400000`) targeting **MediaTek Helio G99 (Cortex-A76 + Mali-G57 MC2, Android 12+)** and universal ARM64 devices.
- **Physics**: 100% original `LFS.exe` 100 Hz physics engine (never lower physics frequency; no fake API bypasses).
- **Legal**: Zero proprietary LFS binaries, assets, shaders, tracks, or installers in Git or inside APKs. Users import their own legally obtained LFS 0.7G folder via Android SAF (no root required).
- **Repository & Signing**:
  - Private GitHub repository: `LekFall/lfs-android` (**must stay private**).
  - APK signing keystore: `~/.android/debug.keystore` (`SHA-256: 7742752fff8ee2f577790f6a7cb77f3be0d49090e9e58bdb6b8721c2cbfd9054`). **Never regenerate or delete it** so in-place upgrades preserve imported LFS data in `Android/data/com.lfsandroid/files/LFS/`.
- **Build Host**: Debian 12 VPS, **1 vCPU, 1.9 GiB RAM (+2 GiB swap)**. Always run heavy CMake/Ninja/Gradle builds sequentially (`-j1`, `gradle --no-daemon`).

---

## 2. Root Cause of `alpha.4` Helio G99 FPS Drop (`3.7 FPS -> 0.7 FPS`)
Analysis of `lfs_android_diag_20261217_102704.zip` (52 consecutive 3D frames on Infinix X676C, Helio G99 / Mali-G57 MC2):
- **GPU & Thunks were already fast**: Mali-G57 GLES = `8.05 ms`, Swap = `2.32 ms`, Thunks = `13.17 ms` (`19/19` warm shader binary cache hits, `0` misses).
- **Guest CPU was 98.04% of frame time** (`656.86 ms` avg).
- **Exact mechanism of `3.7 -> 0.7 FPS`**:
  - During `3d=2..24` (stationary grid countdown before green light), Helio G99 physics cost was $C_\text{tick} \approx 8.26\text{ ms}$ ($p = 0.826 < 1.0$) with render CPU $\approx 37\text{ ms}$, so frame times converged smoothly `665 ms -> 269 ms` (`3.7 FPS`).
  - At `3d=25` (`t_rel = 8.0 s`, green light launch!), moving-pack tire/aero/collision physics pushed $C_\text{tick}$ past the `10.0 ms` real-time stability wall (`~10.3–11.2 ms/tick`, $p > 1.0$), re-entering the 100 Hz catch-up spiral and driving frame time to `1,515 ms` (`0.7 FPS`).
- **2000 Hz `SIGPROF` + ARM64 TCG Backend Audit (`alpha.4`)**:
  - `0.03%` TB compile/flush/TLB miss (zero SMC/TB thrashing).
  - **`53.6%`** of Guest CPU was spent in C helper calls for just **10 scalar x87 FP ops** (`flds`, `fmuls`, `fsts`, `faddp`, `fadds`, `fsubs`, `fmul`, `fdivs`, `fsubp`, `fdivrs`, `fcomps`, `fistl`, `fildl`, `fsqrt`), plus `2.33%` (`6.83%` in Rebuild) in `helper_lookup_tb_ptr`.
  - On ARM64, every guest SoftMMU load/store emitted **13 instructions** (9 TLB probe + 1 `LDR`/`STR` + 3 Unicorn `check_exit_request()`), and its `brcond_i32` (`TCG_OPF_BB_END`) + `CALL_CLOBBER` split `tcg_optimize()` after every single memory op and spilled all live registers.
  - All 32 AArch64 FP regs (`v0..v31`) and all 16 x86-64 `xmm0..xmm15` were idle; cross-page TB chaining was disabled (`use_goto_tb`); upstream AArch64 `tcg_out_goto_long` emitted `BL` instead of `B` (corrupting Cortex-A76 RAS); `test ah, imm; jp/jnp` and `sahf` called `helper_cc_compute_all`; `rep movs/stos` ran 1 element per TB iteration.

---

## 3. Architecture Overview (`v0.1.0-alpha.5`)
1. **Shared C++20 Runtime (`runtime/`)**:
   - **Flat 4 GiB Direct-Memory Arena (`runtime/src/memory.cpp`, `runtime/include/lfs/memory.h`)**:
     - Reserves contiguous `4 GiB + 64 KiB` `PROT_NONE | MAP_NORESERVE` virtual address space (0 physical RAM until touched; hardware MMU page-fault protection on unmapped pages), `mprotect`ing valid PE/stack/thunk/COM/heap subregions.
     - Keeps clean SoftMMU fallback (`LFS_NO_FLAT_MEM=1` toggle for A/B verification & 32-bit hosts).
   - **Reproducible Unicorn 2.0.1 ARM64 + x86-64 TCG JIT Overhaul (`scripts/patch_unicorn.py` + `scripts/patch_unicorn_jit.py`)**:
     - `uc_set_flat_mem_base(uc, base)`: reserves callee-saved host register **`x28` (AArch64)** / **`R15` (x86-64)** loaded once in `tcg_target_qemu_prologue`.
     - **1-instruction Flat-Arena Memory Ops (`flat_ld_i32/i64`, `flat_st_i32/i64`)**: zero `CALL_CLOBBER`, zero `SIDE_EFFECTS`, zero `check_exit_request` -> single **`LDR/STR [x28, wAddr, UXTW]` on ARM64** (13 insns -> 1 insn) + restores full `tcg_optimize()` across memory accesses.
     - **Zero-Clobber Native Hardware FP64/FP32 TCG Opcodes (`fp64_slot_op`, `fp64_flat_op`, `fp64_cmp_op`, `fp64_fist_i32`)**: emitted directly in both **AArch64** (`fadd`/`fsub`/`fmul`/`fdiv`/`fsqrt`/`fcvt`/`scvtf`/`fcmp`/`fcvt*s`) and **x86-64 SSE2** (`addsd`/`subsd`/`mulsd`/`divsd`/`sqrtsd`/`cvtss2sd`/`cvtsd2ss`/`cvtsi2sd`/`ucomisd`), with `cpu_fpstt` promoted to a TCG global register, full `FPU_RC_*` rounding support, and exact `0x80000000`/`0x8000` indefinite on overflow/NaN.
     - **Cross-Page Direct TB Chaining & Dispatch**: relaxed `use_goto_tb` + `cpu-exec.c` for static flat code; raised `TB_JMP_CACHE_BITS` `12 -> 14` (16,384 entries); fixed upstream AArch64 `tcg_out_goto_long` `BL -> B` (fixes Cortex-A76 RAS misprediction); inlined `JCC_P` (0x9669 parity LUT) & `SAHF`; added fast `helper_rep_movs_flat` / `helper_rep_stos_flat` with exact overlap & `STD` semantics.
     - Retains Stage-1 `cputlb.c` W^X fix, 2048-entry SoftMMU TLB, and full `floatx80 <-> double` conversion at `UC_X86_REG_ST0..ST7` & `fldt`/`fstt`/`fsave`/`frstor`/`fxsave`/`fxrstor`.
   - **Win32 & Menu Navigation (`runtime/src/win32_user32.cpp`)**:
     - Added `vk_to_scancode()` for accurate `WM_KEYDOWN`/`WM_KEYUP` scan codes + `WM_CHAR` for `ESC`/`Enter`/`Space`/`Backspace`.
     - Synthesizes `WM_MOUSEMOVE` immediately before `WM_LBUTTONDOWN` so single-finger Android taps hover & activate LFS menu buttons on the first tap.
   - **Native D3D9 → OpenGL ES 3.2 Renderer (`d3d9_gles3.cpp`, `hlsl_to_glsl.cpp`, `d3dx9.cpp`)**:
     - Compliant D3D9 mode enumeration, `RG16`/`RG16F` car shadows, `StretchRect` sub-rect blits, full DDS mip chains + RGB565 DXT1 + Android `>=2048` mip1 cap (`448.2 MB` VRAM), GLES 3.0 Sampler Objects (8× aniso, `GL_CLAMP_TO_BORDER`), `invariant gl_Position`, opaque (no `discard`) vs alpha-test fragment split, streaming ring VBO/IBO, atomic disk binary shader cache (`19/19` warm hits).
   - **DirectInput8 (`dinput8.cpp`) & DirectSound8 (`dsound8.cpp`)**: 5-axis `LFS Android Touch Wheel` (verified live on `Options - Controls`), RT-safe pre-allocated `mix_accum_` for AAudio.
2. **Android App (`android/`)**:
   - `GameActivity.kt` & `TouchControlsView.kt`: Added `KB` button + native Android text input dialog (for Driver Name / chat / setups); increased `ESC`/`CAM`/`RST` pulse to 140 ms; fixed LFS default wheel button bits (`H-BRK = bit 0 / btn 1 + 'Q'`, `GEAR + = bit 4 / btn 5 + 'S'`, `GEAR - = bit 5 / btn 6 + 'X'`).
   - `jni_bridge.cpp`: Added `p=cpu/prev_wall` stability ratio and big-core `mhz=` readout (`/sys/devices/system/cpu/cpu7..6/cpufreq/scaling_cur_freq`) to `[TELEM]`, logging every 30 3D frames (`v0.1.0-alpha.5`).

---

## 4. Measured Progression (`alpha.1` → `alpha.5`)

| Metric | `alpha.2` | `alpha.3` | `alpha.4` | `alpha.5` (Flat Arena + Inline FP64 JIT) | Gain vs `alpha.4` / `alpha.3` |
|---|---|---|---|---|---|
| Boot to Frame 1 (Xeon) | `6,055 ms` | `1,482 ms` | `895–1,039 ms` | **`810 ms`** | **1.2× / 7.5× vs a2** |
| Blackwood `Rebuilding` (47,305 objs, Xeon) | `~480 s` | `~65 s` | `~30–35 s` | **`~20.2 s`** | **1.6× / 24× vs a2** |
| `3d=1` non-physics Guest CPU (Xeon) | n/a | — | `557.9 ms` | **`166.1–173.0 ms`** | **3.2× faster** |
| Multi-car 100 Hz Physics `C_tick` (Xeon, `3d=2..7`) | n/a | `19.6 ms` (`p=1.96`) | `5.9–6.3 ms` (`p≈0.60`) | **`1.84 ms`** (`p=0.1835`) | **3.3× vs a4 / 10.7× vs a3** |
| Solo Race 100 Hz Physics `C_tick` (Xeon, XF GTI Blackwood) | n/a | n/a | n/a | **`0.54–0.59 ms`** (`p=0.054–0.059`) | **~17× real-time headroom** |
| Original LFS Main Menu CPU (Xeon) | n/a | n/a | `2.6–4.2 ms` | **`0.3–1.4 ms/frame`** | **3–8× faster** |
| C Helper Share in 3D `SIGPROF` (Xeon) | n/a | — | `58.1%` (1,730 samples) | **`4.2%`** (53 samples; 0% in inline x87!) | **32.6× fewer helper samples** |
| Physics Accuracy (10,000 ticks / 100s @ 100 Hz) | — | — | — | **Bit-exact vs Win32 FP64 (`0x027F`); `0.00e+00` rel drift vs 80-bit** | **100% original physics** |
| Projected Helio G99 FPS (Mali-G57 `10.4 ms` measured) | 0 FPS | 0.1 FPS | 1.49 avg (0.7–3.7) | **~35–45 FPS multi-car / ~45–60 FPS solo / 60 FPS menu** *(needs real HW check)* | **~20–30× projected** |

### Alternative CPU Backends Evaluated
- **Box86**: ARM32 (`armeabi-v7a`) only — incompatible with `arm64-v8a`.
- **Box64/Box32 & FEX-Emu**: Standalone Linux ELF/syscall emulators tightly coupled to Linux process/signal/syscall runtime; embedding inside Android JNI Win32/GLES host is high-risk and invasive.
- **Patched Unicorn 2 TCG (Flat 4 GiB Arena + Inline Native FP64/FP32 + Cross-Page Chaining)**: General-purpose, legal, zero LFS-specific hacks, works identically on x86-64 and ARM64, dropped C helper time 32.6× to 4.2% (84.3% pure native JIT code). If 12+ AI car grids on Helio G99 ever need even more headroom in `alpha.6`, a hybrid register-cached AArch64 `d8..d15` hot-block pass can be layered cleanly on top.

---

## 5. Regression Tests & Verification Commands
```bash
# 1. Apply reproducible Unicorn 2.0.1 patches & build Linux runtime + tests
python3 scripts/patch_unicorn.py
ninja -C work/build/unicorn-linux -j1 unicorn
ninja -C work/build/linux test_core test_shaders test_d3d9_modes lfs_runner

# 2. Run automated regression tests (both flat-arena AND SoftMMU fallback)
./work/build/linux/test_core                                              # 7/7 (incl. flat-mem/inline-FP64/FIST16/32/JCC_P/rep + 10,000-tick physics accuracy)
LFS_NO_FLAT_MEM=1 ./work/build/linux/test_core                            # 7/7 SoftMMU fallback parity
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 ./work/build/linux/test_shaders # 38/38
./work/build/linux/test_d3d9_modes                                        # 6 resolutions + G16R16 + 2 real LFS.exe boots

# 3. Headless Menu -> Single Player -> Solo Race verification
LFS_CAP_TEX_1024=1 ./work/build/linux/lfs_runner --out-dir work/frames_a5_solo --cache-dir work/tmp/shader_cache --width 854 --height 480 --frames 2000 --stop-after-3d 17 --esc-at-3d 2 --click-at-3d 6:760:224 --click-at-3d 11:800:460 --save-3d 1,3,5,10,16,17

# 4. Build signed ARM64 APK (sequential -j1; updates ARM64 Unicorn automatically)
./scripts/build_android_apk.sh
```

---

## 6. Next Milestones After `v0.1.0-alpha.5`
1. **Validate `v0.1.0-alpha.5` on Infinix X676C (Helio G99 / Mali-G57 MC2)**:
   - Measure real ARM64 `[TELEM]` (`p=`, `cpu=`, `gl=`, `mhz=`, FPS) across intro race, Main Menu, and solo XF GTI driving on Blackwood; confirm flat arena + native ARM64 FP64 JIT stability and absence of `SIGSEGV`/alignment issues on real Cortex-A76 silicon.
2. **Real-Device Driving Ergonomics & Audio Polish**:
   - Validate `LFS Android Touch Wheel` steering/throttle/brake/handbrake/gear paddles, `KB` driver-name input dialog, and AAudio engine/tire audio in real solo driving.
3. **Optional `alpha.6` CPU Headroom (only if telemetry warrants)**:
   - Register-cached AArch64 `d8..d15` x87 stack allocation across basic blocks / hot physics loops for 12+ AI car grids.
