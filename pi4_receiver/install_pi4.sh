#!/usr/bin/env bash
set -euo pipefail

if [ -z "${1:-}" ]; then
    echo "Usage: $0 <XPLANE_PC_IP> [extra g1000_receiver.py args, e.g. --swap --show-fps]"
    echo "Example: $0 192.168.1.100 --show-fps"
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SIM_IP="$1"
shift || true
EXTRA_ARGS="$*"
TARGET_DIR="$HOME/g1000_receiver"

echo "Installing Pygame / Pillow / X11 utilities..."
sudo apt-get update
sudo apt-get install -y python3-pygame python3-pil x11-xserver-utils

if [ -f "$SCRIPT_DIR/20-g1000-modesetting.conf" ]; then
    sudo mkdir -p /etc/X11/xorg.conf.d
    sudo cp "$SCRIPT_DIR/20-g1000-modesetting.conf" /etc/X11/xorg.conf.d/20-g1000-modesetting.conf
    sudo chmod 0644 /etc/X11/xorg.conf.d/20-g1000-modesetting.conf
fi

mkdir -p "$TARGET_DIR"
cp "$SCRIPT_DIR/g1000_receiver.py" "$TARGET_DIR/"
chmod +x "$TARGET_DIR/g1000_receiver.py"

EXEC_CMD="/usr/bin/python3 $TARGET_DIR/g1000_receiver.py --host $SIM_IP"
if [ -n "$EXTRA_ARGS" ]; then
    EXEC_CMD="$EXEC_CMD $EXTRA_ARGS"
fi

sed -e "s|^User=.*|User=$USER|" \
    -e "s|^WorkingDirectory=.*|WorkingDirectory=$TARGET_DIR|" \
    -e "s|^Environment=XAUTHORITY=.*|Environment=XAUTHORITY=$HOME/.Xauthority|" \
    -e "s|^ExecStart=.*|ExecStart=$EXEC_CMD|" \
    "$SCRIPT_DIR/g1000-receiver.service" | sudo tee /etc/systemd/system/g1000-receiver.service >/dev/null

sudo systemctl daemon-reload
sudo systemctl enable --now g1000-receiver.service

echo ""
echo "Done! G1000 Receiver is installed and enabled."
echo "Check status: sudo systemctl status g1000-receiver.service"
echo "Logs:         journalctl -u g1000-receiver.service -f"
