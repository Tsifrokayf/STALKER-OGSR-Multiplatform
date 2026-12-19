#!/usr/bin/env bash
# End-to-end Android ARM64 build for S.T.A.L.K.E.R. OGSR (deps -> native engine -> signed APK).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

bash "$ROOT_DIR/scripts/fetch_android_deps.sh"
bash "$ROOT_DIR/scripts/build_android_native.sh" xr_3da
bash "$ROOT_DIR/scripts/package_android_apk.sh"
