# STATUS.md

Updated: 2026-12-17 01:55 +07

## Done
- **Core Native C++20 Runtime (`runtime/`)** built and verified on Linux x86_64 & Android ARM64:
  - `GuestMemory`: 32-bit virtual arena with 1 GB demand-paged heap (`MAP_NORESERVE`), `O(log N)` coalescing best-fit allocator (16-byte and 4KB page-aligned reuse + top `heap_bump_` reclamation), proper `VirtualAlloc(MEM_COMMIT)` on reserved regions, and strict W^X PE mapping (`R|X` code, `R|W` data/heap).
  - `UnicornCpuContext` + **Reproducible Unicorn 2.0.1 Performance Patch (`scripts/patch_unicorn.py`)**:
    - Fixed upstream Unicorn 2.0.1 `cputlb.c` bug where `cpu_physical_memory_is_clean() == true` permanently set `TLB_NOTDIRTY` on every writable page, forcing every single guest memory store (`PUSH`/`CALL`/`MOV [mem]`) onto the slow C path (`store_helper` -> `notdirty_write` -> `page_collection_lock` -> `g_tree_new_full`/`malloc`/`free`, ~83% CPU overhead!).
    - Raised default SoftMMU TLB size from 256 to 2048 entries (`CPU_TLB_DYN_DEFAULT_BITS = 11`).
    - Result: **~7.4x faster Blackwood `Rebuilding`** (`~480s -> ~60s` on 1-vCPU Xeon) and **~4x faster boot to Frame 1** (`6055ms -> 1482ms`).
  - `pe_loader`: loads unmodified `LFS.exe` (0.7G) at `0x00400000` with **220/220 static imports resolved (0 stubbed)**.
  - Win32 shims (`KERNEL32`, `USER32`, `GDI32` with `stb_truetype` glyph rasterization, `WINMM`, `WS2_32` POSIX sockets, `ADVAPI32`, `IMM32`, `RPCRT4`, `SHELL32`).
  - **HLSL SM2/SM3 → GLSL ES 3.00 compiler** (`hlsl_to_glsl.cpp`): **38/38 real LFS shader entry points & macro variants** (including runtime integer `HIGHLIGHT_EXP`/`HIGHLIGHT_MUL` float promotion) compile cleanly on Mesa OpenGL ES 3.2 (`test_shaders`).
  - **Native D3D9 → OpenGL ES 3.2 backend** (`d3d9_gles3.cpp` + `d3dx9.cpp`): COM vtables + `QueryInterface` + `IDirect3DQuery9` (`EventQueries`), DDS (DXT1/DXT3/DXT5 + uncompressed) + `stb_image`, Mali-G57 dirty-state caching, and **disk-backed GLES 3.0 binary program cache** (`glGetProgramBinary`/`glProgramBinary` in `<cache_dir>/shaders/`).
  - **DirectInput8** (`dinput8.cpp`): `LFS Android Touch Wheel` detected by `LFS.exe` with **5 analog axes** (`Added 5 axes` verified on Infinix X676C).
  - **DirectSound8** (`dsound8.cpp`): `IDirectSoundBuffer8` `QueryInterface` + refcounting + 44.1 kHz stereo PCM software mixer with frequency pitch shifting.
- **Full 3D Scene Verification (`v0.1.0-alpha.3`)**:
  - Unmodified `LFS.exe` completed full Blackwood `Rebuilding` (47,305 objects, 3 LODs, 40 meshes), initialized `DirectSound8`, and rendered **pixel-accurate 3D Blackwood + two glossy reflective Formula BMW race cars** (`frame_3d_001.png`, 699 programmable shader draws, 0 shader errors, 0 `EventQueries` warnings).
- **Real Hardware Validation (Infinix X676C / Helio G99 / Mali-G57 MC2 / Android 12)**:
  - `v0.1.0-alpha.2` verified on physical Infinix X676C: EGL 1.4 / OpenGL ES 3.2 (`Mali-G57 MC2`, `GL_MAX_TEXTURE_SIZE=16383`), 220/220 imports, 6 D3D9 modes, `Added 5 axes`, reached `Rebuilding` (>1024 frames, clean EXIT).
  - `v0.1.0-alpha.3` integrates the `cputlb.c` W^X fast-path store fix, 2048-entry TLB, `VirtualAlloc`/1GB heap fix, `IDirectSoundBuffer8::QueryInterface` fix, `IDirect3DQuery9`, integer macro GLSL fix, and disk shader binary cache.

## Next Engineering Priorities
1. **On-Device Helio G99 3D Gameplay & Driving Validation (`v0.1.0-alpha.3`)**:
   - Measure real Mali-G57 MC2 3D FPS, AAudio engine/tire sound output, and touch steering/pedal ergonomics on Infinix X676C.
2. **Further CPU Speedup (x87 FP64 & ARM64 Hot-Block JIT)**:
   - Hardware IEEE-754 FP64 x87 acceleration in `fpu_helper.c` (~15–20% of remaining CPU time, even higher during 100 Hz physics) and optional AArch64 hot-block JIT if needed for locked 60 FPS on Helio G99.
3. **UI / Menu / Track Switching Polish**:
   - Full interactive touch navigation through LFS menus into Single Player / Hotlap / AI race driving and HUD tuning.
