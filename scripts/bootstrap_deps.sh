#!/usr/bin/env bash
# Reproducible dependency bootstrap for LFS Android.
# Fetches the pinned upstream Unicorn 2 commit and applies the project's
# performance & JIT patches (patch_unicorn.py + patch_unicorn_jit.py).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
UNICORN_REPO="https://github.com/unicorn-engine/unicorn.git"
UNICORN_COMMIT="e9c1c17f6df8f8f5da85ee80ad527452db5870ce"
UNICORN_DIR="${UNICORN_SRC:-$ROOT_DIR/work/third_party/unicorn}"

for cmd in git python3 cmake ninja; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "ERROR: Required tool '$cmd' not found on PATH." >&2
        exit 1
    fi
done

mkdir -p "$(dirname "$UNICORN_DIR")"

if [ ! -d "$UNICORN_DIR/.git" ]; then
    echo "=== Cloning Unicorn 2 ($UNICORN_COMMIT) into $UNICORN_DIR ==="
    git clone --no-checkout "$UNICORN_REPO" "$UNICORN_DIR"
    git -C "$UNICORN_DIR" checkout --detach "$UNICORN_COMMIT"
else
    CUR_HEAD="$(git -C "$UNICORN_DIR" rev-parse HEAD 2>/dev/null || true)"
    if [ "$CUR_HEAD" != "$UNICORN_COMMIT" ]; then
        echo "=== Updating Unicorn checkout to pinned commit $UNICORN_COMMIT (was $CUR_HEAD) ==="
        git -C "$UNICORN_DIR" fetch origin "$UNICORN_COMMIT" || true
        git -C "$UNICORN_DIR" checkout --force --detach "$UNICORN_COMMIT"
    else
        echo "=== Unicorn checkout already at pinned commit $UNICORN_COMMIT ==="
    fi
fi

echo "=== Applying Unicorn performance & JIT patches (Stage 1 + Stage 2) ==="
python3 "$ROOT_DIR/scripts/patch_unicorn.py"
echo "=== Dependencies ready ==="
