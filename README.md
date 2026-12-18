<p align="center">
  <img src="logo.png" alt="LFS Android" width="160">
</p>

<p align="center">
  <a href="https://github.com/LekFall/lfs-android/releases/download/v1.0.0-alpha/lfs-android-v1.0.0-alpha-arm64.apk">
    <img src="https://img.shields.io/badge/DOWNLOAD-APK-9CF33D?style=for-the-badge&amp;logo=android&amp;logoColor=white&amp;labelColor=20252B" alt="DOWNLOAD APK" width="300">
  </a>
  <br>
  <sub>Android 8.0+ · ARM64 · 4.3 MiB · Alpha</sub>
</p>

# LFS Android

An unofficial native ARM64 Android runtime and launcher for the original **Live for Speed 0.7G** (`LFS.exe`).

LFS Android runs the unmodified PC build of Live for Speed 0.7G directly on Android ARM64 devices using a modified Unicorn 2 TCG JIT, a custom Win32 / DirectInput8 / DirectSound8 compatibility layer, and a Direct3D 9 to OpenGL ES 3.x translator — with touch racing controls, AAudio low-latency sound, and background session suspend/resume.

## Download

Pre-release builds and complete corresponding source archives are available on the [GitHub Releases](https://github.com/LekFall/lfs-android/releases) page:

- **Latest pre-release:** [`v1.0.0-alpha`](https://github.com/LekFall/lfs-android/releases/tag/v1.0.0-alpha) (build 14, `lfs-android-v1.0.0-alpha-arm64.apk`)
- Verify integrity with the accompanying `.sha256` checksum file.
- Full corresponding source code (including pinned Unicorn 2 and patches) is attached to each release.

> No copyrighted Live for Speed game files are bundled in the APK or this repository.

> **Build 14 testing status:** Winsock cleanup, RGB565 texture uploads, framebuffer copying and EGL surface recovery were improved. Blackwood rendering and driving were tested on Linux/Mesa. The released Android APK still needs on-device verification; the FPS reported below is from earlier alpha builds.

## Features

- **Unmodified Live for Speed 0.7G:** Runs the original `LFS.exe` and its original 100 Hz simulation loop.
- **No-root PC folder import:** Import your legally obtained Live for Speed 0.7G folder (`LFS.exe` + `data/`) directly through Android Storage Access Framework (SAF).
- **Mobile-ready racing controls:** Touch steering wheel, analog slider, gyroscope/tilt steering, or left/right buttons; progressive throttle, brake, optional clutch, handbrake, automatic or manual paddle shifting, automatic Menu ↔ Driving HUD switching, on-screen text input, and physical gamepad support.
- **Three graphics profiles:** Auto-selected based on GPU tier, RAM, and CPU capabilities, with manual override:
  - **Performance:** `640×480` (for entry-level and older ARM64 devices)
  - **Balanced:** `854×480` (recommended for mid-range devices such as Helio G99 / Mali-G57)
  - **Quality:** `1280×720` (full detail and full-resolution DDS textures for high-end devices)
- **Background suspend & resume:** Switch to other apps or lock the screen during single-player sessions and return to your race without restarting `LFS.exe` or waiting for track rebuilding (while Android keeps the process alive).
- **Sanitized diagnostics export:** One-tap `.zip` export with automatic redaction of known credentials/player names/emails/private IPs alongside runtime logs, GPU info, `cfg.txt`, and crash traces.

## Requirements

- **Architecture:** 64-bit ARM (`arm64-v8a`) Android device
- **OS:** Android 8.0 (API 26) or newer
- **Graphics:** OpenGL ES 3.0+ GPU (Mali, Adreno, Xclipse, PowerVR, etc.)
- **RAM:** 4 GB minimum recommended (6 GB+ recommended for Quality 720p)
- **Storage:** ~1.6 GB free for imported Live for Speed 0.7G files

> **Tested hardware:** Developer-reported performance of approximately **40–50 FPS** in single-player driving on a limited track configuration on an **Infinix X676C** (MediaTek Helio G99, Mali-G57 MC2, Android 12) at `854×480` (Balanced), across alpha builds. This is an informal observation, not a standardized benchmark. Compatibility and performance are not guaranteed across other devices, larger or open track configurations, bikes/vehicle mods, AI grids, or online multiplayer.

## Installation

1. Install **Live for Speed 0.7G** on a PC from [lfs.net](https://www.lfs.net/) and copy the LFS folder (containing `LFS.exe` and `data/`) to your Android device.
2. Download and install `lfs-android-v1.0.0-alpha-arm64.apk`.
3. Open **LFS Android**, tap **IMPORT LFS FOLDER**, and select your copied LFS folder.
4. Choose your graphics profile and steering style, then tap **DRIVE NOW**.

When upgrading an existing alpha installation, install the new APK over the old one; do not uninstall or clear app data first. Back up important game files and settings before updating.

> **Note on automatic download:** The optional in-app `lfs.net` installer downloader is preserved in source code (with SHA-256 verification) but disabled in public builds (`lfs.enableAutoInstaller=false`) pending clarification of automated download terms with the Live for Speed developers.

See [docs/IMPORT_AND_DIAGNOSTICS.md](docs/IMPORT_AND_DIAGNOSTICS.md) for detailed instructions on profiles, controls, background mode, and log export.

## Known limitations

- **Legacy game version:** This runtime targets LFS 0.7G, which is no longer officially supported by the game developers. It does not support current 0.8-series clients or guarantee compatibility with current online servers.
- **Online multiplayer and license activation are currently experimental and may not work.** While Winsock2 event handling has been fixed and live communication with `master.lfs.net` verified on Linux, full license activation and online racing have not yet been confirmed on physical Android hardware.
- **Background multiplayer:** Switching away from the app destroys the Android rendering surface; active online connections may time out or disconnect when fully backgrounded.
- **OS process termination:** Background resume preserves your race only while Android keeps the app process alive; if Android terminates the process under heavy memory pressure, `LFS.exe` will cold-start on the next launch.
- **Alpha software:** Visual glitches, driver-specific OpenGL ES issues, or performance dips on large AI grids, open track configurations, or vehicle mods may occur.
- **Diagnostics privacy:** Exported archives automatically redact known passwords, player/account names, emails, and non-loopback IPs, but you should still inspect them manually and remove any remaining personal information before sharing publicly.
- **Alpha signing key:** Current `1.0.0-alpha` builds (`versionCode 14`, `android:debuggable="false"`) use the project's machine-generated alpha keystore (`SHA-256: 7742752f...`) to preserve in-place upgrades and imported game data for existing alpha testers. See [docs/IMPORT_AND_DIAGNOSTICS.md](docs/IMPORT_AND_DIAGNOSTICS.md#7-building--signing-notes) for details.

## Building

### Prerequisites (Linux)
- JDK 17
- Android SDK (`platforms;android-34`, `build-tools;34.0.0`, `cmake;3.22.1`)
- Android NDK r26d (`26.3.11579264`)
- `git`, `python3`, `cmake`, `ninja`

### Build the ARM64 APK
```bash
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/26.3.11579264"

# Fetches pinned Unicorn 2 commit and applies JIT/performance patches
./scripts/bootstrap_deps.sh

# Builds patched ARM64 Unicorn static libraries and the pure-Java Android APK
./scripts/build_android_apk.sh
```

The published build 14 was assembled using Android SDK/NDK tooling directly because Gradle was restricted in the build environment. The standard Gradle build path above remains the intended developer workflow; byte-for-byte reproduction of build 14 has not been independently established. Local builds use your own signing key and cannot necessarily update the distributed APK in place.

Technical architecture, JIT optimization notes, and Linux test commands are documented in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/RESEARCH.md](docs/RESEARCH.md).

## Contributing & Bug Reports

Pull requests, [device testing reports](https://github.com/LekFall/lfs-android/issues/new?template=device-compatibility.md), and [bug reports](https://github.com/LekFall/lfs-android/issues/new?template=bug-report.md) are welcome. See the [release verification checklist](docs/RELEASE_CHECKLIST.md) for what has and has not been validated. See [CONTRIBUTING.md](CONTRIBUTING.md) for local build setup, Linux regression tests, PR guidelines, and privacy tips before sharing diagnostics.

## Legal & licensing

- **Independent project:** LFS Android is an unofficial community project and is not affiliated with, endorsed by, or associated with the developers of Live for Speed.
- **Live for Speed:** Live for Speed is © Scawen Roberts, Eric Bailey, and Victor van Vlaardingen. All game assets and binaries remain the property of their respective owners and are subject to the official Live for Speed licence. No original game files are included in this repository or APK.
- **Open-source license (`GPL-2.0-only`):** Original project code is licensed under **GNU GPLv2-only** (see [LICENSE](LICENSE) and [COPYING.GPLv2](COPYING.GPLv2)). The Android UI is implemented in pure Java against the Android Platform SDK with **zero Kotlin stdlib and zero AndroidX dependencies**, linking only GPLv2-compatible components: patched **Unicorn 2 / QEMU TCG** (`GPL-2.0-only`), **LZMA SDK** (`Public Domain`), **stb** (`MIT / Unlicense`), and Android NDK `libc++_shared` (`Apache-2.0 WITH LLVM-exception`). Full component attributions are listed in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
