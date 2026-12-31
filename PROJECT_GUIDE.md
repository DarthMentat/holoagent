# Tron "Bit" Floating Hologram Voice Assistant — Project Guide

Complete reference for the **Waveshare ESP32-C6-LCD-1.47** floating hologram voice assistant, including firmware architecture, hardware wiring, bill of materials with purchase links, 3D-printable enclosure assets, and the Python AI relay server.

---

## 1. Directory Layout

```
holoagent/
├── PROJECT_GUIDE.md             # This guide
├── bit_holo/                    # ESP-IDF v5.5.7 firmware (esp32c6)
│   ├── sdkconfig.defaults       # Target esp32c6, 160 MHz, 1.5 MB app partition, USB-JTAG console
│   ├── main/
│   │   ├── board_pins.h         # Verified Waveshare LCD, button, LED, and I2S GPIO map
│   │   ├── Kconfig.projbuild    # menuconfig options (Wi-Fi, server URI, volume, VAD)
│   │   ├── idf_component.yml    # Managed dependency: espressif/esp_websocket_client
│   │   ├── display.h / .c       # ST7789 40 MHz SPI DMA driver (172x172 mirrored viewport + semaphore sync)
│   │   ├── bit_renderer.h / .c  # Q12 fixed-point 32-vert/60-tri translucent morphing Bit + 96 particles
│   │   ├── audio.h / .c         # Full-duplex I2S_NUM_0 (INMP441 mic + MAX98357A speaker + RMS levels)
│   │   ├── net_voice.h / .c     # Wi-Fi STA + WebSocket binary PCM / JSON state client
│   │   └── main.c               # Double-buffered render loop (~80+ FPS) + online/offline mode switch
│   └── sim/                     # Native Linux SDL2 desktop previewer (make -C bit_holo/sim)
├── server/                      # Python async AI voice relay server
│   ├── bit_server.py            # WebSocket relay: ESP32 PCM <-> STT + llama-server LLM + TTS
│   ├── test_client.py           # End-to-end simulated ESP32 WebSocket round-trip test
│   ├── requirements.txt         # websockets, httpx
│   └── README.md                # Server flags and wiring summary
└── enclosure/                   # 3D-printable monolith enclosure (designed in Sculta)
    ├── bit_enclosure.sculta     # Parametric Sculta-Pipe source
    ├── bit_enclosure_assembly.glb # Full 3-part assembly with translucent 25.4 mm cube
    ├── bit_monolith_body.stl    # Support-free main tower (36 x 44 x 88 mm, 2.4 mm walls, watertight)
    ├── bit_bottom_cap.stl       # Support-free M3 bottom cap (watertight)
    └── preview_*.png            # Quad, back, and cross-section renders
```

---

## 2. Bill of Materials & Direct Purchase Links

