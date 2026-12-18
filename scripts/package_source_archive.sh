#!/usr/bin/env bash
# Packages the complete corresponding source archive for a release build,
# including the cleaned Git repository snapshot, pinned Unicorn 2 upstream source
# (commit e9c1c17f6df8f8f5da85ee80ad527452db5870ce), patch scripts, licenses, and
# build instructions — excluding all proprietary LFS files, build outputs, and keys.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${1:-v1.0.0-alpha}"
OUT_DIR="${2:-$ROOT_DIR/work/release/$VERSION}"
UNICORN_DIR="$ROOT_DIR/work/third_party/unicorn"
UNICORN_COMMIT="e9c1c17f6df8f8f5da85ee80ad527452db5870ce"

if [ ! -d "$UNICORN_DIR/.git" ]; then
    echo "ERROR: Unicorn checkout not found at $UNICORN_DIR. Run ./scripts/bootstrap_deps.sh first." >&2
    exit 1
fi

mkdir -p "$OUT_DIR"
STAGE="$(mktemp -d /tmp/lfs_src_pkg.XXXXXX)"
trap 'rm -rf "$STAGE"' EXIT

PKG_NAME="lfs-android-${VERSION}-corresponding-source"
PKG_ROOT="$STAGE/$PKG_NAME"
mkdir -p "$PKG_ROOT"

echo "=== Exporting clean git HEAD snapshot ==="
git -C "$ROOT_DIR" archive --format=tar HEAD | tar -xf - -C "$PKG_ROOT"

echo "=== Exporting clean pinned upstream Unicorn 2 ($UNICORN_COMMIT) ==="
mkdir -p "$PKG_ROOT/work/third_party/unicorn"
git -C "$UNICORN_DIR" archive --format=tar "$UNICORN_COMMIT" | tar -xf - -C "$PKG_ROOT/work/third_party/unicorn"

# Sanity check: ensure no proprietary LFS files, keystores, or .git metadata slipped in
if find "$PKG_ROOT" -type f \( -iname '*.exe' -o -iname '*.dll' -o -iname '*.dds' -o -iname '*.keystore' -o -iname '*.jks' -o -iname '*.apk' \) | grep -q .; then
    echo "ERROR: Prohibited file found in corresponding source staging directory!" >&2
    exit 1
fi

cat <<EOF > "$PKG_ROOT/BUILD_FROM_SOURCE.txt"
LFS Android ${VERSION} — Complete Corresponding Source Archive
==============================================================

Commit: $(git -C "$ROOT_DIR" rev-parse HEAD)
Pinned Unicorn 2 commit: ${UNICORN_COMMIT} (included clean in work/third_party/unicorn/)

Prerequisites (Linux):
  - JDK 17, git, python3, cmake, ninja
  - Android SDK (platforms;android-34, build-tools;34.0.0, cmake;3.22.1)
  - Android NDK r26d (26.3.11579264)

Build steps:
  export ANDROID_HOME=/path/to/android-sdk
  export ANDROID_NDK_HOME="\$ANDROID_HOME/ndk/26.3.11579264"
  python3 scripts/patch_unicorn.py
  ./scripts/build_android_apk.sh

The built-in lfs.net downloader is disabled by default (lfs.enableAutoInstaller=false).
To enable it in a local test build:
  cd android && ./gradlew --no-daemon -Plfs.enableAutoInstaller=true assembleDebug

See LICENSE, COPYING.GPLv2, and THIRD_PARTY_LICENSES.md for licensing details.
EOF

ARCHIVE="$OUT_DIR/${PKG_NAME}.tar.gz"
tar -C "$STAGE" -czf "$ARCHIVE" "$PKG_NAME"
(cd "$OUT_DIR" && sha256sum "${PKG_NAME}.tar.gz" > "${PKG_NAME}.tar.gz.sha256")
ls -lh "$ARCHIVE"
cat "${ARCHIVE}.sha256"
