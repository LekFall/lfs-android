# Third-Party Licenses & Legal Audit

**LFS Android** is an independent, unofficial runtime and launcher project targeting **Live for Speed 0.7G**. It is **not** affiliated with, endorsed by, or supported by the developers of Live for Speed.

No copyrighted Live for Speed game binaries, textures, tracks, cars, or audio assets are included in this repository or in any built APK.

---

## 1. Original Project Code
- **Scope:** Original C/C++ runtime (`runtime/src/`, `runtime/include/`, `runtime/tests/`, `runtime/tools/`), Android JNI bridge (`android/app/src/main/cpp/`), build/patch scripts (`scripts/`), and original Android app code (`android/app/src/main/java/com/lfsandroid/`).
- **License:** GNU General Public License, Version 2 only (`GPL-2.0-only`) — see [LICENSE](LICENSE) and [COPYING.GPLv2](COPYING.GPLv2).
- This notice applies strictly to original LFS Android code and does **not** relicense any third-party component.

---

## 2. Third-Party Software Components

### 2.1 Unicorn Engine 2 (derived from QEMU / TCG)
- **Upstream repository:** https://github.com/unicorn-engine/unicorn
- **Pinned commit:** `e9c1c17f6df8f8f5da85ee80ad527452db5870ce`
- **License:** **GNU General Public License, Version 2 only (`GPL-2.0-only`)** as a combined emulator library — see [COPYING.GPLv2](COPYING.GPLv2).
  - Verified from upstream source files compiled into our ARM64 static libraries: `qemu/LICENSE` (*"The QEMU emulator as a whole is released under the GNU General Public License, version 2"*), `qemu/softmmu/memory.c` (pre-2012 code licensed under GPL version 2), `qemu/util/bitmap.c` (*"GNU General Public License, Version 2"*), and `unicorn/README.md` + `unicorn/COPYING`.
  - Public C headers (`include/unicorn/unicorn.h`) are LGPLv2, but the statically linked emulator engine (`libunicorn-static.a`, `libx86_64-softmmu.a`, `libunicorn-common.a`) is **GPL-2.0-only**.
- **Usage:** Statically linked into `liblfs_runtime.so` for x86-to-ARM64 dynamic binary translation (TCG JIT).
- **Modifications:** Reproducible build-time patches in [scripts/patch_unicorn.py](scripts/patch_unicorn.py) and [scripts/patch_unicorn_jit.py](scripts/patch_unicorn_jit.py).

### 2.2 LZMA SDK (`runtime/third_party/lzma/`)
- **Author:** Igor Pavlov
- **Files:** `7zTypes.h`, `Compiler.h`, `LzmaDec.c`, `LzmaDec.h`, `Precomp.h`
- **License:** Public Domain (`Igor Pavlov : Public domain` in file headers). **GPLv2-compatible.**

### 2.3 stb Single-File Libraries (`runtime/third_party/stb/`)
- **Author:** Sean Barrett and contributors
- **Files:** `stb_image.h`, `stb_image_write.h`, `stb_truetype.h`
- **License:** Dual-licensed MIT License / Public Domain (Unlicense). **GPLv2-compatible.**

### 2.4 Android NDK Runtime (`libc++_shared.so`) & System Libraries
- **System libraries:** `liblog`, `libandroid`, `libEGL`, `libGLESv3`, `libaaudio` — standard Android OS system libraries (GPLv2 §3 system library exception).
- **LLVM `libc++` (`libc++_shared.so`, Android NDK r26d `26.3.11579264`):** Licensed under **Apache License 2.0 WITH LLVM-exception** (`Apache-2.0 WITH LLVM-exception`). The LLVM Exception explicitly waives conflicting Apache-2.0 patent (§3) and indemnity (§9) provisions for combined works linked with GPLv2 software, making `libc++_shared.so` **GPLv2-compatible**.

