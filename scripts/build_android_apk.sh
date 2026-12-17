#!/usr/bin/env bash
# Reproducible Android ARM64 APK build script for LFS Android.
#
# Environment variables (all optional if standard paths are used):
#   ANDROID_HOME / ANDROID_SDK_ROOT  Path to Android SDK (requires platforms;android-34,
#                                    build-tools;34.0.0, cmake;3.22.1, ndk;26.3.11579264)
#   ANDROID_NDK_HOME                 Path to Android NDK r26d (26.3.11579264)
#   GRADLE_BIN                       Optional Gradle binary (defaults to android/gradlew)
#   BUILD_JOBS                       Ninja parallelism (defaults to 1 when RAM < 3 GB)
#   GRADLE_TASK                      Gradle assemble task (default: assembleDebug)
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PINNED_NDK_VERSION="26.3.11579264"

# 1. Locate Android SDK without hardcoding user-specific paths
ANDROID_SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
if [ -z "$ANDROID_SDK" ]; then
    for cand in "$HOME/Android/Sdk" "$HOME/android-sdk" "/opt/android-sdk"; do
        if [ -d "$cand" ]; then
            ANDROID_SDK="$cand"
            break
        fi
    done
fi
if [ -z "$ANDROID_SDK" ] || [ ! -d "$ANDROID_SDK" ]; then
    echo "ERROR: Android SDK not found. Set ANDROID_HOME or ANDROID_SDK_ROOT." >&2
    exit 1
fi

# 2. Locate pinned Android NDK
ANDROID_NDK="${ANDROID_NDK_HOME:-$ANDROID_SDK/ndk/$PINNED_NDK_VERSION}"
if [ ! -f "$ANDROID_NDK/build/cmake/android.toolchain.cmake" ]; then
    echo "ERROR: Android NDK $PINNED_NDK_VERSION not found at '$ANDROID_NDK'." >&2
    echo "Install it via: sdkmanager \"ndk;$PINNED_NDK_VERSION\" or set ANDROID_NDK_HOME." >&2
    exit 1
fi

# 3. Locate Gradle (prefer Gradle Wrapper in android/gradlew)
if [ -n "${GRADLE_BIN:-}" ]; then
    GRADLE_CMD="$GRADLE_BIN"
elif [ -x "$ROOT_DIR/android/gradlew" ]; then
    GRADLE_CMD="$ROOT_DIR/android/gradlew"
elif command -v gradle >/dev/null 2>&1; then
    GRADLE_CMD="$(command -v gradle)"
else
    echo "ERROR: Neither android/gradlew nor 'gradle' on PATH was found." >&2
    exit 1
fi

# 4. Choose safe parallelism for low-RAM machines
if [ -z "${BUILD_JOBS:-}" ]; then
    MEM_KB="$(awk '/MemTotal:/ {print $2}' /proc/meminfo 2>/dev/null || echo 0)"
    if [ "${MEM_KB:-0}" -lt 3000000 ]; then
        BUILD_JOBS=1
    else
        BUILD_JOBS="$(nproc 2>/dev/null || echo 2)"
    fi
fi

UNICORN_SRC="$ROOT_DIR/work/third_party/unicorn"
UNICORN_BUILD="$ROOT_DIR/work/build/unicorn-arm64"

# 5. Bootstrap and patch Unicorn 2 reproducibly
if [ ! -d "$UNICORN_SRC/qemu" ]; then
    "$ROOT_DIR/scripts/bootstrap_deps.sh"
else
    python3 "$ROOT_DIR/scripts/patch_unicorn.py"
fi

if [ ! -f "$UNICORN_BUILD/build.ninja" ]; then
    echo "=== Configuring Unicorn 2 (x86 guest -> ARM64 TCG JIT) for Android arm64-v8a ==="
    cmake -S "$UNICORN_SRC" -B "$UNICORN_BUILD" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a \
        -DANDROID_PLATFORM=android-26 \
        -DCMAKE_BUILD_TYPE=Release \
        -DUNICORN_ARCH=x86 \
        -DUNICORN_BUILD_TESTS=OFF \
        -DBUILD_SHARED_LIBS=OFF
fi

echo "=== Building/updating patched Unicorn 2 ARM64 static libraries (-j$BUILD_JOBS) ==="
ninja -C "$UNICORN_BUILD" -j"$BUILD_JOBS" unicorn
ls -lh "$UNICORN_BUILD"/*.a

echo "=== Building Android ARM64 APK ($GRADLE_CMD) ==="
export ANDROID_HOME="$ANDROID_SDK"
export ANDROID_SDK_ROOT="$ANDROID_SDK"
KEYSTORE_CHECK="${LFS_KEYSTORE_PATH:-$HOME/.android/debug.keystore}"
if [ -z "${GRADLE_TASK:-}" ]; then
    if [ -f "$KEYSTORE_CHECK" ]; then
        GRADLE_TASK="assembleRelease"
    else
        GRADLE_TASK="assembleDebug"
    fi
fi
cd "$ROOT_DIR/android"
"$GRADLE_CMD" --no-daemon "$GRADLE_TASK"

if [ "$GRADLE_TASK" = "assembleRelease" ]; then
    APK="$ROOT_DIR/android/app/build/outputs/apk/release/app-release-unsigned.apk"
    [ -f "$ROOT_DIR/android/app/build/outputs/apk/release/app-release.apk" ] && \
        APK="$ROOT_DIR/android/app/build/outputs/apk/release/app-release.apk"
else
    APK="$ROOT_DIR/android/app/build/outputs/apk/debug/app-debug.apk"
fi
ls -lh "$APK"
echo "=== APK READY: $APK ==="
