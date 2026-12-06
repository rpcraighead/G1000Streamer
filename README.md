# G1000Streamer — X-Plane 12 to Raspberry Pi 4 Dual G1000 Display

Streams the native X-Plane 12 Garmin G1000 **PFD** (`xplm_device_G1000_PFD_1`) and **MFD** (`xplm_device_G1000_MFD`) — **including automatic Aerobask SASL 3D-panel composite capture** (Epic E1000 G1000, Phenom 300 Synthetic Vision, custom EIS, CAS alerts, and overlays) — over LAN/Wi-Fi TCP to a **Raspberry Pi 4** driving dual **1024×768** RealSimGear G1000 bezel displays, with **zero external runtime dependencies** and no Air Manager / Air Player subscription.

---

## Architecture

```
  RealSimGear PFD & MFD USB (knobs/buttons)
             │
             ▼
┌─────────────────────────────────────────┐       TCP :5001 (PFD MJPEG + heartbeats)
│  Sim PC (Windows / Linux)               │──────────────────────────────────────────┐
│  X-Plane 12 + G1000Streamer (.xpl)      │                                          ▼
│  - XPLMRegisterAvionicsCallbacksEx      │       TCP :5002 (MFD MJPEG + heartbeats)
│  - Double-buffered OpenGL PBO readback  │───────────────────────────────────────► ┌──────────────────────────┐
│  - Background JPEG encode (GDI+ / stb)  │                                         │  Raspberry Pi 4 (Pi OS     │
└─────────────────────────────────────────┘                                         │  Lite Bare-Xorg Kiosk)   │
                                                                                    │  g1000_receiver.py (SDL2)│
                                                                                    │  2048×768 across 2×HDMI  │
                                                                                    └───────────┬──────────────┘
                                                                                                │
                                                                               HDMI-1 ◄─────────┴─────────► HDMI-2
                                                                            (1024×768)                   (1024×768)
```

- **USB vs. HDMI Wiring:** Keep both RealSimGear G1000 **USB cables** plugged into the X-Plane 12 Sim PC so the RealSimGear plugin handles all physical knobs and softkeys. Plug only the two **HDMI cables** into the Raspberry Pi 4 micro-HDMI ports (`HDMI-1` and `HDMI-2`).
- **Zero Dependencies:**
  - **Windows MSVC build:** uses built-in Windows GDI+ and Winsock2 (`plugin/build.ps1`).
  - **Linux build & Windows MinGW cross-build:** uses public-domain [`plugin/third_party/stb_image_write.h`](plugin/third_party/stb_image_write.h) (`plugin/build_linux.sh` and `plugin/build_win_cross.sh`) with static runtime linking so `win.xpl` requires zero external MinGW DLLs.

---

## Wire Protocol

Each TCP connection (`5001` for PFD, `5002` for MFD) streams framed packets:

| Field | Size | Description |
| :--- | :--- | :--- |
| `magic` | 4 bytes | ASCII `"G100"` |
| `length` | 4 bytes (`!I`) | Unsigned 32-bit big-endian payload length |
| `payload` | `length` bytes | JPEG image (`length > 0`), or `0`-byte heartbeat every `1000 ms` when paused / in menu |

Idle heartbeats keep both TCP connections alive across X-Plane pause states, menus, and aircraft reloads without receiver reconnect flicker.

---

## Step 1: Build & Install the X-Plane 12 Plugin (`plugin/`)

Download the **X-Plane 12 Plugin SDK (`XPSDK410` or `XPSDK411+`)** from:
<https://developer.x-plane.com/sdk/plugin-sdk-downloads/>
and extract the `SDK` folder into `plugin/SDK/` so `plugin/SDK/CHeaders/XPLM/XPLMDisplay.h` exists.

### Option A — Cross-Compile Windows `win.xpl` from Linux (Zero External DLLs)
Requires `g++-mingw-w64-x86-64-posix`:
```bash
cd plugin
chmod +x build_win_cross.sh
./build_win_cross.sh
```
Produces a self-contained PE32+ DLL at `plugin/dist/G1000Streamer/64/win.xpl` importing only standard Windows DLLs (`XPLM_64.dll`, `KERNEL32.dll`, `msvcrt.dll`, `OPENGL32.dll`, `WS2_32.dll`).

