# STATUS.md

Updated: 2026-12-17 11:30 +07 (`v0.1.0-alpha.5`)

## Done (`v0.1.0-alpha.5`)
- **Diagnosed `alpha.4` Helio G99 FPS Drop (`3.7 -> 0.7 FPS`) via Telemetry + 2000 Hz `SIGPROF` + ARM64 TCG Audit**:
  - Confirmed Mali-G57 GLES (`8.05 ms`), Swap (`2.32 ms`), and warm binary shader cache (`19/19` hits) were fast; **98.04%** of frame time (`656.86 ms`) was Guest CPU.
  - Proved stationary countdown converged (`p = 0.826`, `3.7 FPS`), then green-light moving-pack physics at `3d=25` crossed `10.0 ms/tick` (`p > 1.0`), re-triggering the 100 Hz catch-up spiral (`0.7 FPS`).
  - `SIGPROF` proved **53.6%** of Guest CPU was in C helper calls for 10 scalar x87 FP ops (`0.03%` TB compile/flush); ARM64 audit exposed 13-insn SoftMMU loads/stores splitting `tcg_optimize()`, idle FP regs, disabled cross-page TB chaining, and `BL` RAS corruption on `exit_tb`.
- **Stage-2 Unicorn 2.0.1 ARM64 + x86-64 TCG JIT Overhaul (`scripts/patch_unicorn_jit.py`, `memory.cpp`, `cpu_unicorn.cpp`)**:
  - Contiguous **4 GiB `PROT_NONE | MAP_NORESERVE` flat memory arena** (`uc_set_flat_mem_base`, `x28` on AArch64 / `R15` on x86-64) with zero-clobber **1-instruction `LDR/STR [x28, wAddr, UXTW]`** memory ops and full `tcg_optimize()` preservation (retains `LFS_NO_FLAT_MEM=1` SoftMMU fallback).
  - **4 zero-clobber native hardware FP64/FP32 TCG opcodes** (`fp64_slot_op`, `fp64_flat_op`, `fp64_cmp_op`, `fp64_fist_i32`) for both AArch64 (all 25+ ARMv8.0-A encodings verified bit-for-bit with NDK `llvm-objdump`) and x86-64 SSE2, with `cpu_fpstt` as a TCG global register, full `FPU_RC_*` rounding, and exact `0x80000000`/`0x8000` indefinite on overflow/NaN.
  - Cross-page direct TB chaining, `TB_JMP_CACHE_BITS` `12 -> 14`, AArch64 `tcg_out_goto_long` `BL -> B` fix, inline `JCC_P`/`SAHF`, and fast `helper_rep_movs_flat`/`helper_rep_stos_flat`.
  - **Measured speedup (Linux x86-64 Xeon)**: Multi-car physics `C_tick` **`5.9–6.3 ms -> 1.84 ms`** (`p = 0.1835`, **3.3× faster than `alpha.4`**, **10.7× faster than `alpha.3`**); solo XF GTI physics **`0.54–0.59 ms/tick`** (`p = 0.054–0.059`); `3d=1` Guest CPU **`557.9 ms -> 166–173 ms`** (**3.2×**); `Rebuilding` **`~35 s -> ~20.2 s`**; Main Menu **`0.3–1.4 ms/frame`**; C helper share dropped **`58.1% -> 4.2%`** (**32.6× reduction**, 0% in inline x87).
- **Verified Original Physics Accuracy & Regression Tests**:
  - `test_core` **7/7 PASSED** in both Flat Arena and SoftMMU fallback (`LFS_NO_FLAT_MEM=1`), including Test 7: 10,000-tick (100 s @ 100 Hz) vehicle physics simulation — **bit-exact** vs Win32 53-bit `0x027F` double and `0.00e+00` relative drift vs 80-bit `long double`.
  - `test_shaders` **38/38 PASSED**; `test_d3d9_modes` **ALL PASSED** (including 2 real `LFS.exe` boots).
- **Menu Navigation, Controls & End-to-End Solo Race Verification**:
  - Added Win32 `vk_to_scancode()`, `WM_CHAR` for special keys, and `WM_MOUSEMOVE` pre-click synthesis for reliable single-finger menu taps; added Android `KB` text input dialog (`GameActivity.kt`), 140 ms quick-key hold, fixed default LFS wheel button bits (`H-BRK=bit0`, `GEAR+=bit4`, `GEAR-=bit5`), and `p=` / `mhz=` telemetry in `jni_bridge.cpp`.
  - Visually verified full path from first-run setup -> `Agreement` -> `Options - Controls` (`LFS Android Touch Wheel` live axes) -> **Original LFS 0.7G Main Menu** -> **Single Player lobby** -> **live Solo XF GTI cockpit race on Blackwood GP Track**.

## Next Engineering Priorities
1. **Real-Device ARM64 Validation (`v0.1.0-alpha.5`) on Infinix X676C (Helio G99 / Mali-G57 MC2)**:
   - Verify flat 4 GiB arena + native AArch64 FP64 JIT stability, real hardware 3D FPS (`p=`, `cpu=`, `gl=`, `mhz=`), Main Menu navigation, solo driving controls, `KB` input, and AAudio playback.
2. **Post-Hardware Polish (`v0.1.0-alpha.6`)**:
   - Address any ARM64 edge cases or driving ergonomics discovered on real hardware; evaluate AArch64 `d8..d15` register-cached FP blocks only if multi-car 12+ AI grids still need CPU headroom.
