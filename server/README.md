# Tron Bit AI Voice Relay Server

Bridges the ESP32-C6-LCD-1.47 hologram (`bit_holo`) over LAN WebSocket (`16 kHz 16-bit LE mono` PCM + JSON state frames) to `llama-server` (`Qwen/Qwen4-35B-A3B`) plus STT and TTS.

## Quick Start (Fish shell)

```fish
cd server
python3 -m venv .venv
source .venv/bin/activate.fish
pip install -r requirements.txt
```

### 1. Test immediately in standalone mock mode (no LLM/STT/TTS required)

```fish
python bit_server.py --mock
```

### 2. Connect to live `llama-server` + STT + TTS

```fish
python bit_server.py \
  --llm-url http://127.0.0.1:8080/v1 \
  --llm-model Qwen/Qwen4-35B-A3B \
  --stt-url http://127.0.0.1:8081/v1/audio/transcriptions \
  --tts-url http://127.0.0.1:8880/v1/audio/speech
```

## Wiring on Waveshare ESP32-C6-LCD-1.47

| Signal | ESP32-C6 GPIO | INMP441 Mic | MAX98357A Amp |
|---|---|---|---|
| `BCLK` | `GPIO0` | `SCK` | `BCLK` |
| `WS / LRCLK` | `GPIO1` | `WS` | `LRC` |
| `DOUT` | `GPIO2` | — | `DIN` |
| `DIN` | `GPIO3` | `SD` | — |
| Power | `3V3` / `5V` / `GND` | `VDD=3V3`, `L/R=GND` | `VIN=5V`, `GND=GND` |

## Configure ESP32-C6 Wi-Fi & Server URI

```fish
source ~/esp/esp-idf/export.fish
cd bit_holo
idf.py menuconfig   # -> "Bit Hologram Voice Assistant"
idf.py -p /dev/ttyACM0 flash monitor
```

Hold **BOOT (`GPIO9`)** to talk (Push-to-Talk), or enable hands-free energy VAD in `menuconfig`.
