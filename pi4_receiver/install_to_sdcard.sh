#!/usr/bin/env bash
set -euo pipefail

# Offline installer for a mounted Raspberry Pi OS SD card rootfs.
# Usage: sudo ./install_to_sdcard.sh <ROOTFS_MOUNT_PATH> <SIM_PC_IP> [PI_USER] [EXTRA_ARGS...]
# Example: sudo ./install_to_sdcard.sh /media/$USER/rootfs 192.168.1.100 pi "--show-fps"

if [ "$#" -lt 2 ]; then
    echo "Usage: $0 <ROOTFS_MOUNT_PATH> <SIM_PC_IP> [PI_USER] [EXTRA_ARGS]"
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOTFS="${1%/}"
SIM_IP="$2"
PI_USER="${3:-}"
EXTRA_ARGS="${4:-}"

if [ ! -d "$ROOTFS/etc/systemd/system" ] || [ ! -d "$ROOTFS/home" ]; then
    echo "ERROR: '$ROOTFS' does not look like a Raspberry Pi OS rootfs partition." >&2
    exit 1
fi

if [ -z "$PI_USER" ]; then
    # Auto-detect single user directory under /home
    PI_USER="$(ls -1 "$ROOTFS/home" | head -n 1)"
fi
if [ -z "$PI_USER" ] || [ ! -d "$ROOTFS/home/$PI_USER" ]; then
    echo "ERROR: Could not find user home directory under $ROOTFS/home/" >&2
    exit 1
fi

PI_UID="$(stat -c '%u' "$ROOTFS/home/$PI_USER")"
PI_GID="$(stat -c '%g' "$ROOTFS/home/$PI_USER")"
TARGET_DIR="$ROOTFS/home/$PI_USER/g1000_receiver"

mkdir -p "$TARGET_DIR"
cp "$SCRIPT_DIR/g1000_receiver.py" "$TARGET_DIR/g1000_receiver.py"
cp "$SCRIPT_DIR/mock_sender.py" "$TARGET_DIR/mock_sender.py"
cp "$SCRIPT_DIR/install_pi4.sh" "$TARGET_DIR/install_pi4.sh"
cp "$SCRIPT_DIR/g1000-receiver.service" "$TARGET_DIR/g1000-receiver.service"
chmod +x "$TARGET_DIR/g1000_receiver.py" "$TARGET_DIR/mock_sender.py" "$TARGET_DIR/install_pi4.sh"
chown -R "$PI_UID:$PI_GID" "$TARGET_DIR"

EXEC_CMD="/usr/bin/python3 /home/$PI_USER/g1000_receiver/g1000_receiver.py --host $SIM_IP"
if [ -n "$EXTRA_ARGS" ]; then
    EXEC_CMD="$EXEC_CMD $EXTRA_ARGS"
fi

sed -e "s|^User=.*|User=$PI_USER|" \
    -e "s|^WorkingDirectory=.*|WorkingDirectory=/home/$PI_USER/g1000_receiver|" \
    -e "s|^Environment=XAUTHORITY=.*|Environment=XAUTHORITY=/home/$PI_USER/.Xauthority|" \
    -e "s|^ExecStart=.*|ExecStart=$EXEC_CMD|" \
    "$SCRIPT_DIR/g1000-receiver.service" > "$ROOTFS/etc/systemd/system/g1000-receiver.service"

mkdir -p "$ROOTFS/etc/systemd/system/graphical.target.wants"
ln -sf "/etc/systemd/system/g1000-receiver.service" \
    "$ROOTFS/etc/systemd/system/graphical.target.wants/g1000-receiver.service"

if [ -f "$SCRIPT_DIR/20-g1000-modesetting.conf" ]; then
    mkdir -p "$ROOTFS/etc/X11/xorg.conf.d"
    cp "$SCRIPT_DIR/20-g1000-modesetting.conf" "$ROOTFS/etc/X11/xorg.conf.d/20-g1000-modesetting.conf"
    chmod 0644 "$ROOTFS/etc/X11/xorg.conf.d/20-g1000-modesetting.conf"
fi

echo "Installed G1000 receiver to $ROOTFS (user=$PI_USER, sim_ip=$SIM_IP)."
echo "Note: On first Pi boot, verify python3-pygame & python3-pil are installed:"
echo "  sudo apt-get update && sudo apt-get install -y python3-pygame python3-pil"
