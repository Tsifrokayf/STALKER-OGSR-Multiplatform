#!/usr/bin/env bash
set -euo pipefail

# Cross-compile S.T.A.L.K.E.R. OGSR Engine for iOS / iPadOS (arm64, MoltenVK)
# Produces an unsigned .ipa ready for AltStore / SideStore / TrollStore / Sideloadly.
# Author: Tsifrokayf | Thanks: babasha, lesad710, OGSR Engine Team

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build_ios}"
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
DEPS_DIR="${DEPS_DIR:-$ROOT/ios_deps}"
JOBS="${JOBS:-$(sysctl -n hw.ncpu)}"

BREW_PREFIX="${BREW_PREFIX:-$(brew --prefix 2>/dev/null || echo /opt/homebrew)}"

# Reuse android_deps SDL2 & OpenAL Soft source trees if present, otherwise ios_deps
if [ -z "${OGSR_SDL2_DIR:-}" ]; then
    if [ -d "$ROOT/android_deps/SDL2-2.30.11" ]; then
        OGSR_SDL2_DIR="$ROOT/android_deps/SDL2-2.30.11"
    else
        OGSR_SDL2_DIR="$DEPS_DIR/SDL2-2.30.11"
    fi
fi
if [ -z "${OGSR_OPENAL_DIR:-}" ]; then
    if [ -d "$ROOT/android_deps/openal-soft-1.24.3" ]; then
        OGSR_OPENAL_DIR="$ROOT/android_deps/openal-soft-1.24.3"
    else
        OGSR_OPENAL_DIR="$DEPS_DIR/openal-soft-1.24.3"
    fi
fi

# Vulkan headers: Homebrew vulkan-headers or MoltenVK package
VULKAN_INC="${OGSR_VULKAN_INCLUDE_DIR:-}"
if [ -z "$VULKAN_INC" ]; then
    if [ -f "$BREW_PREFIX/opt/vulkan-headers/include/vulkan/vulkan.h" ]; then
        VULKAN_INC="$BREW_PREFIX/opt/vulkan-headers/include"
    elif [ -f "$DEPS_DIR/MoltenVK/include/vulkan/vulkan.h" ]; then
        VULKAN_INC="$DEPS_DIR/MoltenVK/include"
    fi
fi

# MoltenVK ios-arm64 static library
MOLTENVK_LIB="${OGSR_MOLTENVK_LIB:-}"
if [ -z "$MOLTENVK_LIB" ]; then
    for cand in \
        "$DEPS_DIR/MoltenVK/MoltenVK/static/MoltenVK.xcframework/ios-arm64/libMoltenVK.a" \
        "$DEPS_DIR/MoltenVK/MoltenVK.xcframework/ios-arm64/libMoltenVK.a" \
        "$DEPS_DIR/libMoltenVK-ios-arm64.a"; do
        if [ -f "$cand" ]; then
            MOLTENVK_LIB="$cand"
            break
        fi
    done
fi

if [ ! -d "$OGSR_SDL2_DIR" ] || [ ! -d "$OGSR_OPENAL_DIR" ] || [ ! -f "$MOLTENVK_LIB" ] || [ ! -f "$VULKAN_INC/vulkan/vulkan.h" ]; then
    echo "ERROR: Missing iOS dependencies."
    echo "  OGSR_SDL2_DIR=$OGSR_SDL2_DIR"
    echo "  OGSR_OPENAL_DIR=$OGSR_OPENAL_DIR"
    echo "  OGSR_MOLTENVK_LIB=${MOLTENVK_LIB:-<missing>}"
    echo "  OGSR_VULKAN_INCLUDE_DIR=${VULKAN_INC:-<missing>}"
    echo "Run: bash scripts/fetch_all_deps.sh ios"
    exit 1
fi

echo "=== Configuring S.T.A.L.K.E.R. OGSR for iOS / iPadOS (arm64, MoltenVK) ==="
cmake -S "$ROOT/ogsr_engine" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/ogsr_engine/cmake/toolchain-ios.cmake" \
    -DCMAKE_BUILD_TYPE=Release \
    -DOGSR_SDL2_DIR="$OGSR_SDL2_DIR" \
    -DOGSR_OPENAL_DIR="$OGSR_OPENAL_DIR" \
    -DOGSR_MOLTENVK_LIB="$MOLTENVK_LIB" \
    -DOGSR_VULKAN_INCLUDE_DIR="$VULKAN_INC" \
    -DOGSR_WITH_GNS=OFF \
    -DOGSR_DISABLE_LUAJIT_JIT=ON

echo "=== Building xr_3da for iOS arm64 ($JOBS jobs) ==="
cmake --build "$BUILD_DIR" --target xr_3da -j "$JOBS"

