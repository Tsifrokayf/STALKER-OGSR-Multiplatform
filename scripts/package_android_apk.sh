#!/usr/bin/env bash
# Package OGSR Android ARM64 into a signed, 16KB-aligned APK (no Gradle/network required).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"

if [ -z "${JAVA_HOME:-}" ] || [ ! -x "${JAVA_HOME}/bin/javac" ]; then
    for cand in \
        "$HOME"/Library/Java/JavaVirtualMachines/temurin-17*/Contents/Home \
        "$HOME"/Library/Java/JavaVirtualMachines/*/Contents/Home \
        "/Applications/Android Studio.app/Contents/jbr/Contents/Home" \
        "/opt/homebrew/opt/openjdk@17" \
        "/opt/homebrew/opt/openjdk"; do
        if [ -x "$cand/bin/javac" ]; then
            export JAVA_HOME="$cand"
            break
        fi
    done
fi
if [ -n "${JAVA_HOME:-}" ]; then
    export PATH="$JAVA_HOME/bin:$PATH"
fi

if [ -n "${ANDROID_NDK_HOME:-}" ] && [ -d "$ANDROID_NDK_HOME" ]; then
    NDK="$ANDROID_NDK_HOME"
elif [ -d "$SDK/ndk/27.2.12479018" ]; then
    NDK="$SDK/ndk/27.2.12479018"
else
    NDK="$(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V | tail -n 1)"
fi

BT=""
for cand in "$SDK"/build-tools/36* "$SDK"/build-tools/35* "$SDK"/build-tools/34* "$SDK"/build-tools/*; do
    if [ -x "$cand/aapt2" ] && [ -x "$cand/d8" ] && [ -x "$cand/zipalign" ] && [ -x "$cand/apksigner" ]; then
        BT="$cand"
        break
    fi
done
if [ -z "$BT" ]; then
    echo "ERROR: Android SDK build-tools (aapt2/d8/zipalign/apksigner) not found in $SDK/build-tools" >&2
    exit 1
fi
PLATFORM_JAR="$SDK/platforms/android-34/android.jar"
if [ ! -f "$PLATFORM_JAR" ]; then
    PLATFORM_JAR="$(ls "$SDK"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -n 1)"
fi

HOST_OS="$(uname -s)"
if [ "$HOST_OS" = "Darwin" ]; then
    NDK_HOST="darwin-x86_64"
else
    NDK_HOST="linux-x86_64"
fi

BUILD_DIR="${OGSR_ANDROID_BUILD:-$ROOT_DIR/build_android}"
SDL2_DIR="${OGSR_SDL2_DIR:-$ROOT_DIR/android_deps/SDL2-2.30.11}"
ANDROID_SRC="$ROOT_DIR/android/src/main"
OVERLAY_SRC="$ROOT_DIR/android_overlay"
OUT_DIR="$ROOT_DIR/dist"
OUT_APK="$OUT_DIR/ogsr-android-arm64.apk"
KS="${OGSR_KEYSTORE:-$ROOT_DIR/android/tsifrokayf-ogsr.keystore}"
KS_PASS="${OGSR_KEYSTORE_PASS:-tsifrokayf_ogsr}"
KS_ALIAS="${OGSR_KEY_ALIAS:-tsifrokayf}"

LIBMAIN="$BUILD_DIR/xr_3da/libmain.so"
LIBSDL2="$BUILD_DIR/SDL2/libSDL2.so"
LIBCPP="$NDK/toolchains/llvm/prebuilt/$NDK_HOST/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so"
STRIP="$NDK/toolchains/llvm/prebuilt/$NDK_HOST/bin/llvm-strip"

for req in "$LIBMAIN" "$LIBSDL2" "$LIBCPP" "$PLATFORM_JAR"; do
    if [ ! -f "$req" ]; then
        echo "ERROR: Missing required build artifact: $req" >&2
        exit 1
    fi
done

echo "[apk] SDK=$SDK"
echo "[apk] Build-tools=$BT"
echo "[apk] Platform=$PLATFORM_JAR"

T="$BUILD_DIR/apk_stage"
rm -rf "$T"
mkdir -p "$T/res_flat" "$T/gen" "$T/classes" "$T/dex" "$T/assets/ogsr_overlay" "$T/pkg/lib/arm64-v8a"

echo "[apk] 1/6 Staging overlay assets (shaders, RmlUi, fonts, presets, fsgame.ltx)..."
cp -R "$OVERLAY_SRC/." "$T/assets/ogsr_overlay/"

echo "[apk] 2/6 Compiling Android resources & linking base APK..."
"$BT/aapt2" compile --dir "$ANDROID_SRC/res" -o "$T/res_flat/resources.zip"
"$BT/aapt2" link \
    -o "$T/base.apk" \
    --manifest "$ANDROID_SRC/AndroidManifest.xml" \
    -I "$PLATFORM_JAR" \
    -A "$T/assets" \
    --java "$T/gen" \
    --min-sdk-version 29 \
    --target-sdk-version 34 \
    "$T/res_flat/resources.zip"

echo "[apk] 3/6 Compiling Java sources (SDL2 + OGSR Launcher + Touch Controls)..."
JAVA_FILES=()
while IFS= read -r f; do JAVA_FILES+=("$f"); done < <(find "$SDL2_DIR/android-project/app/src/main/java" "$ANDROID_SRC/java" "$T/gen" -name '*.java')

javac -encoding UTF-8 -Xlint:-options -source 8 -target 8 \
    -classpath "$PLATFORM_JAR" \
    -d "$T/classes" \
    "${JAVA_FILES[@]}"

echo "[apk] 4/6 Dexing with d8..."
CLASS_FILES=()
while IFS= read -r f; do CLASS_FILES+=("$f"); done < <(find "$T/classes" -name '*.class')
"$BT/d8" --release --min-api 29 --lib "$PLATFORM_JAR" --output "$T/dex" "${CLASS_FILES[@]}"

echo "[apk] 5/6 Stripping and packaging arm64-v8a native libraries..."
cp "$LIBMAIN" "$T/pkg/lib/arm64-v8a/libmain.so"
cp "$LIBSDL2" "$T/pkg/lib/arm64-v8a/libSDL2.so"
cp "$LIBCPP"  "$T/pkg/lib/arm64-v8a/libc++_shared.so"
"$STRIP" --strip-unneeded "$T/pkg/lib/arm64-v8a/"*.so
cp "$T/dex/classes.dex" "$T/pkg/"

(cd "$T/pkg" && zip -q "$T/base.apk" classes.dex && zip -q -0 -r "$T/base.apk" lib)

echo "[apk] 6/6 Aligning (16 KB page alignment) and signing APK..."
"$BT/zipalign" -f -P 16 4 "$T/base.apk" "$T/aligned.apk"

if [ ! -f "$KS" ]; then
    keytool -genkeypair -keystore "$KS" -storepass "$KS_PASS" -keypass "$KS_PASS" \
        -alias "$KS_ALIAS" -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=Tsifrokayf, OU=OGSR Android Port (Thanks: babasha / lesad710 / OGSR), O=Tsifrokayf, C=RU" >/dev/null 2>&1
fi

mkdir -p "$OUT_DIR"
"$BT/apksigner" sign \
    --v2-signing-enabled true \
    --v3-signing-enabled true \
    --ks "$KS" \
    --ks-key-alias "$KS_ALIAS" \
    --ks-pass "pass:$KS_PASS" \
    --key-pass "pass:$KS_PASS" \
    --out "$OUT_APK" \
    "$T/aligned.apk"

"$BT/apksigner" verify --print-certs --verbose "$OUT_APK" | head -n 18
ls -lh "$OUT_APK"
echo "[apk] DONE: $OUT_APK"
