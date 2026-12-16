#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ANDROID_SDK="${ANDROID_HOME:-/home/debian/android-sdk}"
ANDROID_NDK="${ANDROID_NDK_HOME:-$ANDROID_SDK/ndk/26.3.11579264}"
GRADLE_BIN="${GRADLE_BIN:-/home/debian/gradle-8.5/bin/gradle}"
UNICORN_SRC="$ROOT_DIR/work/third_party/unicorn"
UNICORN_BUILD="$ROOT_DIR/work/build/unicorn-arm64"

python3 "$ROOT_DIR/scripts/patch_unicorn.py"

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
echo "=== Building/updating patched Unicorn 2 ARM64 static libraries ==="
ninja -C "$UNICORN_BUILD" -j1 unicorn

ls -lh "$UNICORN_BUILD"/*.a

echo "=== Building Android ARM64 APK ==="
export ANDROID_HOME="$ANDROID_SDK"
export ANDROID_SDK_ROOT="$ANDROID_SDK"
cd "$ROOT_DIR/android"
"$GRADLE_BIN" --no-daemon assembleDebug

APK="$ROOT_DIR/android/app/build/outputs/apk/debug/app-debug.apk"
ls -lh "$APK"
echo "=== APK READY: $APK ==="
