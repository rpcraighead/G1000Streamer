# Project Changelog Entry — 2026-11-30

## Summary
Designed and built a custom, open-source Air Manager / Air Player alternative (`G1000Streamer`) to stream X-Plane 12's native G1000 PFD and MFD textures over Gigabit Ethernet to a Raspberry Pi 4 driving dual 1024×768 RealSimGear displays. Also finalized the video production workflow, short-form script, and long-form outline documenting how an AI model + agentic harness replaces third-party flight sim middleware.

---

## Added: Custom X-Plane 12 G1000 Texture Streamer (`g1000-streamer/`)
- **X-Plane 12 C++ Plugin (`plugin/src/G1000Streamer.cpp`):**
  - Uses the X-Plane 12 Avionics API (`XPLMRegisterAvionicsCallbacksEx`) to hook `xplm_device_G1000_PFD_1` and `xplm_device_G1000_MFD` directly via `drawCallbackAfter`.
  - Performs asynchronous GPU readback via double-buffered OpenGL Pixel Buffer Objects (PBOs) to avoid stalling sim FPS, pausing capture automatically when no Pi 4 client is connected.
  - Encodes frames to JPEG on a background worker thread using native Windows GDI+ (zero external C++ dependencies beyond XPSDK400+ and Windows SDK) and serves them over TCP (`5001` PFD, `5002` MFD) with an 8-byte `"G100"` + length header.
- **Build & Config (`plugin/CMakeLists.txt`, `plugin/build.ps1`, `plugin/config.ini`):**
  - One-click Windows 64-bit MSVC/CMake build script outputting `dist\G1000Streamer\64\win.xpl`.
  - Configurable `pfd_port`, `mfd_port`, `target_fps` (default 25), and `jpeg_quality` (default 80) without recompiling.
- **Raspberry Pi 4 Dual-Display Receiver (`pi4_receiver/`):**
  - `g1000_receiver.py`: Lightweight Python/Pygame (SDL2) client that auto-reconnects to both TCP ports and renders a borderless `2048×768` window across dual side-by-side `1024×768` HDMI outputs (supports `--swap` and `--show-fps`).
  - `install_pi4.sh` & `g1000-receiver.service`: Automated `python3-pygame` install and `systemd` service setup so the Pi 4 boots straight into the G1000 displays.
- **Hardware Topology Note:**
  - RealSimGear PFD/MFD **USB cables** remain plugged into the Windows sim PC so the RealSimGear X-Plane plugin handles all physical knobs and buttons; only the two **HDMI cables** connect to the Raspberry Pi 4.

## Architecture & Context Decisions
- **Evaluated & Rejected Alternatives:**
  - Skipped `XTextureExtractor` (does not capture the default Laminar G1000 in X-Plane 12).
  - Documented Air Manager 5 + Air Player 5 (`video_stream_add("xpl/G1000_PFD_1", ...)` / `xpl/G1000_MFD`) and Apollo/Sunshine + Moonlight (`2048×768` virtual display) as reference baselines before choosing a custom-coded, middleware-free solution.
- **Full Custom Cockpit Stack (Middleware Replacement):**
  1. **Arduino Mega 2560:** Physical switches/buttons interfaced directly to X-Plane datarefs (replacing SimVimX).
  2. **Raspberry Pi 3 (G5 Emulator):** Live attitude/airspeed/altitude rendering on a RealSimGear display driven by X-Plane datarefs.
  3. **Raspberry Pi 4 (G1000 Stack):** Direct X-Plane 12 PFD/MFD texture streaming to dual 1024×768 RealSimGear displays (replacing Air Manager / Air Player).