### 2.5 AndroidX Libraries (Bundled in APK `classes.dex`)
- **Dependencies:** `androidx.core:core-ktx:1.12.0`, `androidx.appcompat:appcompat:1.6.1`, `androidx.documentfile:documentfile:1.0.1`
- **License:** **Apache License, Version 2.0 (`Apache-2.0`)** (no GPLv2/LLVM exception).

### 2.6 Kotlin Standard Library (Bundled in APK `classes.dex`)
- **Dependency:** `org.jetbrains.kotlin:kotlin-stdlib` (via Kotlin Gradle plugin)
- **License:** **Apache License, Version 2.0 (`Apache-2.0`)** (no GPLv2/LLVM exception).

---

## 3. Unresolved Binary Distribution Blocker (GPLv2-only vs Apache-2.0)

> **Status: BLOCKING FOR PUBLIC BINARY APK DISTRIBUTION**

Under official Free Software Foundation (FSF) license compatibility documentation:
1. **Apache-2.0 is incompatible with GPL-2.0-only** (`https://www.gnu.org/licenses/license-list.html#apache2`): Apache-2.0's patent termination (§3) and indemnification provisions constitute additional restrictions prohibited by GPLv2 §6. (Apache-2.0 is compatible with GPLv3, but Unicorn 2 / QEMU contains GPL-2.0-only code and cannot be upgraded to GPLv3.)
2. **JNI in-process linking creates a single combined work** (`https://www.gnu.org/licenses/gpl-faq.html#GPLAndPlugins`): `LfsNative` loads `liblfs_runtime.so` (which statically links GPL-2.0-only Unicorn 2) via `System.loadLibrary("lfs_runtime")` into the same process address space as the Kotlin/AndroidX UI.
3. **AndroidX and `kotlin-stdlib` are NOT Android OS system libraries:** Gradle bundles them directly inside the APK's `classes.dex`.
4. **No exception can be invented:** Because LFS Android does not hold copyright over Unicorn/QEMU, AndroidX, or Kotlin stdlib, no custom linking exception can waive this conflict.

### Concrete Path to Resolve Before Public Distribution
- **Recommended (legally clean single-process APK):** Rewrite the Android UI layer (`android/app/src/main/java/com/lfsandroid/`) in **pure Java** using only the Android Platform SDK (`android.app.Activity`, `android.app.AlertDialog`, `android.app.Notification.Builder`, `android.provider.DocumentsContract`), removing the Kotlin Gradle plugin (`kotlin-stdlib`) and all `androidx.*` dependencies from `classes.dex`. That eliminates every Apache-2.0 dependency from the APK, making the entire distributed binary cleanly **GPL-2.0-only** compliant.
- **Corresponding source code:** Whenever a legally compatible binary APK is distributed under GPLv2, it must be accompanied by the complete corresponding source archive (generated by [scripts/package_source_archive.sh](scripts/package_source_archive.sh)), including the pinned Unicorn 2 commit, all build-time patches, and build instructions.

---

## 4. Official Live for Speed Installer & Terms
- **Live for Speed** is © Scawen Roberts, Eric Bailey, and Victor van Vlaardingen.
- In `LFS_S3_7G_setup.exe` (`README.txt`), the DEMO content is provided free of charge, while locked S1/S2/S3 content requires a purchased license unlocked strictly through the original in-game mechanism. LFS Android never bypasses or modifies LFS licensing.
- The optional built-in downloader fetches `LFS_S3_7G_setup.exe` over HTTPS directly from `https://www.lfs.net/file_lfs.php?name=LFS_S3_7G_setup.exe` only when explicitly triggered by the user, and verifies exact size (`547,029,815` bytes) and SHA-256 (`95f5af14cc79d0a0b1452d5cd257755f912b73dc06417434954ea06889848662`) before extraction.
- Because `lfs.net` does not publish a formal API/hotlinking grant for third-party downloaders, builds can disable the built-in downloader at compile time via `-Plfs.enableAutoInstaller=false` while retaining full manual folder import (`IMPORT LFS FOLDER`).
