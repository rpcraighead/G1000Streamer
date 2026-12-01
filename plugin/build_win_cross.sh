#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

CXX="/usr/bin/x86_64-w64-mingw32-g++-posix"
if [ ! -x "$CXX" ]; then
    echo "ERROR: $CXX not found (install g++-mingw-w64-x86-64-posix)." >&2
    exit 1
fi

SDK_DIR="$SCRIPT_DIR/SDK"
if [ ! -f "$SDK_DIR/CHeaders/XPLM/XPLMDisplay.h" ]; then
    echo "ERROR: X-Plane 12 SDK not found in $SDK_DIR/" >&2
    echo "Download XPSDK411 from https://developer.x-plane.com/sdk/plugin-sdk-downloads/" >&2
    exit 1
fi

XPLM_LIB="$SDK_DIR/Libraries/Win/XPLM_64.lib"
if [ ! -f "$XPLM_LIB" ]; then
    echo "ERROR: Windows SDK import library not found at $XPLM_LIB" >&2
    exit 1
fi

OUT_DIR="$SCRIPT_DIR/dist/G1000Streamer/64"
mkdir -p "$OUT_DIR"

"$CXX" \
    -O2 -std=c++17 -shared -Wall -Wextra \
    -DIBM=1 -DAPL=0 -DLIN=0 -DG1000_USE_STB=1 -DNOMINMAX -D_WIN32_WINNT=0x0601 \
    -DXPLM200=1 -DXPLM210=1 -DXPLM300=1 -DXPLM301=1 -DXPLM303=1 -DXPLM400=1 -DXPLM410=1 \
    -I"$SDK_DIR/CHeaders/XPLM" \
    -I"$SDK_DIR/CHeaders/Widgets" \
    -I"$SCRIPT_DIR/third_party" \
    "$SCRIPT_DIR/src/G1000Streamer.cpp" \
    "$XPLM_LIB" \
    -static -static-libgcc -static-libstdc++ \
    -lopengl32 -lws2_32 \
    -o "$OUT_DIR/win.xpl"

cp "$SCRIPT_DIR/config.ini" "$SCRIPT_DIR/dist/G1000Streamer/config.ini"

echo ""
echo "BUILD SUCCEEDED: $OUT_DIR/win.xpl"
echo "Copy $SCRIPT_DIR/dist/G1000Streamer/ to <X-Plane 12>\\Resources\\plugins\\ on your Windows Sim PC."
