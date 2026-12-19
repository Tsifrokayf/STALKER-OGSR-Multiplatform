#!/usr/bin/env bash
set -euo pipefail

# Cross-compile S.T.A.L.K.E.R. OGSR Engine for Nintendo Switch (Horizon OS, .nro)
# Requires devkitPro / devkitA64 + switch-portlibs (libnx, switch-openal-soft, switch-mesa-nvk).
# Author: Tsifrokayf | Thanks: babasha, lesad710, OGSR Engine Team

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build_switch}"
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
JOBS="${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}"

export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
if [ ! -d "$DEVKITPRO/devkitA64" ]; then
    echo "ERROR: DEVKITPRO/devkitA64 not found at $DEVKITPRO."
    echo "Run inside the devkitpro/devkita64 Docker image or GitHub Actions CI."
    exit 1
fi

echo "=== Configuring S.T.A.L.K.E.R. OGSR for Nintendo Switch (.nro) ==="
cmake -S "$ROOT/ogsr_engine" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/ogsr_engine/cmake/toolchain-switch.cmake" \
    -DCMAKE_BUILD_TYPE=Release \
    -DOGSR_WITH_GNS=OFF

echo "=== Building xr_3da_nro ($JOBS jobs) ==="
cmake --build "$BUILD_DIR" --target xr_3da_nro -j "$JOBS"

echo "=== Packaging STALKER-OGSR-Switch-Tsifrokayf.zip ==="
STAGE="$BUILD_DIR/switch_stage"
rm -rf "$STAGE"
mkdir -p "$STAGE/switch/ogsr"

cp "$BUILD_DIR/xr_3da/ogsr.nro" "$STAGE/switch/ogsr/ogsr.nro"
if [ -d "$ROOT/android_overlay" ]; then
    cp -R "$ROOT/android_overlay/"* "$STAGE/switch/ogsr/"
fi

mkdir -p "$DIST_DIR"
ZIP="$DIST_DIR/STALKER-OGSR-Switch-Tsifrokayf.zip"
rm -f "$ZIP"
(cd "$STAGE" && zip -qry "$ZIP" switch)
ls -lh "$ZIP"
