# Contributing to LFS Android

Contributions, bug reports, and device compatibility feedback are welcome.

## Development Environment (Linux)

- JDK 17
- Android SDK (`platforms;android-34`, `build-tools;34.0.0`, `cmake;3.22.1`)
- Android NDK r26d (`26.3.11579264`)
- `git`, `python3`, `cmake`, `ninja`, `pkg-config`, Mesa EGL/GLESv3 dev headers (for Linux host tests)

```bash
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/26.3.11579264"

# Clone pinned Unicorn 2 commit and apply Stage 1 + Stage 2 patches
./scripts/bootstrap_deps.sh

# Build ARM64 APK (uses Gradle Wrapper; defaults to debug if no release keystore is configured)
./scripts/build_android_apk.sh
```

The built-in `lfs.net` downloader is disabled by default (`lfs.enableAutoInstaller=false`). To enable it in a local test build:
```bash
cd android && ./gradlew --no-daemon -Plfs.enableAutoInstaller=true assembleDebug
```

## Running Native Regression Tests (Linux)

From the repository root, prepare the pinned patched Unicorn, build the host library, configure the runtime and generate synthetic NSIS test fixtures (no proprietary game files are needed for fixture generation):

```bash
./scripts/bootstrap_deps.sh
cmake -S work/third_party/unicorn -B work/build/unicorn-linux -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DUNICORN_ARCH=x86 \
  -DUNICORN_BUILD_TESTS=OFF -DBUILD_SHARED_LIBS=OFF
ninja -C work/build/unicorn-linux -j1 unicorn
cmake -S runtime -B work/build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release
python3 scripts/make_nsis_fixtures.py runtime/tests/data
ninja -C work/build/linux -j1 test_core test_nsis test_d3d9_modes test_shaders lfs_runner

./work/build/linux/test_core                            # Flat Arena mode
LFS_NO_FLAT_MEM=1 ./work/build/linux/test_core          # SoftMMU fallback parity
./work/build/linux/test_nsis                            # NSIS extractor & security tests
./work/build/linux/test_d3d9_modes                      # D3D9 modes & G16R16
EGL_PLATFORM=surfaceless ./work/build/linux/test_shaders
```

Some runtime/boot checks may require a legally obtained local LFS 0.7G installation. Never commit that installation. See [the release checklist](docs/RELEASE_CHECKLIST.md) for device testing and release verification.

## Pull Request Guidelines

- Keep changes focused and include regression tests for runtime/Win32/D3D9/installer fixes.
- **Never commit** copyrighted Live for Speed game binaries or assets (`.exe`, `.dll`, `.dds`, tracks, cars, audio), signing keystores, credentials, tokens, or personal diagnostic archives.
- Respect third-party license boundaries — see [LICENSE](LICENSE) and [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).

## Reporting Bugs

When opening a GitHub issue, please include:
1. Device model, SoC, GPU, Android version, and LFS Android build (`versionName` & `versionCode`).
2. Selected graphics profile (`Performance` / `Balanced` / `Quality`) and exact reproduction steps.
3. Relevant excerpts from the exported diagnostics archive (**Export Logs (.zip)**).
   - Automatic redaction removes known credential/account fields, but **always inspect the archive manually** and remove any remaining personal information before attaching it publicly.
