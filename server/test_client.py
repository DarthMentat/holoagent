#!/usr/bin/env python3
"""Simulated ESP32-C6 client to verify bit_server.py end-to-end."""

from __future__ import annotations

import asyncio
import json
import sys

import websockets

from bit_server import FRAME_BYTES, synth_bit_chime


async def run_roundtrip(uri: str) -> None:
    async with websockets.connect(uri) as ws:
        await ws.send(json.dumps({
            "type": "hello",
            "device": "esp32-c6-sim",
            "sample_rate": 16000,
            "channels": 1,
            "bits": 16,
        }))
        hello_ack = json.loads(await ws.recv())
        assert hello_ack["type"] == "state" and hello_ack["state"] == "idle", hello_ack

        # Stream ~0.3 s of fake mic PCM
        await ws.send(json.dumps({"type": "audio_start", "sample_rate": 16000, "channels": 1, "bits": 16}))
        mic_pcm = synth_bit_chime("idle", duration_s=0.3)
        for off in range(0, len(mic_pcm), FRAME_BYTES):
            await ws.send(mic_pcm[off : off + FRAME_BYTES])
        await ws.send(json.dumps({"type": "audio_end"}))

        states: list[tuple[str, str]] = []
        rx_pcm_bytes = 0
        got_audio_end = False

        while True:
            msg = await asyncio.wait_for(ws.recv(), timeout=5.0)
            if isinstance(msg, bytes):
                rx_pcm_bytes += len(msg)
                continue
            ev = json.loads(msg)
            if ev.get("type") == "state":
                states.append((ev.get("state", ""), ev.get("activity", "")))
                if got_audio_end and ev.get("state") == "idle" and ev.get("activity") == "none":
                    break
            elif ev.get("type") == "audio_end":
                got_audio_end = True

        assert ("idle", "think") in states, f"Missing think state: {states}"
        assert any(act == "speak" for _, act in states), f"Missing speak state: {states}"
        assert rx_pcm_bytes > 4000, f"Expected PCM playback bytes, got {rx_pcm_bytes}"
        print(f"PASS: states={states}, received {rx_pcm_bytes} bytes of 16 kHz PCM")


def main() -> None:
    uri = sys.argv[1] if len(sys.argv) > 1 else "ws://127.0.0.1:8765/ws"
    asyncio.run(run_roundtrip(uri))


if __name__ == "__main__":
    main()
