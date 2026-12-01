#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

if [ ! -f "$SCRIPT_DIR/SDK/CHeaders/XPLM/XPLMDisplay.h" ]; then
    echo "ERROR: X-Plane 12 SDK not found in $SCRIPT_DIR/SDK/" >&2
    echo "Download XPSDK411 from https://developer.x-plane.com/sdk/plugin-sdk-downloads/" >&2
    exit 1
fi

cmake -B build-linux -DCMAKE_BUILD_TYPE=Release -DXPLANE_SDK_DIR="$SCRIPT_DIR/SDK"
cmake --build build-linux -j"$(nproc)"

OUT_DIR="$SCRIPT_DIR/dist/G1000Streamer/64"
mkdir -p "$OUT_DIR"
cp "$SCRIPT_DIR/build-linux/lin.xpl" "$OUT_DIR/lin.xpl"
cp "$SCRIPT_DIR/config.ini" "$SCRIPT_DIR/dist/G1000Streamer/config.ini"

echo ""
echo "BUILD SUCCEEDED: $OUT_DIR/lin.xpl"
echo "To install on Linux X-Plane 12:"
echo "  cp -r \"$SCRIPT_DIR/dist/G1000Streamer\" \"/home/$USER/X-Plane 12/Resources/plugins/\""
