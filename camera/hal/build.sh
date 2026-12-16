#!/usr/bin/env bash
# Build the box camera HAL and droidcrate's gralloc wrapper for arm64 Android 15.
# Needs the NDK and a checkout of the Android 15 camera AIDL (see DROIDCRATE_AIDL_SRC).
# Both outputs are stripped and committed, so users never need the NDK.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-/opt/homebrew/share/android-ndk}}"
AIDL_SRC="${DROIDCRATE_AIDL_SRC:-/tmp/droidcrate-cf/aidl-src/interfaces}"
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
AIDL="$SDK/build-tools/36.0.0/aidl"
BINDER_INC="$SDK/platforms/android-37.0/optional/libbinder_ndk_cpp"
OUT="${DROIDCRATE_HAL_OUT:-/tmp/droidcrate-cf/hal-build}"

[[ -x "$NDK/ndk-build" ]] || { echo "NDK not found at $NDK" >&2; exit 1; }
[[ -d "$AIDL_SRC/camera/device/aidl" ]] || { echo "camera AIDL not found at $AIDL_SRC" >&2; exit 1; }
[[ -x "$AIDL" ]] || { echo "aidl not found at $AIDL" >&2; exit 1; }

PREBUILT="$NDK/toolchains/llvm/prebuilt/darwin-x86_64"
CXX="$PREBUILT/bin/aarch64-linux-android35-clang++"
GEN="$OUT/gen"
rm -rf "$GEN"
mkdir -p "$GEN"

python3 - "$AIDL_SRC" "$OUT/aidl.list" <<'PY'
import os, sys
src, dest = sys.argv[1], sys.argv[2]
roots = [
    "camera/provider/aidl", "camera/device/aidl", "camera/common/aidl",
    "camera/metadata/aidl", "common/aidl", "common/fmq/aidl", "graphics/common/aidl",
]
files = []
for rel in roots:
    base = os.path.join(src, rel)
    for dirpath, _, names in os.walk(base):
        if "/aidl_api/" in dirpath + "/":
            continue
        for name in names:
            if name.endswith(".aidl"):
                files.append(os.path.join(dirpath, name))
open(dest, "w").write("\n".join(files) + "\n")
print(len(files), "aidl files")
PY

# shellcheck disable=SC2046
"$AIDL" --lang=ndk --structured -o "$GEN" -h "$GEN" \
  -I "$AIDL_SRC/camera/provider/aidl" \
  -I "$AIDL_SRC/camera/device/aidl" \
  -I "$AIDL_SRC/camera/common/aidl" \
  -I "$AIDL_SRC/camera/metadata/aidl" \
  -I "$AIDL_SRC/common/aidl" \
  -I "$AIDL_SRC/common/fmq/aidl" \
  -I "$AIDL_SRC/graphics/common/aidl" \
  --stability vintf --version 3 \
  $(cat "$OUT/aidl.list")

mapfile_srcs() {
  python3 - "$GEN" <<'PY'
import os, sys
root = sys.argv[1]
for dirpath, _, names in os.walk(root):
    for name in names:
        if name.endswith(".cpp"):
            print(os.path.join(dirpath, name))
PY
}

"$CXX" -std=c++17 -fPIC -O2 -Wall -Wextra -Wno-unused-parameter \
  -I"$GEN" -I"$BINDER_INC" \
  -static-libstdc++ \
  -Wl,-z,max-page-size=16384 \
  -o "$ROOT/droidcrate-camera" \
  "$ROOT/droidcrate_camera.cpp" $(mapfile_srcs) \
  -lbinder_ndk -llog -landroid -ldl
"$PREBUILT/bin/llvm-strip" --strip-all "$ROOT/droidcrate-camera"   # ~2.4 MB -> ~0.5 MB; this copy ships in git
chmod +x "$ROOT/droidcrate-camera"
echo "built $ROOT/droidcrate-camera"

# gralloc wrapper: plain C with no C++ runtime, so it loads in every process's sphal namespace
"$PREBUILT/bin/aarch64-linux-android35-clang" -std=c11 -shared -fPIC -O2 -Wall -Wextra -Wno-unused-parameter \
  -fvisibility=hidden -Wl,-soname,gralloc.droidcrate.so -Wl,-z,max-page-size=16384 \
  -o "$ROOT/droidcrate-gralloc.so" "$ROOT/dc_gralloc.c" -llog
"$PREBUILT/bin/llvm-strip" --strip-all "$ROOT/droidcrate-gralloc.so"
chmod 644 "$ROOT/droidcrate-gralloc.so"
echo "built $ROOT/droidcrate-gralloc.so"
