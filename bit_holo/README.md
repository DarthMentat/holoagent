# bit_holo

Tron **Bit** 3D hologram + particle renderer for the **Waveshare ESP32-C6-LCD-1.47** paired with a 25 mm beamsplitter cube.

## Features
- Centered `172×172` DMA-driven RGB565 viewport on the 1.47" ST7789 IPS LCD with hardware horizontal mirroring (`HOLO_MIRROR_X`) for Pepper's ghost projection.
- 100% fixed-point (Q12) 3D wireframe + 96-particle additive-blended engine (no FPU required).
- Three Bit states: **IDLE** (cyan icosahedron), **YES** (gold octahedron), **NO** (crimson spiky star). Auto-cycles every 4 s, or press **BOOT** (GPIO9) to cycle manually.

## Build & Flash (Fish shell)
```fish
source ~/esp/esp-idf/export.fish
cd bit_holo
idf.py set-target esp32c6
idf.py build flash monitor
```

## Planned I2S Voice Wiring (Full-Duplex on `I2S_NUM_0`)
- `GPIO0` -> BCLK (shared between INMP441 mic & MAX98357A amp)
- `GPIO1` -> WS / LRCLK (shared)
- `GPIO2` -> DOUT (to MAX98357A `DIN`)
- `GPIO3` -> DIN (from INMP441 `SD`)