### Option B — Build Natively on Windows (MSVC + GDI+)
Open PowerShell in `plugin\`:
```powershell
.\build.ps1
```

### Option C — Build Natively on Linux (`lin.xpl`)
```bash
cd plugin
chmod +x build_linux.sh
./build_linux.sh
```

### Installing into X-Plane 12
Copy the generated `plugin/dist/G1000Streamer/` folder (`64/win.xpl` and/or `64/lin.xpl` plus `config.ini`) into `<X-Plane 12>/Resources/plugins/`.

On Windows, allow inbound TCP ports **5001** and **5002** in Windows Defender Firewall (elevated PowerShell):
```powershell
New-NetFirewallRule -DisplayName "G1000Streamer" -Direction Inbound -Protocol TCP -LocalPort 5001,5002 -Action Allow
```

### Plugin Configuration (`config.ini`)
Located next to the plugin (reloadable live from **Plugins -> G1000Streamer -> Reload config.ini**):

```ini
bind_ip = 0.0.0.0
pfd_port = 5001
mfd_port = 5002
target_fps = 25
jpeg_quality = 80
pfd_crop = 0,0,0,0
mfd_crop = 0,0,0,0

# Automatic aircraft detection:
#   auto     = Auto-detects Aerobask G1000 aircraft (via config/g1000.json) and captures
#              the post-SASL 3D lit panel FBO (Synthetic Vision, PT6/jet EIS, CAS, overlays),
#              switching back automatically to native Laminar avionics FBOs for C172/default aircraft.
#   avionics = Always capture Laminar G1000_PFD_1 / G1000_MFD avionics FBOs.
#   panel    = Always capture 3D panel rects (pfd_panel_rect / mfd_panel_rect).
capture_mode = auto
pfd_panel_rect = 0,0,0,0
mfd_panel_rect = 0,0,0,0
panel_render_type = -1
```

Use **Plugins -> G1000Streamer -> Log Status to Log.txt** to inspect active capture mode (`AVIONICS` vs. `PANEL`), locked post-SASL FBO slot, connection status, frame counts, and captured resolution in X-Plane's `Log.txt`.

---

## Step 2: Test Locally Without X-Plane (`mock_sender.py`)

Verify framing, heartbeat pause survival, and layout on any machine:
```bash
# Terminal 1: synthetic 1024x768 PFD + MFD TCP server (with simulated pause support)
python3 pi4_receiver/mock_sender.py