## Video Content & Production Decisions
- **Narrative Angle:** Replacing flight-sim "middleware fatigue" by pairing an AI model with an agentic harness (Gemini Neon + Antigravity, noting Claude Code and GPT Codex follow the same pattern) so non-full-time developers can own lightweight, purpose-built integration code.
- **Tier / Cost Check:** Confirmed that generating the full `G1000Streamer` codebase (~600 lines across C++/Python/CMake/scripts) easily fits within the $19.99/mo Google AI Pro tier; the $99.99/mo Google AI Ultra 5x tier mainly adds 5x usage headroom, 10,000 Flow credits, storage, and top-tier reasoning models.
- **Hybrid Voice & Avatar Workflow:**
  - **On-camera segments (`[AVATAR]`):** Google Flow `@me` avatar (Flow does not support standalone voice-only MP3 export or dubbing over B-roll).
  - **Voice-only narration (`[VO]`):** Google Gemini API **Voice Replication** (`POST /v1beta/voices`, enrolled via Google AI Studio using 24kHz mono 16-bit PCM WAV recorded on the same mic/room as the Flow avatar) using `gemini-3.8-flash-tts` (expressive) and `gemini-3.8-flash-lite-tts` (long-form narration) billed against existing Google API credits.
- **Scripts Completed:** Drafted both the 60-second short-form script and the 12–14 minute long-form outline (see `docs/VIDEO_SCRIPTS_AND_PRODUCTION.md`).

## Next Steps
1. Extract the X-Plane 12 SDK (`XPSDK410+`) into `plugin/SDK/` and run `.\build.ps1` on Windows or `./build_win_cross.sh` / `./build_linux.sh` on Linux.
2. Copy `plugin/dist/G1000Streamer/` into `<X-Plane 12>/Resources/plugins/` and allow TCP ports `5001` and `5002` in Windows Firewall.
3. Verify locally with `python3 pi4_receiver/mock_sender.py` + `python3 pi4_receiver/g1000_receiver.py --host 127.0.0.1 --show-fps`, then deploy `pi4_receiver/` to the Raspberry Pi 4.

---

## Bring-Up & Field Verification (Completed 2026-11-30)
- **Plugin Hardening & Cross-Platform Build:**
  - Hardened `plugin/src/G1000Streamer.cpp` (`m_sockMutex` + `shutdown()`, `SO_SNDTIMEO=2000ms`, `SO_KEEPALIVE`, `TCP_NODELAY`, `GLPackStateGuard` saving/restoring `GL_PIXEL_PACK_BUFFER_BINDING` & `GL_PACK_*`, `hasCurrentGLContext()` cleanup guard, per-thread COM init + `GlobalSize` bounds check, `1000 ms` `"G100"+0` heartbeats, `bind_ip` + `pfd_crop`/`mfd_crop`, and `Plugins -> G1000Streamer` reload/status menu).
  - Added `lin.xpl` + cross-compiled Windows `win.xpl` support via `stb_image_write.h` (`plugin/build_linux.sh`, `plugin/build_win_cross.sh` using `x86_64-w64-mingw32-g++-posix` with static runtime linking and zero extra MinGW DLL imports).
- **Receiver Hardening & E2E Test:**
  - Updated `pi4_receiver/g1000_receiver.py` with background-thread Pillow JPEG decoding, 0-length heartbeat survival (`rx_timeout=5.0s`), eliminated 60 Hz idle redraw burn, and Wayland single-screen flags (`--mode`, `--display`, `--fullscreen`). Added `pi4_receiver/mock_sender.py` and verified loopback pause/resume streaming.
- **RealSimGear Cockpit Bring-Up on Pi 4 + Windows X-Plane 12:**
  - Deployed bare-Xorg kiosk (`pi4_receiver/kiosk_session.sh`, `pi4_receiver/g1000-kiosk.service`) on Raspberry Pi OS Lite 64-bit (Trixie).
  - Diagnosed and fixed Pi 4 `vc4` Xorg `modesetting` `PageFlip` mirroring bug (`/etc/X11/xorg.conf.d/20-g1000-modesetting.conf` setting `Option "PageFlip" "false"`), verified via `/sys/kernel/debug/dri/1/hvs_dlists` (`+0x1000` scanout offset restored on `HDMI-2`).
  - Confirmed live dual-screen streaming from Windows X-Plane 12 (`5001` PFD + `5002` MFD) to both RealSimGear G1000 bezel displays at ~19.5 FPS over Wi-Fi (`--swap --show-fps`).
