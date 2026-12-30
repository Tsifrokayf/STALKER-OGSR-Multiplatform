#!/usr/bin/env bash
# Fetch all 3rd-party C/C++ dependencies required to build OGSR Android (arm64-v8a).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC_3P="$ROOT_DIR/3rd_party/Src"
ANDROID_DEPS="$ROOT_DIR/android_deps"

mkdir -p "$ANDROID_DEPS"

clone_if_missing() {
    local url="$1"
    local ref="$2"
    local dest="$3"
    local sentinel="${4:-.git}"

    if [ -e "$dest/$sentinel" ]; then
        echo "[deps] OK (cached): $dest"
        return 0
    fi
    echo "[deps] Cloning $url ($ref) -> $dest"
    rm -rf "$dest"
    mkdir -p "$(dirname "$dest")"
    git clone --branch "$ref" --depth 1 "$url" "$dest"
}

clone_if_missing "https://github.com/cameron314/concurrentqueue.git" "master" \
    "$SRC_3P/concurrentqueue/concurrentqueue" "concurrentqueue.h"

clone_if_missing "https://github.com/AgentD/squashfs-tools-ng.git" "master" \
    "$SRC_3P/libsquashfs/squashfs-tools-ng" "include/sqfs/super.h"

clone_if_missing "https://github.com/lz4/lz4.git" "dev" \
    "$SRC_3P/lz4/lz4" "lib/lz4.c"

clone_if_missing "https://github.com/facebook/zstd.git" "dev" \
    "$SRC_3P/zstd/zstd" "lib/zstd.h"

if [ ! -e "$SRC_3P/mimalloc/mimalloc/CMakeLists.txt" ]; then
    clone_if_missing "https://github.com/microsoft/mimalloc.git" "dev2" \
        "$SRC_3P/mimalloc/mimalloc" "CMakeLists.txt"
    PATCH_FILE="$SRC_3P/mimalloc/patches/0001-guarded-usable-size-without-padding.patch"
    if [ -f "$PATCH_FILE" ]; then
        echo "[deps] Applying mimalloc patch..."
        git -C "$SRC_3P/mimalloc/mimalloc" apply "$PATCH_FILE" || echo "[deps] Note: mimalloc patch already applied or superseded upstream"
    fi
else
    echo "[deps] OK (cached): $SRC_3P/mimalloc/mimalloc"
fi

clone_if_missing "https://github.com/tzcnt/cpputils.git" "main" \
    "$SRC_3P/cpputils/cpputils" "include"

clone_if_missing "https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git" "master" \
    "$SRC_3P/VulkanMemoryAllocator/VulkanMemoryAllocator" "include/vk_mem_alloc.h"

clone_if_missing "https://github.com/zeux/meshoptimizer.git" "v1.2" \
    "$SRC_3P/meshoptimizer" "src/clusterizer.cpp"

clone_if_missing "https://github.com/freetype/freetype.git" "VER-2-13-3" \
    "$SRC_3P/freetype" "CMakeLists.txt"

clone_if_missing "https://github.com/mikke89/RmlUi.git" "6.2" \
    "$SRC_3P/RmlUi" "CMakeLists.txt"

clone_if_missing "https://github.com/libsdl-org/SDL.git" "release-2.30.11" \
    "$ANDROID_DEPS/SDL2-2.30.11" "CMakeLists.txt"

clone_if_missing "https://github.com/kcat/openal-soft.git" "1.24.3" \
    "$ANDROID_DEPS/openal-soft-1.24.3" "CMakeLists.txt"

clone_if_missing "https://github.com/google/oboe.git" "1.9.3" \
    "$ANDROID_DEPS/oboe-1.9.3" "CMakeLists.txt"

echo "[deps] All Android dependencies ready."
