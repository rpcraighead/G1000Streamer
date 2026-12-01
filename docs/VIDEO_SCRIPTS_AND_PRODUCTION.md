# Video Production Notes, Short Script & Long-Form Outline

## Production Workflow (Hybrid Avatar + API TTS)
- **On-Camera (`[AVATAR]`):** Google Flow `@me` avatar for hooks, intros, and outros.
- **Voice-Only (`[VO]`):** Gemini API Voice Replication (`POST /v1beta/voices`) enrolled in Google AI Studio using a 24kHz mono 16-bit PCM WAV reference clip + consent clip recorded on the same mic/room as the Flow avatar.
  - Use `gemini-3.8-flash-tts` for expressive/punchy lines.
  - Use `gemini-3.8-flash-lite-tts` for straightforward long-form narration.
- **Tier Note for Video Mention:** Building this entire G1000 streamer (~600 lines of C++/Python/CMake) easily fits inside the $20/mo Google AI Pro tier—it does not require the $100/mo Ultra 5x tier.

---

## Part 1: 60-Second Short-Form Script (~145 words)

**[0:00–0:06] `[AVATAR]`**
*(Quick cut of you in the cockpit, then immediate B-roll of switches flipping and screens alive)*
"I ripped out my entire flight sim middleware stack—and replaced it with custom code I didn’t write by hand."

**[0:06–0:16] `[VO + B-ROLL]`**
*(Quick flashes of SimVimX, Air Manager, and Air Player logos/windows)*
"If you build a home cockpit for X-Plane 12, you know the headache: babysitting a fragile stack of third-party plugins just to make your hardware talk to the sim."

**[0:16–0:25] `[VO + B-ROLL]`**
*(Close-up of flipping a physical switch on the panel; X-Plane cockpit switch moves instantly)*
"Using Gemini Neon inside Antigravity—and this works with Claude Code or Codex too—I replaced them one by one. First: an Arduino Mega 2560 wired to my switches, talking directly to X-Plane datarefs. No SimVimX."

**[0:25–0:33] `[VO + B-ROLL]`**
*(Tight shot of the Pi 3 G5 banking smoothly on the RealSimGear display)*
"Second: a custom G5 emulator running on a Raspberry Pi 3, rendering live attitude and airspeed straight from the sim."

**[0:33–0:44] `[VO + B-ROLL]`**
*(Pan across the dual 1024×768 RealSimGear G1000 PFD & MFD running on the Pi 4)*
"And third—the big one: a custom C++ X-Plane plugin that grabs the raw G1000 PFD and MFD textures and streams them over Ethernet to a Raspberry Pi 4. No Air Manager. No Air Player."

**[0:44–0:53] `[AVATAR]`**
"I’m not a full-time developer. Pairing an AI model with an agentic harness just made owning your own code easier than managing middleware."

**[0:53–0:60] `[AVATAR]`**
"Full architecture breakdown and live demo are in the linked video."

---

## Part 2: Long-Form Video Outline (~12–14 Minutes)

### 1. The Cold Open & Live Proof (0:00–1:00)
- **`[AVATAR]`:** Open with the cockpit powered up and running X-Plane 12. State the thesis immediately: you don't need to be a software engineer anymore to ditch third-party flight sim middleware.
- **`[VO + B-ROLL]`:** 20-second montage showing all three custom bridges working simultaneously—flipping a switch on the Mega 2560, banking the aircraft to show the Pi 3 G5 responding, and panning across the Pi 4 G1000 PFD/MFD stack.

### 2. The Problem: "Middleware Fatigue" (1:00–2:30)
- **`[VO + DIAGRAM]`:** Show a "Before" architecture diagram: X-Plane 12 sitting in the middle of a spiderweb of third-party tools (SimVimX, Air Manager, Air Player, pop-out managers).
- **Key talking points:**
  - Buying or maintaining massive, general-purpose suites when you only need 5% of their features.
  - The fragility of black-box plugins breaking after an X-Plane update.
  - Why most cockpit builders historically had to accept this: writing C++ X-Plane plugins, Arduino firmware, and Linux display receivers from scratch wasn't realistic unless you were a full-time dev.

