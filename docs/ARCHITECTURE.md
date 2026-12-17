# LFS Android — Technical Architecture & Optimization Notes

This document summarizes the native runtime architecture, Unicorn 2 TCG JIT modifications, graphics/audio/input translation, and measured Linux/Android benchmarks.

## 1. Runtime Architecture (`runtime/`)

- **PE32 Loader (`pe_loader.cpp`):** Loads unmodified `LFS.exe` (x86 32-bit, fixed image base `0x00400000`) and resolves all 220 Win32/DirectX/Winsock imports into native C++ thunks (`thunks.cpp`).
- **Flat 4 GiB Direct-Memory Arena (`memory.cpp`):** Reserves a contiguous `4 GiB + 64 KiB` `PROT_NONE | MAP_NORESERVE` virtual region and selectively `mprotect`s valid PE, stack, heap, COM, and thunk subregions. A clean SoftMMU fallback remains selectable via `LFS_NO_FLAT_MEM=1` for A/B verification.
- **Patched Unicorn 2 TCG JIT (`scripts/patch_unicorn.py` + `scripts/patch_unicorn_jit.py`, pinned commit `e9c1c17f6df8f8f5da85ee80ad527452db5870ce`):**
  - `cputlb.c` W^X fast-path store fix (removes `TLB_NOTDIRTY` overhead on non-executable RAM pages while keeping SMC protection on RWX pages).
  - 2048-entry SoftMMU TLB (`CPU_TLB_DYN_DEFAULT_BITS = 11`).
  - Flat-arena direct memory loads/stores via reserved callee-saved host base register (`x28` on AArch64, `R15` on x86-64): single `LDR/STR [x28, wAddr, UXTW]` instead of 13-instruction SoftMMU probes.
  - Hardware IEEE-754 FP64/FP32 inline TCG codegen for hot x87 ops (`fld`/`fst`/`fadd`/`fsub`/`fmul`/`fdiv`/`fsqrt`/`fcomi`/`fist`, `cpu_fpstt` promoted to a TCG global) with `floatx80 <-> double` boundary conversions at `fldt`/`fstt`/`fsave`/`frstor`/`fxsave`/`fxrstor`.
  - Cross-page direct TB chaining, 16,384-entry `TB_JMP_CACHE`, AArch64 `tcg_out_goto_long` `BL -> B` fix (eliminating Cortex-A76 RAS mispredictions), inlined `JCC_P`/`SAHF`, and fast `REP MOVS`/`REP STOS`.
- **Win32 & Winsock2 Layer (`win32_kernel32.cpp`, `win32_user32.cpp`, `win32_gdi32.cpp`, `win32_misc.cpp`):**
  - Threading (`CreateThread` / `ResumeThread`), cooperative safe-point suspend/resume (`cpu_unicorn.cpp`) with frozen monotonic clocks (`GetTickCount`, `timeGetTime`, `QueryPerformanceCounter`), and Win32 message queue / TrueType font rendering via `stb_truetype`.
  - Full Winsock2 event semantics: `WSAEventSelect` (per-socket `lNetworkEvents` mask), `WSAEnumNetworkEvents` (`FD_*_BIT` indexed 10-element `iErrorCode`, event reset), unified `WaitForSingleObject` / `WaitForMultipleObjects` / `WSAWaitForMultipleEvents` polling socket readiness, reliable 1-byte `MSG_PEEK` TCP EOF detection, Windows `fd_set` `select()`, Windows `FIONBIO`/`FIONREAD` `ioctlsocket`, thread-safe `getaddrinfo`-backed DNS, and Microsoft `WS2_32.DLL` ordinals.
- **Direct3D 9 → OpenGL ES 3.x Translator (`d3d9_gles3.cpp`, `hlsl_to_glsl.cpp`, `d3dx9.cpp`):**
  - Compliant D3D9 mode enumeration, `RG16`/`RG16F` car shadows, `StretchRect` sub-rect blits, DDS mip chains, GLES 3.0 Sampler Objects (up to 8× anisotropy, `GL_CLAMP_TO_BORDER`), `invariant gl_Position`, opaque vs alpha-test fragment split, streaming ring VBO/IBO, and atomic disk shader binary cache.
- **DirectInput8 (`dinput8.cpp`), DirectSound8 (`dsound8.cpp`) & AAudio (`android_audio_aaudio.cpp`):**
  - 5-axis virtual `LFS Android Touch Wheel` matching LFS default axis polarity (`65535 = released`, `0 = pressed`), non-destructive `config_migrator.cpp` for `.con`/`.ply`/`cfg.txt`, loopback OutGauge/OutSim decoding for automatic Menu ↔ Driving HUD switching, and lock-free RT-safe AAudio mixing with clean background stream close/reopen.
- **Native ARM64 NSIS Installer Extractor (`nsis_extract.cpp`, `runtime/third_party/lzma/`):**
  - Streaming solid-LZMA NSIS 2/3 extractor with path sanitization, `lstat`-verified symlink-traversal defense, streaming byte-for-byte verification & self-healing on `skip_existing`, atomic `.lfspart` writes, and low-RAM footprint.

## 2. Historical Benchmark Progression

Measured on Linux x86-64 (1 vCPU Xeon) during optimization iterations (`alpha.2` → `alpha.5`), plus confirmed physical Android testing (`alpha.8`):

| Metric | `alpha.2` | `alpha.3` | `alpha.4` | `alpha.5+` (Flat Arena + Inline FP64 JIT) |
|---|---|---|---|---|
| Boot to Frame 1 (Xeon) | `6,055 ms` | `1,482 ms` | `895–1,039 ms` | `~810 ms` |
| Blackwood Rebuilding (Xeon) | `~480 s` | `~65 s` | `~30–35 s` | `~20.2 s` |
| Multi-car 100 Hz Physics `C_tick` (Xeon) | n/a | `19.6 ms` | `5.9–6.3 ms` | `1.84 ms` |
| Solo Race 100 Hz Physics `C_tick` (Xeon) | n/a | n/a | n/a | `0.54–0.59 ms` |
| C Helper Share in 3D `SIGPROF` (Xeon) | n/a | — | `58.1%` | `4.2%` |
| Physical Infinix X676C (Helio G99, Mali-G57 MC2, `854×480`) | — | — | `0.7–3.7 FPS` | **~40 FPS in-race** (confirmed on `alpha.8`) |

## 3. Linux Regression Test Commands

```bash
# Configure & build Linux test targets
ninja -C work/build/linux -j1 test_core test_nsis test_d3d9_modes test_shaders lfs_runner

# Run unit & subsystem regression suites
./work/build/linux/test_core                          # Flat Arena mode (11/11)
LFS_NO_FLAT_MEM=1 ./work/build/linux/test_core        # SoftMMU fallback parity (11/11)
./work/build/linux/test_nsis                          # NSIS extractor + security + self-heal
./work/build/linux/test_d3d9_modes                    # D3D9 modes & G16R16
EGL_PLATFORM=surfaceless ./work/build/linux/test_shaders  # 38/38 HLSL->GLSL shaders
```
