# Third-Party Licenses & Legal Notices

**LFS Android** is an independent, unofficial runtime and launcher project. It is **not** affiliated with, endorsed by, or supported by the developers of Live for Speed.

No copyrighted Live for Speed game binaries, textures, tracks, cars, or audio assets are included in this repository or in any released APK.

---

## Third-Party Software Components

### 1. Unicorn Engine 2 (derived from QEMU / TCG)
- **Upstream repository:** https://github.com/unicorn-engine/unicorn
- **Pinned commit:** `e9c1c17f6df8f8f5da85ee80ad527452db5870ce`
- **License:** GNU General Public License, Version 2 (GPLv2) — see [COPYING.GPLv2](COPYING.GPLv2).
- **Usage:** Statically linked into `liblfs_runtime.so` for x86-to-ARM64 dynamic binary translation (TCG JIT).
- **Modifications:** Reproducible source patches applied at build time via `scripts/patch_unicorn.py` and `scripts/patch_unicorn_jit.py` (W^X non-executable store fast path, 2048-entry SoftMMU TLB, hardware FP64 x87 acceleration, flat 4 GiB arena fast path, cross-page TB chaining, fast `REP MOVS/STOS`).
- **Source & redistribution notice:** Because `liblfs_runtime.so` statically links GPLv2 code, any binary distribution of `liblfs_runtime.so` / APK must comply with GPLv2 source-availability and notice obligations, including providing the complete corresponding source code and build patches.

### 2. LZMA SDK (`runtime/third_party/lzma/`)
- **Author:** Igor Pavlov
- **Files:** `7zTypes.h`, `Compiler.h`, `LzmaDec.c`, `LzmaDec.h`, `Precomp.h`
- **License:** Public Domain (as stated in the file headers: `Igor Pavlov : Public domain`).
- **Usage:** Streaming solid-LZMA decompression in the native ARM64 NSIS installer extractor (`runtime/src/nsis_extract.cpp`).

### 3. stb Single-File Libraries (`runtime/third_party/stb/`)
- **Author:** Sean Barrett and contributors
- **Files:** `stb_image.h`, `stb_image_write.h`, `stb_truetype.h`
- **License:** Dual-licensed under MIT License or Public Domain (Unlicense).
- **Usage:** Image decoding/encoding and TrueType font rasterization for Win32 GDI32 font emulation.

### 4. AndroidX & Kotlin Standard Library
- **Dependencies:** `androidx.core:core-ktx:1.12.0`, `androidx.appcompat:appcompat:1.6.1`, `androidx.documentfile:documentfile:1.0.1`, Kotlin standard library (JetBrains).
- **License:** Apache License, Version 2.0.
- **Usage:** Android launcher UI, SAF folder import, compatibility helpers.

### 5. Android NDK System Libraries
- **Libraries:** `liblog`, `libandroid`, `libEGL`, `libGLESv3`, `libaaudio`, `libc++_shared`.
- **License:** Apache License 2.0 / LLVM Exception / Android System Libraries.

---

## Important Licensing & Distribution Notes

1. **GPLv2 & Apache-2.0 interaction:** The native library `liblfs_runtime.so` statically links Unicorn 2 / QEMU TCG (GPLv2) alongside Public Domain / MIT libraries (LZMA SDK, stb) and Android NDK system libraries. The Android Java/Kotlin UI layer depends on AndroidX (Apache-2.0) and loads `liblfs_runtime.so` via JNI. Because the FSF considers Apache-2.0 incompatible with GPLv2-only, maintainers should review GPLv2 compliance (including full corresponding source availability and whether an AndroidX/GPLv2 boundary or license exception is acceptable for their distribution channel) before making public binary distributions.
2. **Official Live for Speed installer download:** Live for Speed is © Scawen Roberts, Eric Bailey, and Victor van Vlaardingen. The built-in downloader fetches the free official Windows installer directly from `https://www.lfs.net/file_lfs.php?name=LFS_S3_7G_setup.exe` only when initiated by the user, and unpacks it locally on the device. Users may also import an existing PC installation via **Import LFS Folder**. Because `lfs.net` does not publish a formal automated-downloader API license, maintainers should verify acceptability with the Live for Speed developers before wide public distribution.