echo "=== Packaging unsigned STALKER-OGSR-iOS-arm64-unsigned-Tsifrokayf.ipa ==="
STAGE="$BUILD_DIR/ipa_stage"
APP="$STAGE/Payload/STALKER-OGSR.app"
rm -rf "$STAGE"
mkdir -p "$APP/overlay"

if [ -f "$BUILD_DIR/xr_3da/xr_3da.app/xr_3da" ]; then
    cp "$BUILD_DIR/xr_3da/xr_3da.app/xr_3da" "$APP/STALKER-OGSR"
else
    cp "$BUILD_DIR/xr_3da/xr_3da" "$APP/STALKER-OGSR"
fi
chmod +x "$APP/STALKER-OGSR"

# Bundle SPIR-V shaders & RmlUi touch overlay (auto-synced to Documents/ on first launch)
if [ -d "$ROOT/android_overlay" ]; then
    cp -R "$ROOT/android_overlay/"* "$APP/overlay/"
fi

# Generate iOS app icons from our radiation logo
ICON_SRC="$ROOT/android/src/main/res/mipmap-xxxhdpi/ic_launcher.png"
if [ -f "$ICON_SRC" ] && command -v sips >/dev/null 2>&1; then
    sips -z 120 120 "$ICON_SRC" --out "$APP/AppIcon60x60@2x.png" >/dev/null 2>&1 || true
    sips -z 180 180 "$ICON_SRC" --out "$APP/AppIcon60x60@3x.png" >/dev/null 2>&1 || true
    sips -z 152 152 "$ICON_SRC" --out "$APP/AppIcon76x76@2x.png" >/dev/null 2>&1 || true
    sips -z 167 167 "$ICON_SRC" --out "$APP/AppIcon83.5x83.5@2x.png" >/dev/null 2>&1 || true
fi

cat > "$APP/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>S.T.A.L.K.E.R. OGSR</string>
    <key>CFBundleDisplayName</key>
    <string>S.T.A.L.K.E.R. OGSR</string>
    <key>CFBundleIdentifier</key>
    <string>com.tsifrokayf.ogsr.ios</string>
    <key>CFBundleVersion</key>
    <string>2.0.30</string>
    <key>CFBundleShortVersionString</key>
    <string>2.0-alpha30</string>
    <key>CFBundleExecutable</key>
    <string>STALKER-OGSR</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleSupportedPlatforms</key>
    <array>
        <string>iPhoneOS</string>
    </array>
    <key>MinimumOSVersion</key>
    <string>16.4</string>
    <key>LSRequiresIPhoneOS</key>
    <true/>
    <key>UIRequiredDeviceCapabilities</key>
    <array>
        <string>arm64</string>
        <string>metal</string>
    </array>
    <key>UIStatusBarHidden</key>
    <true/>
    <key>UIRequiresFullScreen</key>
    <true/>
    <key>UISupportedInterfaceOrientations</key>
    <array>
        <string>UIInterfaceOrientationLandscapeLeft</string>
        <string>UIInterfaceOrientationLandscapeRight</string>
    </array>
    <key>UISupportedInterfaceOrientations~ipad</key>
    <array>
        <string>UIInterfaceOrientationLandscapeLeft</string>
        <string>UIInterfaceOrientationLandscapeRight</string>
    </array>
    <key>UIFileSharingEnabled</key>
    <true/>
    <key>LSSupportsOpeningDocumentsInPlace</key>
    <true/>
    <key>CFBundleIcons</key>
    <dict>
        <key>CFBundlePrimaryIcon</key>
        <dict>
            <key>CFBundleIconFiles</key>
            <array>
                <string>AppIcon60x60</string>
            </array>
        </dict>
    </dict>
    <key>CFBundleIcons~ipad</key>
    <dict>
        <key>CFBundlePrimaryIcon</key>
        <dict>
            <key>CFBundleIconFiles</key>
            <array>
                <string>AppIcon60x60</string>
                <string>AppIcon76x76</string>
                <string>AppIcon83.5x83.5</string>
            </array>
        </dict>
    </dict>
    <key>GCSupportedGameControllers</key>
    <array>
        <dict>
            <key>ProfileName</key>
            <string>ExtendedGamepad</string>
        </dict>
    </array>
    <key>NSHumanReadableCopyright</key>
    <string>Port by Tsifrokayf. Thanks: babasha, lesad710, OGSR Engine Team.</string>
</dict>
</plist>
EOF

# Convert Info.plist to binary plist (preferred by iOS / TrollStore / AltStore)
plutil -convert binary1 "$APP/Info.plist" 2>/dev/null || true

mkdir -p "$DIST_DIR"
IPA="$DIST_DIR/STALKER-OGSR-iOS-arm64-unsigned-Tsifrokayf.ipa"
rm -f "$IPA"
(cd "$STAGE" && zip -qry "$IPA" Payload)

echo "=== iOS build complete ==="
ls -lh "$IPA"
file "$APP/STALKER-OGSR"
otool -L "$APP/STALKER-OGSR"
