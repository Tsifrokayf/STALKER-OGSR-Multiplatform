#!/usr/bin/env bash
set -euo pipefail

# Build S.T.A.L.K.E.R. OGSR Engine natively for Linux (x86_64 Steam Deck / PC / PS4 Linux, or aarch64)
# Author: Tsifrokayf | Thanks: babasha, lesad710, OGSR Engine Team

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ARCH="$(uname -m)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build_linux_${ARCH}}"
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
JOBS="${JOBS:-$(nproc)}"
WITH_GNS="${OGSR_WITH_GNS:-OFF}"

echo "=== Configuring S.T.A.L.K.E.R. OGSR for Linux ($ARCH) ==="
cmake -S "$ROOT/ogsr_engine" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DOGSR_WITH_GNS="$WITH_GNS"

echo "=== Building xr_3da ($JOBS jobs) ==="
cmake --build "$BUILD_DIR" --target xr_3da -j "$JOBS"

echo "=== Packaging STALKER-OGSR-Linux-${ARCH}-Tsifrokayf.tar.gz ==="
PKG="$DIST_DIR/STALKER-OGSR-Linux-${ARCH}"
rm -rf "$PKG"
mkdir -p "$PKG/bin" "$PKG/overlay"

cp "$BUILD_DIR/xr_3da/xr_3da" "$PKG/bin/xr_3da"
chmod +x "$PKG/bin/xr_3da"
strip "$PKG/bin/xr_3da" 2>/dev/null || true

if [ -d "$ROOT/android_overlay" ]; then
    cp -R "$ROOT/android_overlay/"* "$PKG/overlay/"
fi

cat > "$PKG/run_ogsr.sh" <<'EOF'
#!/usr/bin/env bash
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
GAME_DIR="${OGSR_GAME_PATH:-$PWD}"

if [ ! -f "$GAME_DIR/fsgame.ltx" ] && [ -f "$DIR/fsgame.ltx" ]; then
    GAME_DIR="$DIR"
fi

# Sync required Vulkan SPIR-V shaders & RmlUi overlay into the game folder
if [ -d "$DIR/overlay/gamedata/shaders/vulkan" ]; then
    mkdir -p "$GAME_DIR/gamedata/shaders"
    cp -ru "$DIR/overlay/gamedata/shaders/vulkan" "$GAME_DIR/gamedata/shaders/" 2>/dev/null || \
        cp -R "$DIR/overlay/gamedata/shaders/vulkan" "$GAME_DIR/gamedata/shaders/"
fi
if [ -d "$DIR/overlay/gamedata/rml" ]; then
    mkdir -p "$GAME_DIR/gamedata"
    cp -ru "$DIR/overlay/gamedata/rml" "$GAME_DIR/gamedata/" 2>/dev/null || \
        cp -R "$DIR/overlay/gamedata/rml" "$GAME_DIR/gamedata/"
fi
if [ ! -f "$GAME_DIR/fsgame.ltx" ] && [ -f "$DIR/overlay/fsgame.ltx" ]; then
    cp "$DIR/overlay/fsgame.ltx" "$GAME_DIR/fsgame.ltx"
fi

cd "$GAME_DIR"
exec "$DIR/bin/xr_3da" "$@"
EOF
chmod +x "$PKG/run_ogsr.sh"

mkdir -p "$DIST_DIR"
ARCHIVE="$DIST_DIR/STALKER-OGSR-Linux-${ARCH}-Tsifrokayf.tar.gz"
tar -czf "$ARCHIVE" -C "$DIST_DIR" "STALKER-OGSR-Linux-${ARCH}"
ls -lh "$ARCHIVE"
