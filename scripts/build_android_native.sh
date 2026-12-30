#!/usr/bin/env bash
# Cross-compile OGSR Engine (libmain.so + libSDL2.so) for Android arm64-v8a on macOS/Linux.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
if [ -n "${ANDROID_NDK_HOME:-}" ] && [ -d "$ANDROID_NDK_HOME" ]; then
    NDK="$ANDROID_NDK_HOME"
elif [ -d "$SDK/ndk/27.2.12479018" ]; then
    NDK="$SDK/ndk/27.2.12479018"
else
    NDK="$(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V | tail -n 1)"
fi

if [ -z "${NDK:-}" ] || [ ! -f "$NDK/build/cmake/android.toolchain.cmake" ]; then
    echo "ERROR: Android NDK not found. Set ANDROID_NDK_HOME or install NDK in $SDK/ndk/." >&2
    exit 1
fi

API="${OGSR_ANDROID_API:-29}"
BUILD_TYPE="${OGSR_BUILD_TYPE:-Release}"
BUILD_DIR="${OGSR_ANDROID_BUILD:-$ROOT_DIR/build_android}"
SDL2_DIR="${OGSR_SDL2_DIR:-$ROOT_DIR/android_deps/SDL2-2.30.11}"
OPENAL_DIR="${OGSR_OPENAL_DIR:-$ROOT_DIR/android_deps/openal-soft-1.24.3}"
OBOE_DIR="${OGSR_OBOE_DIR:-$ROOT_DIR/android_deps/oboe-1.9.3}"
JOBS="${OGSR_ANDROID_JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)}"
TARGET="${1:-xr_3da}"

echo "[android-build] NDK=$NDK API=$API TYPE=$BUILD_TYPE JOBS=$JOBS TARGET=$TARGET"

if [ ! -f "$BUILD_DIR/build.ninja" ]; then
    OBOE_ARGS=()
    if [ -f "$OBOE_DIR/CMakeLists.txt" ]; then
        OBOE_ARGS+=("-DOGSR_OBOE_DIR=$OBOE_DIR")
    fi
    cmake -S "$ROOT_DIR/ogsr_engine" -B "$BUILD_DIR" -G Ninja \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a \
        -DANDROID_PLATFORM="android-$API" \
        -DANDROID_STL=c++_shared \
        -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
        -DOGSR_SDL2_DIR="$SDL2_DIR" \
        -DOGSR_OPENAL_DIR="$OPENAL_DIR" \
        "${OBOE_ARGS[@]}"
fi

ninja -C "$BUILD_DIR" -j "$JOBS" "$TARGET"
