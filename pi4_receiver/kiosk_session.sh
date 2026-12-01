#!/usr/bin/env bash
set -euo pipefail

# Disable X11 screen blanking and DPMS
xset s off || true
xset -dpms || true
xset s noblank || true

# Log detected XrandR outputs to systemd journal for diagnostics
xrandr --query || true

mapfile -t OUTPUTS < <(xrandr --query | awk '/ connected/{print $1}')

if [ "${#OUTPUTS[@]}" -ge 2 ]; then
    OUT1="${OUTPUTS[0]}"
    OUT2="${OUTPUTS[1]}"
    if ! xrandr --output "$OUT1" --mode 1024x768 --pos 0x0 --primary \
                --output "$OUT2" --mode 1024x768 --right-of "$OUT1"; then
        xrandr --output "$OUT1" --auto --pos 0x0 --primary \
               --output "$OUT2" --auto --right-of "$OUT1" || true
    fi
elif [ "${#OUTPUTS[@]}" -eq 1 ]; then
    OUT1="${OUTPUTS[0]}"
    xrandr --output "$OUT1" --auto --pos 0x0 --primary || true
fi

SIM_IP="192.168.1.100"
EXTRA_ARGS="--show-fps"

if [ -f /opt/g1000_receiver/g1000.conf ]; then
    # shellcheck source=/dev/null
    source /opt/g1000_receiver/g1000.conf
fi

export SDL_VIDEO_WINDOW_POS="0,0"
# Word-split EXTRA_ARGS intentionally so multiple flags can be configured in g1000.conf
# shellcheck disable=SC2086
exec /usr/bin/python3 /opt/g1000_receiver/g1000_receiver.py --host "$SIM_IP" $EXTRA_ARGS