| Part | Spec (matched to enclosure) | Direct Purchase Links |
|---|---|---|
| **MCU + Display** | Waveshare ESP32-C6-LCD-1.47 (172×320 ST7789, 36.4 × 20.3 mm) | Already owned |
| **Beamsplitter Cube** | 25.4 mm 50:50 optical glass cube (2 frosted side faces, 4 clear) | [Amazon — Wakauto 25.4 mm Cube](https://www.amazon.com/Wakauto-Splitting-Experiment-Measurement-Microscope/dp/B0HFYPVF63) |
| **I2S Microphone** | **INMP441** omnidirectional MEMS I2S breakout (Ø14 mm round PCB) | [Amazon — Single w/ pins](https://www.amazon.com/INMP441-Microphone-Module-Omnidirectional-Interface/dp/B0GVP2WS51) · [Amazon — 5-pack](https://www.amazon.com/Omnidirectional-Microphone-Interface-Precision-Compatible/dp/B0GYDQC6WL) |
| **I2S Amplifier** | **MAX98357A** 3W Class-D I2S breakout (~19.5 × 18 mm) | [Adafruit Official (#3006)](https://www.adafruit.com/product/3006) · [Amazon — ESP32 Breakout](https://www.amazon.com/dp/B0DRM7F8CZ) |
| **Speaker** | **Ø28 mm × 5 mm** round micro speaker, 8 Ω 2W (fits Ø28.6 mm ring) | [Amazon — MECCANIXITY 28×5 mm 8 Ω 2W (4-pack, pre-wired)](https://www.amazon.com/MECCANIXITY-Diameter-Terminal-Internal-Loudspeaker/dp/B0GR4JKC4X) |
| **Fasteners** | 4 × `M3 × 8 mm` screws (bottom cap) + optional 90°-down USB-C cable | Standard hardware |

---

## 3. Hardware Wiring (Full-Duplex I2S on `I2S_NUM_0`)

The ESP32-C6 has a single I2S peripheral (`I2S_NUM_0`), configured in full-duplex 32-bit Philips mono (`LEFT` slot, 16 kHz) so both the mic and amp share `BCLK` and `WS`:

| Signal | ESP32-C6 GPIO | INMP441 Mic | MAX98357A Amp |
|---|---|---|---|
| `BCLK` | `GPIO0` | `SCK` | `BCLK` |
| `WS / LRCLK` | `GPIO1` | `WS` | `LRC` |
| `DOUT` | `GPIO2` | — | `DIN` |
| `DIN` | `GPIO3` | `SD` | — |
| `3.3V` | `3V3` | `VDD` | — |
| `5V` | `5V` / `VBUS` | — | `VIN` |
| `GND` | `GND` | `GND` **and** `L/R` (left channel!) | `GND` |

**Display pins (fixed on PCB):** `MOSI=GPIO6`, `SCLK=GPIO7`, `CS=GPIO14`, `DC=GPIO15`, `RST=GPIO21`, `BL=GPIO22`, `RGB_LED=GPIO8`, `BOOT=GPIO9`.

---

## 4. Firmware Details (`bit_holo/`)

- **Full-duplex I2S (`main/audio.h`, `main/audio.c`):** `16 kHz`, 32-bit Philips mono (`LEFT` slot), 16 KB playback ringbuffer (`audio_tx` task), configurable software volume (`CONFIG_BIT_SPEAKER_VOLUME_PCT`, default 70%), and live RMS energy (`0..255`) for mic and speaker.
- **Wi-Fi + WebSocket Voice Client (`main/net_voice.h`, `main/net_voice.c`):** Auto-reconnecting Wi-Fi STA + `esp_websocket_client`. Streams 20 ms (`640 B`) 16-bit LE mono PCM frames on **BOOT (`GPIO9`) Push-to-Talk** (or optional energy VAD in `menuconfig`), plays incoming binary PCM with barge-in support, and applies server JSON `state`/`activity` commands. Automatically runs in standalone offline hologram demo mode if `CONFIG_BIT_WIFI_SSID` is left blank.
- **Audio-Reactive Bit (`main/bit_renderer.h`, `main/bit_renderer.c`, `main/main.c`):** Unified 32-vertex, 60-triangle translucent morphing mesh (`IDLE` cyan compound ↔ `YES` gold octahedron ↔ `NO` crimson stellated icosahedron) with `bit_renderer_set_activity` (`LISTEN` / `THINK` / `SPEAK`) and `bit_renderer_set_audio_level` for live speech-reactive breathing.
- **Verified build:** `idf.py build` passes (`bit_holo.bin` = 237 KB, 85% free on 1.5 MB app partition); desktop previewer (`bit_holo/sim/bit_preview`) builds cleanly with `-Wall -Wextra`.

---

## 5. Python AI Relay Server (`server/`)

- **`bit_server.py`:** Async WebSocket server (`ws://0.0.0.0:8765/ws`) bridging ESP32 PCM to:
  - **STT:** OpenAI-compatible `/v1/audio/transcriptions` (e.g. `whisper.cpp`, `faster-whisper-server`, or `llama-server`)
  - **LLM:** OpenAI-compatible `/v1/chat/completions` (e.g. `llama-server` running `Qwen/Qwen4-35B-A3B`) prompted to prefix responses with `[YES]`, `[NO]`, or `[IDLE]`
  - **TTS:** OpenAI-compatible `/v1/audio/speech` (Kokoro/OpenAI/etc.), local `piper` CLI, or built-in Tron Bit synth chimes (`--mock` / `--tts-backend tone`), auto-resampled to `16 kHz` mono via `ffmpeg`
- **WebSocket Protocol:**
  - ESP32 → Server: `{"type":"hello",...}`, `{"type":"audio_start",...}`, binary `640 B` PCM frames, `{"type":"audio_end"}`, `{"type":"ping"}`
  - Server → ESP32: `{"type":"state","state":"idle|yes|no","activity":"none|listen|think|speak"}`, `{"type":"audio_start"}`, paced binary `640 B` PCM frames, `{"type":"audio_end"}`
- **Verified:** End-to-end test (`test_client.py` against `bit_server.py --mock`) passed (`think → yes/speak → idle`, 17,600 B PCM streamed).

---

## 6. Quick Start Commands (Fish Shell)

### Configure & Flash ESP32-C6
```fish
source ~/esp/esp-idf/export.fish
cd bit_holo
idf.py menuconfig   # -> Bit Hologram Voice Assistant (set Wi-Fi SSID, password, server URI)
idf.py -p /dev/ttyACM0 flash monitor
```

### Run the AI Relay Server
```fish
cd server
source .venv/bin/activate.fish

# Standalone mock test (no LLM/STT/TTS needed):
python bit_server.py --mock

# Live llama-server + STT + TTS:
python bit_server.py \
  --llm-url http://127.0.0.1:8080/v1 \
  --llm-model Qwen/Qwen4-35B-A3B \
  --stt-url http://127.0.0.1:8081/v1/audio/transcriptions \
  --tts-url http://127.0.0.1:8880/v1/audio/speech
```

---

## 7. 3D-Printable Enclosure Notes (`enclosure/`)

- Print **`bit_monolith_body.stl`** upright and **`bit_bottom_cap.stl`** flat in **matte black PLA/PETG**, **zero supports** needed (`2.4 mm` walls, `45°` internal ramps, rear USB-C vertical cable channel + `45°`-arched bottom exit).
- **Securing the beamsplitter cube:** **Never use super glue (CA)** near optical glass (fumes permanently fog it). The `2.4 mm` pocket + `5.6 mm` side cheeks grip the frosted left/right faces; if desired, use two tiny dabs of clear silicone or removable museum putty *only* on the frosted sides.
- **Cube centering tip:** If you want Bit shifted forward/back inside the cube after mounting, adjust `HOLO_Y_OFFSET` in `bit_holo/main/board_pins.h`.

---

## 8. Engineering Invariants & Agent Handoff Notes

For any future coding agent (Codex, Antigravity, Claude Code, etc.) continuing this project:

### Environment & User Preferences
- **Shell:** Fish shell on CachyOS — give user-facing commands in Fish syntax (`source .../export.fish`, `set var val`), not Bash `VAR=val`.
- **ESP-IDF:** `v5.5.7` is installed at `~/esp/esp-idf`. Board enumerates on `/dev/ttyACM0` (`ESP32-C6FH8`, rev `v0.2`, 8 MB embedded flash, USB-Serial/JTAG; user is in `uucp`).
- **Host thermals:** Dev machine is a Lunar Lake NUC that can overheat under sustained GPU load; keep `bit_holo/sim/bit_preview` software-rendered and capped at 60 FPS.
- **3D Printing / Bambu Studio:** Bambu Studio is a Flatpak and **cannot read `/tmp`** ("no geometry" error). Always export `.stl`/`.glb` files inside `~/` (e.g., `enclosure/`). Fix thin walls and overhangs in model geometry (`enclosure/bit_enclosure.sculta`), not via slicer workarounds.

### Firmware & Renderer Invariants
- **SPI DMA synchronization (`display.c`, `main.c`):** `esp_lcd_panel_draw_bitmap()` is asynchronous. `display.c` synchronizes transfers via `on_color_trans_done` + `s_trans_done_sem` binary semaphore, and `main.c` double-buffers `fbs[2]` (~59 KB each in `MALLOC_CAP_DMA`). Breaking this causes top/bottom screen garbage and tearing.
- **No FPU on ESP32-C6:** `bit_renderer.c` uses pure C Q12 fixed-point math (`FP_ONE = 4096`) and has **zero ESP-IDF includes** so it compiles identically for both the ESP32-C6 and the native SDL2 desktop simulator (`make -C bit_holo/sim`). Keep it portable.
- **Beamsplitter optics:** A 45° internal mirror reflects a bottom pixel at distance `z` from the front face to apparent depth `2z` inside the cube (so centered `12.7 mm` projects near the `25.4 mm` back face). Tune `HOLO_Y_OFFSET` in `main/board_pins.h` after final physical mounting if you want Bit centered mid-cube.
- **Sculta MCP (`enclosure/bit_enclosure.sculta`):** Prefix all intermediate/cutter meshes with `_` so only `monolith_body`, `bottom_cap`, and `cube_glass` export as scene parts. Always verify `lint: 0 findings` and `WT=ok NM=0` after edits.

### Hardware Bring-Up Checklist (Once Audio Parts Arrive)
1. Print `enclosure/bit_monolith_body.stl` and `enclosure/bit_bottom_cap.stl` in matte black PLA/PETG (zero supports).
2. Wire `INMP441` (`L/R=GND`), `MAX98357A` (`VIN=5V`), and the `28 mm` speaker per Section 3.
3. Run `idf.py menuconfig` → **Bit Hologram Voice Assistant** to set Wi-Fi SSID, password, and server URI (`ws://<host-lan-ip>:8765/ws`), then flash.
4. Start `python bit_server.py --mock` first to verify Wi-Fi, WebSocket, BOOT push-to-talk, mic capture, speaker output, and Bit YES/NO/IDLE morphing end-to-end.
5. Point `bit_server.py` at live `llama-server` (`Qwen/Qwen4-35B-A3B`) + STT + TTS, and tune `CONFIG_BIT_SPEAKER_VOLUME_PCT`, `CONFIG_BIT_VAD_ENABLED`, and `HOLO_Y_OFFSET` as desired.

