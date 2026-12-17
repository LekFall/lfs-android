# STATUS.md

Updated: 2026-12-17 10:12 +07 (`v0.1.0-alpha.4`)

## Done (`v0.1.0-alpha.4`)
- **Unicorn 2.0.1 x87 FP64 & SoftMMU Performance Overhaul (`scripts/patch_unicorn.py`, commit `17a5bb7`)**:
  - Hardware IEEE-754 FP64 x87 backend (`double f64` in 16-byte `union FPReg`, exact `floatx80 <-> double` conversion at `UC_X86_REG_ST0..ST7` & `fldt`/`fstt`/`fsave`/`frstor`/`fxsave`/`fxrstor`, `FPU_RC_*` rounding), **`TCG_CALL_NO_RWG`** on all pure x87 helpers, **fused single-call memory/pop helpers**, inline TCG stack/move/const/sign/`fnstsw`, removal of dead `update_fip`/`update_fdp` stores, plus `cputlb.c` W^X fast-path stores and 2048-entry default TLB.
  - **Measured speedup**: 100 Hz physics tick dropped **`19.6 ms → 5.9–6.3 ms`** ($p \approx 0.60 < 1.0$, eliminating the divergent catch-up collapse!), `Rebuilding` dropped **`~480s → ~30–35s`** (~14× faster than alpha.2), Frame 1 boot **`6055ms → ~1000ms`**, Main Menu CPU **`2.6–4.2 ms/frame`**.
  - Verified by `test_core` **5/5** (including comprehensive x87 rounding/trunc/overflow/non-comm/`fldt`/transcendentals/`fxtract`/`fprem`/`fcomip`/`fsave`/`fxam`/`fcmov` suite).
- **All 6 Asphalt & Shadow Rendering Fixes + GLES/VRAM Overhaul (commit `25697ed`)**:
  - Removed alpha.3 `last_gl_prog_` uniform-skip regression; added `D3DFMT_G16R16 → GL_RG16_EXT / GL_RG16F` high-precision car shadow maps; implemented full `StretchRect` `pSourceRect`/`pDestRect`/`Filter`/Y-flip blits; added full DDS mip chain decoding + exact opaque DXT1 (`GL_RGB565`) + Android `>=2048` mip1 cap (**VRAM `~1,290 MB → 448.2 MB`** with full mipmaps); enabled GLES 3.0 Sampler Objects + 8× anisotropy + GLES 3.2 `GL_CLAMP_TO_BORDER`; added `invariant gl_Position;`; split opaque (no `discard`) vs alpha-test fragment shaders; trimmed varyings & constant register uploads; added 2 MB/512 KB streaming ring VBO/IBO (**`14.56 MB → 725 KB`** on `3d=2`); added `GL_PROGRAM_BINARY_RETRIEVABLE_HINT` + lazy `glCompileShader` + atomic binary shader cache (**`19/19` warm cache hits, `0` misses**); added `glInvalidateFramebuffer` and removed redundant `glFlush()`.
  - Visually verified on `work/frames_a4/frame_3d_001.png` and `frame_3d_003.png`: smooth antialiased asphalt with tire marks, crisp real-time car shadows, zero shader errors.
- **Concurrency, RT-Safe Audio, Telemetry, Watchdog & Android Lifecycle (commit `5ca3635`)**:
  - Lock-free `ThunkTable::get_by_id()`; single-thread `CriticalSection` fast-path; RT-safe pre-allocated `mix_accum_` + `DuplicateSoundBuffer` `refcount = 1` in `dsound8.cpp`; `LfsRuntime` `lifecycle_mtx_` eliminating `nativeStop()` vs `shutdown()` UAF race; safe `nativeDetachSurface()` / `egl_mtx` preventing `ANativeWindow` use-after-destroy & UI-thread ANR.
  - Per-frame `[TELEM]` logging (first 15 3D frames, slow frames `>= 150ms`, every 60 frames) + 1s-tick game-thread **watchdog** (logs stall trace every 3s + HUD `STALL Xs` alert) + full `--pid` `logcat` & `<cacheDir>/shaders/` inventory in `MainActivity.kt` diagnostics export.

## Next Engineering Priorities
1. **On-Device Helio G99 / Mali-G57 MC2 Validation (`v0.1.0-alpha.4`)**:
   - Validate real hardware 3D FPS, warm shader-cache hits on Mali-G57, asphalt & car shadow visuals, AAudio playback, and touch driving controls on Infinix X676C.
2. **Multi-Car AI Grid Scaling & Interactive Driving Polish**:
   - Measure physics tick headroom with 8–12 AI cars; tune menu/drive touch controls and external gamepad support based on real device feedback.