### 3. The Shift: Model + Agentic Harness (2:30–4:00)
- **`[AVATAR]`:** Explain the difference between "copy-pasting code from a chat window" and using an **AI model + agentic harness**.
- **`[VO + SCREEN CAPTURE]`:** Show **Gemini Neon running inside Antigravity** (and explicitly note that **Claude Code** and **GPT Codex** follow the exact same pattern).
- **Key talking points:**
  - The harness reads the project structure, writes the C++/Python/Arduino files, runs the compiler, and debugs errors in a loop.
  - You act as the systems architect—defining the hardware constraints and testing on the rig—while the agent handles the syntax.

### 4. Bridge 1: Hardware I/O — Arduino Mega 2560 (4:00–6:00)
- **Goal:** Replace SimVimX for physical switches and buttons.
- **`[VO + B-ROLL]`:** Show the Mega 2560 wired to your physical switches/buttons.
- **`[VO + SCREEN CAPTURE]`:** Briefly show Antigravity generating the Arduino sketch and the X-Plane dataref interface.
- **Live Test:** Flip physical switches and show the corresponding X-Plane 12 datarefs and cockpit controls responding with zero middleware in between.

### 5. Bridge 2: Networked Instrumentation — Raspberry Pi 3 G5 Emulator (6:00–8:00)
- **Goal:** Render a dedicated, responsive backup instrument on a RealSimGear display.
- **`[VO + B-ROLL]`:** Show the Pi 3 connected to the RealSimGear G5 display.
- **`[VO + SCREEN CAPTURE]`:** Explain the data flow: X-Plane datarefs (pitch, roll, heading, airspeed, altitude) sent over the local network -> Pi 3 rendering the G5 graphics directly to the screen.
- **Live Test:** Pitch and bank the aircraft in X-Plane 12, showing side-by-side sync between the main sim screen and the Pi 3 G5.

### 6. Bridge 3: The Boss Fight — Pi 4 G1000 Texture Streamer (8:00–11:00)
- **Goal:** Replace Air Manager + Air Player to drive dual 1024×768 RealSimGear G1000 displays without tanking sim FPS.
- **`[VO + DIAGRAM]`:** Show the 3-step pipeline:
  1. **X-Plane 12 C++ Plugin:** Hooks `xplm_device_G1000_PFD_1` and `xplm_device_G1000_MFD` via `XPLMRegisterAvionicsCallbacksEx` + async OpenGL PBO readback.
  2. **Background Thread:** Encodes frames to JPEG and serves them over Gigabit Ethernet (ports `5001` / `5002`)—pausing automatically when the Pi isn't connected.
  3. **Pi 4 Receiver:** Lightweight Python/SDL2 script locking both `1024×768` streams borderless across `HDMI-1` and `HDMI-2` (while RealSimGear USB stays plugged into the sim PC for knobs/buttons).
- **`[VO + B-ROLL]`:** Show the PFD and MFD running live on the RealSimGear stack, turning a physical knob and watching the screen update smoothly. Mention the FPS counter on the sim PC to prove minimal overhead.

### 7. The Honest Trade-Off & Outro (11:00–12:30)
- **`[AVATAR]`:** Bring it back to the big picture.
- **Key talking points:**
  - Acknowledge the trade-off: you now own the code, which means if you want a new feature or X-Plane changes an SDK call, you have to update it.
  - The punchline: with an agentic harness, updating a 300-line purpose-built plugin takes five minutes—often faster than waiting for a third-party vendor to patch a broken update.
  - **CTA:** Ask viewers in the comments what piece of flight sim middleware they'd love to replace first.
