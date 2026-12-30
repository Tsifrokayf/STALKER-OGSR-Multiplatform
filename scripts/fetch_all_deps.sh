#!/usr/bin/env bash
set -euo pipefail

# Fetch external build dependencies for Android / iOS builds (keeps repo clean & lightweight)
# Usage: bash scripts/fetch_all_deps.sh [android|ios|all]

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MODE="${1:-all}"

SDL2_VER="2.30.11"
OPENAL_VER="1.24.3"
OBOE_VER="1.9.3"
MOLTENVK_VER="1.4.2"

fetch_sdl_openal() {
    local dst="$1"
    mkdir -p "$dst"
    if [ ! -d "$dst/SDL2-$SDL2_VER" ]; then
        echo "Downloading SDL2 $SDL2_VER..."
        curl -fL "https://github.com/libsdl-org/SDL/releases/download/release-${SDL2_VER}/SDL2-${SDL2_VER}.tar.gz" \
            -o "$dst/SDL2-${SDL2_VER}.tar.gz"
        tar -xzf "$dst/SDL2-${SDL2_VER}.tar.gz" -C "$dst"
        rm -f "$dst/SDL2-${SDL2_VER}.tar.gz"
    fi
    if [ ! -d "$dst/openal-soft-$OPENAL_VER" ]; then
        echo "Downloading OpenAL Soft $OPENAL_VER..."
        curl -fL "https://github.com/kcat/openal-soft/archive/refs/tags/${OPENAL_VER}.tar.gz" \
            -o "$dst/openal-soft-${OPENAL_VER}.tar.gz"
        tar -xzf "$dst/openal-soft-${OPENAL_VER}.tar.gz" -C "$dst"
        rm -f "$dst/openal-soft-${OPENAL_VER}.tar.gz"
    fi
}

fetch_oboe_android() {
    local dst="$1"
    mkdir -p "$dst"
    if [ ! -d "$dst/oboe-$OBOE_VER" ]; then
        echo "Downloading Google Oboe $OBOE_VER..."
        curl -fL "https://github.com/google/oboe/archive/refs/tags/${OBOE_VER}.tar.gz" \
            -o "$dst/oboe-${OBOE_VER}.tar.gz"
        tar -xzf "$dst/oboe-${OBOE_VER}.tar.gz" -C "$dst"
        rm -f "$dst/oboe-${OBOE_VER}.tar.gz"
    fi
}

fetch_moltenvk_ios() {
    local dst="$ROOT/ios_deps"
    mkdir -p "$dst"
    if [ ! -f "$dst/libMoltenVK-ios-arm64.a" ]; then
        echo "Downloading MoltenVK v${MOLTENVK_VER} (ios-arm64 static)..."
        curl -fL "https://github.com/KhronosGroup/MoltenVK/releases/download/v${MOLTENVK_VER}/MoltenVK-ios.tar" \
            -o "$dst/MoltenVK-ios.tar"
        mkdir -p "$dst/MoltenVK_extract"
        tar -xf "$dst/MoltenVK-ios.tar" -C "$dst/MoltenVK_extract"
        rm -f "$dst/MoltenVK-ios.tar"

        local found_lib
        found_lib="$(find "$dst/MoltenVK_extract" -path "*ios-arm64*" -name "libMoltenVK.a" | head -n 1)"
        if [ -z "$found_lib" ]; then
            echo "ERROR: libMoltenVK.a for ios-arm64 not found in release tarball!"
            exit 1
        fi
        cp "$found_lib" "$dst/libMoltenVK-ios-arm64.a"
        mkdir -p "$dst/MoltenVK/include"
        local found_inc
        found_inc="$(find "$dst/MoltenVK_extract" -type d -name "vulkan" | head -n 1)"
        if [ -n "$found_inc" ]; then
            cp -R "$found_inc" "$dst/MoltenVK/include/"
        fi
        rm -rf "$dst/MoltenVK_extract"
        ls -lh "$dst/libMoltenVK-ios-arm64.a"
    fi
}

case "$MODE" in
    android)
        fetch_sdl_openal "$ROOT/android_deps"
        fetch_oboe_android "$ROOT/android_deps"
        ;;
    ios)
        if [ ! -d "$ROOT/android_deps/SDL2-$SDL2_VER" ] || [ ! -d "$ROOT/android_deps/openal-soft-$OPENAL_VER" ]; then
            fetch_sdl_openal "$ROOT/ios_deps"
        fi
        fetch_moltenvk_ios
        ;;
    all)
        fetch_sdl_openal "$ROOT/android_deps"
        fetch_oboe_android "$ROOT/android_deps"
        fetch_moltenvk_ios
        ;;
    *)
        echo "Usage: $0 [android|ios|all]"
        exit 1
        ;;
esac
echo "Done fetching dependencies ($MODE)."