# Terminal 2: receiver
python3 pi4_receiver/g1000_receiver.py --host 127.0.0.1 --show-fps
```

---

## Step 3: Deploy to Raspberry Pi 4 (`pi4_receiver/`)

### Option A — Bare-Xorg Kiosk on Raspberry Pi OS Lite (Recommended)
This setup boots straight into a borderless `2048×768` X11 session without a desktop environment (~100 MB RAM):

1. Install packages on the Pi 4:
   ```bash
   sudo apt-get update
   sudo apt-get install -y xserver-xorg xserver-xorg-legacy xinit x11-xserver-utils python3-pygame python3-pil
   printf "allowed_users=anybody\nneeds_root_rights=yes\n" | sudo tee /etc/X11/Xwrapper.config
   ```
2. Install the Pi 4 `vc4` `modesetting` PageFlip fix (required for dual extended HDMI scanout — see Troubleshooting below):
   ```bash
   sudo mkdir -p /etc/X11/xorg.conf.d
   sudo cp pi4_receiver/20-g1000-modesetting.conf /etc/X11/xorg.conf.d/
   ```
3. Copy the receiver into `/opt/g1000_receiver/`:
   ```bash
   sudo mkdir -p /opt/g1000_receiver
   sudo cp pi4_receiver/g1000_receiver.py pi4_receiver/kiosk_session.sh pi4_receiver/mock_sender.py /opt/g1000_receiver/
   sudo chmod +x /opt/g1000_receiver/*.py /opt/g1000_receiver/kiosk_session.sh
   printf 'SIM_IP="192.168.1.100"\nEXTRA_ARGS="--show-fps"\n' | sudo tee /opt/g1000_receiver/g1000.conf
   ```
4. Update `User=` / `Environment=HOME=` in [`pi4_receiver/g1000-kiosk.service`](pi4_receiver/g1000-kiosk.service) to your Pi username, then enable it:
   ```bash
   sudo cp pi4_receiver/g1000-kiosk.service /etc/systemd/system/g1000-receiver.service
   sudo systemctl disable getty@tty1.service
   sudo systemctl daemon-reload
   sudo systemctl enable --now g1000-receiver.service
   ```

### Option B — Pi OS Desktop / Existing Graphical Target
- **Online on the Pi 4:**
  ```bash
  cd pi4_receiver
  chmod +x install_pi4.sh
  ./install_pi4.sh <SIM_PC_IP> --show-fps
  ```
- **Offline to a mounted SD card `rootfs`:**
  ```bash
  sudo ./pi4_receiver/install_to_sdcard.sh /media/$USER/rootfs <SIM_PC_IP> <PI_USER> "--show-fps"
  ```
- **Wayland (`labwc`/`wayfire`):** Wayland compositors generally do not allow one `2048×768` undecorated window to span two monitors. Launch two separate receiver instances instead:
  ```bash
  python3 g1000_receiver.py --host <SIM_PC_IP> --mode pfd --display 0 --fullscreen
  python3 g1000_receiver.py --host <SIM_PC_IP> --mode mfd --display 1 --fullscreen
  ```

---

## Troubleshooting & Field-Verified Notes

### 1. Both HDMI Monitors Mirror the PFD (Pi 4 `vc4` PageFlip Bug)
- **Symptom:** `xrandr --listmonitors` reports `HDMI-1` at `1024x768+0+0` and `HDMI-2` at `1024x768+1024+0`, and the `2048×768` Pygame window renders both PFD and MFD correctly in memory, yet **both physical displays show the PFD**.
- **Root Cause:** Under Xorg `modesetting` + GLAMOR on Pi 4 (`vc4`), async `PageFlip` resets both CRTC display-list scanout base pointers (`HVS chan 0` and `HVS chan 1` in `/sys/kernel/debug/dri/1/hvs_dlists`) to `x=0`, dropping `HDMI-2`'s `src_x=1024` (`+0x1000` byte) offset.
- **Fix:** Included in [`pi4_receiver/20-g1000-modesetting.conf`](pi4_receiver/20-g1000-modesetting.conf):
  ```apache
  Section "Device"
      Identifier "vc4"
      Driver "modesetting"
      Option "PageFlip" "false"
  EndSection
  ```

### 2. Swapping Left/Right Displays & Hiding FPS Badge
Edit `/opt/g1000_receiver/g1000.conf` on the Pi and run `sudo systemctl restart g1000-receiver`:
- Swap PFD/MFD left and right: `EXTRA_ARGS="--swap --show-fps"`
- Clean cockpit look (hide FPS overlay): `EXTRA_ARGS="--swap"` (or `EXTRA_ARGS=""`)

### 3. Raspberry Pi OS Lite Trixie First-Boot Wi-Fi (`cloud-init`)
Raspberry Pi OS Trixie ships `/var/lib/NetworkManager/NetworkManager.state` with `WirelessEnabled=false` and may have `systemd-rfkill` soft-blocking `wlan`, so older Raspberry Pi Imager versions do not always bring Wi-Fi up on first boot. Set `WirelessEnabled=true` in `NetworkManager.state` (or run `nmcli radio wifi on`) and ensure `/etc/NetworkManager/system-connections/<ssid>.nmconnection` is `chmod 0600` `root:root`.

### 4. Wi-Fi vs. Wired Ethernet Performance
- Dual `1024×768` streams at JPEG quality 80 run smoothly (~19–20 FPS over Wi-Fi; full 25–30+ FPS over Gigabit Ethernet).
- On congested Wi-Fi, set `target_fps = 15` or `jpeg_quality = 70` in `config.ini` and click **Reload config.ini** in X-Plane.

---

## License
Apache License, Version 2.0 — see [`LICENSE`](LICENSE). Third-party public-domain encoder [`plugin/third_party/stb_image_write.h`](plugin/third_party/stb_image_write.h) is licensed under MIT / Unlicense.
