#!/usr/bin/env bash
set -euo pipefail

# Build S.T.A.L.K.E.R. OGSR Engine natively for macOS (Apple Silicon / arm64, MoltenVK)
# Author: Tsifrokayf | Thanks: babasha, lesad710, OGSR Engine Team

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build_macos}"
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
JOBS="${JOBS:-$(sysctl -n hw.ncpu)}"
ARCH="$(uname -m)"

BREW_PREFIX="${BREW_PREFIX:-$(brew --prefix 2>/dev/null || echo /opt/homebrew)}"
PREFIX_PATH="$BREW_PREFIX/opt/sdl2;$BREW_PREFIX/opt/openal-soft;$BREW_PREFIX/opt/vulkan-loader;$BREW_PREFIX/opt/vulkan-headers;$BREW_PREFIX/opt/molten-vk"

echo "=== Configuring S.T.A.L.K.E.R. OGSR for macOS ($ARCH) ==="
cmake -S "$ROOT/ogsr_engine" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=13.3 \
    -DCMAKE_PREFIX_PATH="$PREFIX_PATH" \
    -DVulkan_INCLUDE_DIR="$BREW_PREFIX/opt/vulkan-headers/include" \
    -DVulkan_LIBRARY="$BREW_PREFIX/opt/vulkan-loader/lib/libvulkan.1.dylib" \
    -DOGSR_WITH_GNS=OFF \
    -DOGSR_DISABLE_LUAJIT_JIT=ON

echo "=== Building xr_3da ($JOBS jobs) ==="
cmake --build "$BUILD_DIR" --target xr_3da -j "$JOBS"

echo "=== Packaging standalone STALKER-OGSR.app ==="
APP="$DIST_DIR/STALKER-OGSR.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" \
         "$APP/Contents/Frameworks" \
         "$APP/Contents/Resources/vulkan/icd.d" \
         "$APP/Contents/Resources/overlay"

cp "$BUILD_DIR/xr_3da/xr_3da" "$APP/Contents/MacOS/xr_3da_bin"
chmod +x "$APP/Contents/MacOS/xr_3da_bin"

# Bundle runtime dylibs (MoltenVK, Vulkan loader, SDL2 + SDL3 if sdl2-compat, OpenAL Soft)
cp -L "$BREW_PREFIX/opt/vulkan-loader/lib/libvulkan.1.dylib" "$APP/Contents/Frameworks/"
cp -L "$BREW_PREFIX/opt/molten-vk/lib/libMoltenVK.dylib" "$APP/Contents/Frameworks/"
cp -L "$BREW_PREFIX/opt/sdl2/lib/libSDL2-2.0.0.dylib" "$APP/Contents/Frameworks/"
cp -L "$BREW_PREFIX/opt/openal-soft/lib/libopenal.1.dylib" "$APP/Contents/Frameworks/"
if [ -f "$BREW_PREFIX/opt/sdl3/lib/libSDL3.0.dylib" ]; then
    cp -L "$BREW_PREFIX/opt/sdl3/lib/libSDL3.0.dylib" "$APP/Contents/Frameworks/"
fi

chmod u+w "$APP/Contents/Frameworks/"*.dylib

# Rewrite install names so the .app runs on any Mac without Homebrew
install_name_tool -id "@rpath/libvulkan.1.dylib" "$APP/Contents/Frameworks/libvulkan.1.dylib"
install_name_tool -id "@rpath/libMoltenVK.dylib" "$APP/Contents/Frameworks/libMoltenVK.dylib"
install_name_tool -id "@rpath/libSDL2-2.0.0.dylib" "$APP/Contents/Frameworks/libSDL2-2.0.0.dylib"
install_name_tool -id "@rpath/libopenal.1.dylib" "$APP/Contents/Frameworks/libopenal.1.dylib"
if [ -f "$APP/Contents/Frameworks/libSDL3.0.dylib" ]; then
    install_name_tool -id "@rpath/libSDL3.0.dylib" "$APP/Contents/Frameworks/libSDL3.0.dylib"
fi

# Update executable references to @rpath
install_name_tool -add_rpath "@executable_path/../Frameworks" "$APP/Contents/MacOS/xr_3da_bin" 2>/dev/null || true
for dep in $(otool -L "$APP/Contents/MacOS/xr_3da_bin" | awk 'NR>1 {print $1}' | grep -E "^(/opt/homebrew|/usr/local)"); do
    base="$(basename "$dep")"
    if [ -f "$APP/Contents/Frameworks/$base" ]; then
        install_name_tool -change "$dep" "@rpath/$base" "$APP/Contents/MacOS/xr_3da_bin"
    fi
done

# MoltenVK ICD manifest pointing to the bundled libMoltenVK.dylib
cat > "$APP/Contents/Resources/vulkan/icd.d/MoltenVK_icd.json" <<'EOF'
{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "../../../Frameworks/libMoltenVK.dylib",
        "api_version": "1.3.0",
        "is_portability_driver": true
    }
}
EOF

# Copy precompiled SPIR-V shaders and RmlUi overlay
if [ -d "$ROOT/android_overlay" ]; then
    cp -R "$ROOT/android_overlay/"* "$APP/Contents/Resources/overlay/"
fi

