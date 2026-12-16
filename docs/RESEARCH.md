# RESEARCH.md

Research log for the Live for Speed → Android port. Sources are cited; every claim marked
`[verified]` was checked against the artifact or source listed, `[assumption]` is unverified.

## 0. Server environment (2026-12-16) [verified]

| Resource | Value |
|---|---|
| CPU | 1 vCPU, Intel Xeon (Cascade Lake), KVM |
| RAM | 1.9 GiB (+2 GiB swap) |
| Disk | 59 GB, ~33 GB free |
| OS | Debian 12 (bookworm), Linux 6.1 |
| Network | outbound HTTP(S) available |
| Toolchain installed | gcc, clang, mingw-w64, cmake, ninja, OpenJDK 17, node 22, python 3.11 |
| Android SDK/NDK | not installed |

Consequence: builds are sequential and slow; ARM64 device performance cannot be measured
here. Anything performance-related is marked unverified until the owner tests on the
Helio G99.

## 1. Game artifacts [verified]

- Source: `https://www.lfs.net/file_lfs.php?name=LFS_S3_7G_setup.exe` (522 MB, NSIS).
  Extracted with `7z x`: 4005 files, 1.49 GiB. `LFS.exe` is 2,482,176 bytes.
- `dll/` ships `D3DX9_43.dll`, `D3DCompiler_43.dll`, `openvr_api.dll`, `LFSRiftVR.dll`,
  `LFSOpenVR.dll`.

## 2. LFS.exe static analysis [verified via pefile/capstone/objdump]

| Property | Value |
|---|---|
| Architecture | PE32 i386 (32-bit x86), not x64 |
| Image base | 0x400000, **no relocations** (fixed base, no ASLR) |
| Entry point | RVA 0x1633c4 |
| Sections | .text 0x185ad5 bytes; .data ~0xb1e5c8; .rsrc present |
| Load config | absent (no SafeSEH), no TLS, no debug directory |
| Subsystem version | 4.0 (old build conventions) |

### 2.1 Imported APIs (complete list in work/imports.txt)

| DLL | Count | Notable |
|---|---|---|
| KERNEL32 | 110 | threads (`CreateThread`, TLS), heap, file I/O, `CreateProcessA`, affinity mask |
| USER32 | 50 | window/message loop, clipboard, `SendInput`, `ToUnicode` |
| GDI32 | 16 | `BitBlt`, DIB bitmaps, `ExtTextOutA`, fonts (menus / text) |
| WS2_32 | 20 | Winsock (multiplayer, master server lookup) |
| IMM32 | 12 | IME (CJK text input) |
| WINMM | 3 | `timeGetTime`, `timeBeginPeriod` (timing) |
| ADVAPI32 | 3 | registry read |
| DSOUND | 2 | ordinals 2, 11 (DirectSoundCreate8 / CaptureEnumerate?) |
| DINPUT8 | 1 | `DirectInput8Create` |
| RPCRT4 | 2 | UUID helpers |
| SHELL32 | 1 | `ShellExecuteA` |

**No static Direct3D import**: D3D9 is loaded dynamically (`LoadLibrary("D3D9.dll")`,
`Direct3DCreate9`/`Direct3DCreate9Ex` resolved with GetProcAddress).

### 2.2 Graphics stack [verified via strings]

- Primary path: **Direct3D 9 / 9Ex** (`D3D9.dll`), with D3DX9_43 for texture loading
  (`D3DXCreateTextureFromFileExA`) and **runtime HLSL compilation** via
  `D3DXCompileShader` in `D3DCompiler_43.dll`.
- A **Direct3D 11** initialization path also exists (`Could not initialise Direct3D 11 device`).
- Shaders ship as plain HLSL text in `data/shaders/*.vsh|*.psh` (13 files: Car3, Interface,
  PostProcess, ShadowToWorld, Anaglyph, …), SM2/SM3 style, compiled at startup → shader
  source is available and could be precompiled/cached.
- GDI is used for 2D text drawing.

### 2.3 ISA mix [verified via capstone linear sweep of .text]

- **No SSE/MMX instructions found** in the swept region; x87 floating point is heavy
  (fld/fstp/fmul/fadd ≈ 15% of instructions).
- Consequence: the guest code is pre-SSE scalar code, which maps cleanly to ARM64 NEON/VFP.
  This is favorable for both dynamic and static translation.
- (Linear sweep reached 0x413c10 before desync; the remainder of .text needs recursive
  analysis. Counts are a lower bound.)

### 2.4 Threading / timing

- Uses `CreateThread`/`ResumeThread`, TLS, critical sections; strings mention a "master
  thread", a VR thread, and a frame limiter ("Limit in-game frame rate", "Max FPS").
- `timeGetTime` + `timeBeginPeriod` drives timing.

## 3. License / legal position [verified against https://www.lfs.net/agreement]

The EULA covers licensing of the game content and online unlock rules. It does not grant
redistribution rights for game assets. Working consequence for this project:

- We do **not** ship LFS assets in the APK. The APK is a runtime/launcher; the owner imports
  their own legally obtained LFS files.
- We do **not** modify or bypass the license/unlock system. The demo content runs unlicensed;
  licensed content requires the owner's account exactly as on Windows.
- Multiplayer and network protocol stay untouched at this stage.

## 4. Technology research

(see sections appended by the research workflow)