# Launcher script inside .app/Contents/MacOS/STALKER-OGSR
cat > "$APP/Contents/MacOS/STALKER-OGSR" <<'EOF'
#!/usr/bin/env bash
set -e
MACOS_DIR="$(cd "$(dirname "$0")" && pwd)"
RES_DIR="$MACOS_DIR/../Resources"
FW_DIR="$MACOS_DIR/../Frameworks"

export VK_ICD_FILENAMES="$RES_DIR/vulkan/icd.d/MoltenVK_icd.json"
export VK_DRIVER_FILES="$RES_DIR/vulkan/icd.d/MoltenVK_icd.json"
export DYLD_FALLBACK_LIBRARY_PATH="$FW_DIR:${DYLD_FALLBACK_LIBRARY_PATH:-}"
if [ -f "$FW_DIR/libSDL3.0.dylib" ]; then
    export SDL2COMPAT_SDL3_PATH="$FW_DIR/libSDL3.0.dylib"
fi

# Locate game directory: OGSR_GAME_PATH > directory next to .app > ~/STALKER-OGSR
if [ -n "${OGSR_GAME_PATH:-}" ] && [ -d "$OGSR_GAME_PATH" ]; then
    GAME_DIR="$OGSR_GAME_PATH"
else
    APP_PARENT="$(cd "$MACOS_DIR/../../.." && pwd)"
    if [ -f "$APP_PARENT/fsgame.ltx" ] || [ -f "$APP_PARENT/gamedata.db0" ]; then
        GAME_DIR="$APP_PARENT"
    else
        GAME_DIR="$HOME/STALKER-OGSR"
        mkdir -p "$GAME_DIR"
    fi
fi

# Sync required Vulkan SPIR-V shaders & RmlUi overlay (never overwriting user fsgame.ltx)
if [ -d "$RES_DIR/overlay/gamedata" ]; then
    mkdir -p "$GAME_DIR/gamedata"
    cp -Rn "$RES_DIR/overlay/gamedata/"* "$GAME_DIR/gamedata/" 2>/dev/null || true
    # Always keep engine shaders & RmlUi in sync
    if [ -d "$RES_DIR/overlay/gamedata/shaders/vulkan" ]; then
        mkdir -p "$GAME_DIR/gamedata/shaders"
        cp -R "$RES_DIR/overlay/gamedata/shaders/vulkan" "$GAME_DIR/gamedata/shaders/"
    fi
    if [ -d "$RES_DIR/overlay/gamedata/rml" ]; then
        cp -R "$RES_DIR/overlay/gamedata/rml" "$GAME_DIR/gamedata/"
    fi
fi
if [ ! -f "$GAME_DIR/fsgame.ltx" ] && [ -f "$RES_DIR/overlay/fsgame.ltx" ]; then
    cp "$RES_DIR/overlay/fsgame.ltx" "$GAME_DIR/fsgame.ltx"
fi

cd "$GAME_DIR"
exec "$MACOS_DIR/xr_3da_bin" "$@"
EOF
chmod +x "$APP/Contents/MacOS/STALKER-OGSR"

# Generate AppIcon.icns from Android ic_launcher if sips/iconutil available
ICON_SRC="$ROOT/android/src/main/res/mipmap-xxxhdpi/ic_launcher.png"
if [ -f "$ICON_SRC" ] && command -v iconutil >/dev/null 2>&1; then
    ICONSET="$BUILD_DIR/AppIcon.iconset"
    rm -rf "$ICONSET"
    mkdir -p "$ICONSET"
    for sz in 16 32 128 256 512; do
        sips -z $sz $sz "$ICON_SRC" --out "$ICONSET/icon_${sz}x${sz}.png" >/dev/null 2>&1 || true
        dbl=$((sz * 2))
        sips -z $dbl $dbl "$ICON_SRC" --out "$ICONSET/icon_${sz}x${sz}@2x.png" >/dev/null 2>&1 || true
    done
    iconutil -c icns "$ICONSET" -o "$APP/Contents/Resources/AppIcon.icns" || true
fi

cat > "$APP/Contents/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>S.T.A.L.K.E.R. OGSR</string>
    <key>CFBundleDisplayName</key>
    <string>S.T.A.L.K.E.R. OGSR</string>
    <key>CFBundleIdentifier</key>
    <string>com.tsifrokayf.ogsr.macos</string>
    <key>CFBundleVersion</key>
    <string>2.0.30</string>
    <key>CFBundleShortVersionString</key>
    <string>2.0-alpha30</string>
    <key>CFBundleExecutable</key>
    <string>STALKER-OGSR</string>
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.3</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSHumanReadableCopyright</key>
    <string>Port by Tsifrokayf. Thanks: babasha, lesad710, OGSR Engine Team.</string>
</dict>
</plist>
EOF

# Ad-hoc sign so macOS Gatekeeper / Apple Silicon executes cleanly
codesign --force --deep --sign - "$APP" || true

mkdir -p "$DIST_DIR"
ARCHIVE="$DIST_DIR/STALKER-OGSR-macOS-${ARCH}-Tsifrokayf.tar.gz"
tar -czf "$ARCHIVE" -C "$DIST_DIR" "STALKER-OGSR.app"

echo "=== macOS build complete ==="
ls -lh "$ARCHIVE"
otool -L "$APP/Contents/MacOS/xr_3da_bin"
