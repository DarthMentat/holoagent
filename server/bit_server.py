#!/usr/bin/env python3
"""
Tron Bit Hologram Voice Assistant — AI Relay Server.

Bridges ESP32-C6-LCD-1.47 (16 kHz 16-bit LE mono PCM over WebSocket) to:
  - STT: OpenAI-compatible /v1/audio/transcriptions (whisper.cpp / llama-server / faster-whisper)
  - LLM: OpenAI-compatible /v1/chat/completions (llama-server running Qwen/Qwen4-35B-A3B, etc.)
  - TTS: OpenAI-compatible /v1/audio/speech (Kokoro / OpenAI / llama-server), local Piper CLI,
         or built-in Tron Bit synth tones (--mock / --tts-backend tone).
"""

from __future__ import annotations

import argparse
import asyncio
import io
import json
import logging
import math
import os
import re
import shutil
import struct
import subprocess
import wave
from dataclasses import dataclass

import httpx
import websockets
from websockets.asyncio.server import ServerConnection, serve

LOG = logging.getLogger("bit_server")

SAMPLE_RATE = 16000
CHANNELS = 1
SAMPLE_WIDTH = 2  # 16-bit signed LE
FRAME_SAMPLES = 320  # 20 ms
FRAME_BYTES = FRAME_SAMPLES * SAMPLE_WIDTH  # 640 bytes

SYSTEM_PROMPT = (
    "You are Bit, a floating holographic AI companion inspired by Tron. "
    "Keep answers concise and natural for speech (1 to 2 short sentences, no markdown or emojis). "
    "Start EVERY response with exactly one state tag:\n"
    "  [YES]  - affirmative, positive, enthusiastic, or confirming answers\n"
    "  [NO]   - negative, warning, refusing, or correcting answers\n"
    "  [IDLE] - neutral, informational, or thoughtful answers\n"
    "Example: [YES] Yes! The system is online and ready."
)

STATE_TAG_RE = re.compile(r"^\s*\[(YES|NO|IDLE)\]\s*", re.IGNORECASE)


@dataclass
class RelayConfig:
    host: str = "0.0.0.0"
    port: int = 8765
    llm_url: str = "http://127.0.0.1:8080/v1"
    llm_model: str = "Qwen/Qwen4-35B-A3B"
    api_key: str = "no-key"
    stt_url: str = "http://127.0.0.1:8081/v1/audio/transcriptions"
    stt_model: str = "whisper-1"
    tts_backend: str = "auto"  # auto | openai | piper | tone
    tts_url: str = "http://127.0.0.1:8880/v1/audio/speech"
    tts_model: str = "kokoro"
    tts_voice: str = "af_heart"
    piper_model: str = ""
    mock: bool = False


def pcm16_to_wav_bytes(pcm: bytes, sample_rate: int = SAMPLE_RATE) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(CHANNELS)
        wf.setsampwidth(SAMPLE_WIDTH)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)
    return buf.getvalue()


def transcode_to_pcm16(audio_bytes: bytes, input_fmt: str | None = None) -> bytes:
    """Use ffmpeg to convert WAV/MP3/OGG/Opus/raw audio to 16 kHz 16-bit LE mono PCM."""
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        raise RuntimeError("ffmpeg not found in PATH for TTS audio resampling")
    cmd = [ffmpeg, "-hide_banner", "-loglevel", "error"]
    if input_fmt:
        cmd += ["-f", input_fmt]
    cmd += [
        "-i", "pipe:0",
        "-ac", "1",
        "-ar", str(SAMPLE_RATE),
        "-f", "s16le",
        "pipe:1",
    ]
    proc = subprocess.run(cmd, input=audio_bytes, capture_output=True, check=True)
    return proc.stdout


def synth_bit_chime(state: str, duration_s: float = 0.55) -> bytes:
    """Synthesize a crisp retro Tron Bit chime in 16 kHz 16-bit LE mono PCM."""
    n_samples = int(SAMPLE_RATE * duration_s)
    if state == "yes":
        freqs = (523.25, 783.99, 1046.50)  # Ascending bright C-G-C
    elif state == "no":
        freqs = (311.13, 233.08, 174.61)   # Descending crimson Eb-Bb-F
    else:
        freqs = (440.0, 554.37, 659.25)    # Shimmering cyan A major

    seg_len = max(1, n_samples // len(freqs))
    out = bytearray(n_samples * 2)
    for i in range(n_samples):
        seg = min(len(freqs) - 1, i // seg_len)
        local_i = i - seg * seg_len
        t = i / SAMPLE_RATE
        f = freqs[seg]
        # Smooth attack/decay envelope per note
        env = min(1.0, local_i / (SAMPLE_RATE * 0.015))
        tail = max(0.0, 1.0 - (local_i / seg_len))
        amp = 0.42 * env * (0.25 + 0.75 * tail)
        val = amp * (0.75 * math.sin(2.0 * math.pi * f * t)
                     + 0.25 * math.sin(2.0 * math.pi * (2.0 * f) * t))
        s16 = max(-32768, min(32767, int(val * 32767)))
        struct.pack_into("<h", out, i * 2, s16)
    return bytes(out)


def parse_state_tag(reply: str) -> tuple[str, str]:
    m = STATE_TAG_RE.match(reply)
    if m:
        state = m.group(1).lower()
        clean = reply[m.end():].strip()
        return state, clean
    lower = reply.lower()
    if lower.startswith(("yes", "yep", "sure", "absolutely", "correct")):
        return "yes", reply.strip()
    if lower.startswith(("no", "nope", "sorry", "i can't", "cannot")):
        return "no", reply.strip()
    return "idle", reply.strip()


class BitRelay:
    def __init__(self, cfg: RelayConfig) -> None:
        self.cfg = cfg
        self.http = httpx.AsyncClient(
            timeout=httpx.Timeout(60.0, connect=5.0),
            headers={"Authorization": f"Bearer {cfg.api_key}"},
        )
        self._mock_turn = 0

    async def close(self) -> None:
        await self.http.aclose()

    async def transcribe(self, pcm: bytes) -> str:
        if self.cfg.mock:
            samples = [
                "Are all hologram systems online?",
                "Should I skip the safety checks?",
                "Tell me a quick status update.",
            ]
            text = samples[self._mock_turn % len(samples)]
            return text

        wav_bytes = pcm16_to_wav_bytes(pcm)
        files = {"file": ("speech.wav", wav_bytes, "audio/wav")}
        data = {"model": self.cfg.stt_model}
        resp = await self.http.post(self.cfg.stt_url, files=files, data=data)
        resp.raise_for_status()
        payload = resp.json()
        return (payload.get("text") or "").strip()

    async def ask_llm(self, history: list[dict[str, str]], user_text: str) -> tuple[str, str]:
        if self.cfg.mock:
            mock_replies = [
                "[YES] Yes! All hologram systems are online and ready.",
                "[NO] No! Never skip the safety checks.",
                "[IDLE] Bit is floating steadily at eighty frames per second.",
            ]
            raw = mock_replies[self._mock_turn % len(mock_replies)]
            self._mock_turn += 1
            return parse_state_tag(raw)

        messages = [{"role": "system", "content": SYSTEM_PROMPT}] + history[-8:] + [
            {"role": "user", "content": user_text}
        ]
        url = self.cfg.llm_url.rstrip("/") + "/chat/completions"
        resp = await self.http.post(
            url,
            json={
                "model": self.cfg.llm_model,
                "messages": messages,
                "temperature": 0.6,
                "max_tokens": 120,
            },
        )
        resp.raise_for_status()
        raw = resp.json()["choices"][0]["message"]["content"]
        state, clean = parse_state_tag(raw)
        history.append({"role": "user", "content": user_text})
        history.append({"role": "assistant", "content": clean})
        return state, clean

    async def synthesize(self, text: str, state: str) -> bytes:
        backend = self.cfg.tts_backend
        if self.cfg.mock or backend == "tone":
            return synth_bit_chime(state)

        if backend == "piper" or (backend == "auto" and self.cfg.piper_model and shutil.which("piper")):
            piper = shutil.which("piper")
            if not piper or not self.cfg.piper_model:
                raise RuntimeError("Piper binary or --piper-model not configured")
            proc = await asyncio.to_thread(
                subprocess.run,
                [piper, "--model", self.cfg.piper_model, "--output-raw"],
                input=text.encode("utf-8"),
                capture_output=True,
                check=True,
            )
            # Piper typically outputs 22050 Hz s16le mono; normalize to 16000 Hz
            return await asyncio.to_thread(transcode_to_pcm16, proc.stdout, "s16le")

        if backend in ("openai", "auto"):
            try:
                resp = await self.http.post(
                    self.cfg.tts_url,
                    json={
                        "model": self.cfg.tts_model,
                        "input": text,
                        "voice": self.cfg.tts_voice,
                        "response_format": "wav",
                    },
                )
                resp.raise_for_status()
                return await asyncio.to_thread(transcode_to_pcm16, resp.content)
            except Exception as exc:
                if backend == "openai":
                    raise
                LOG.warning("TTS HTTP endpoint unavailable (%s); falling back to Bit chime", exc)
                return synth_bit_chime(state)

        return synth_bit_chime(state)

    async def stream_pcm_to_device(self, ws: ServerConnection, pcm: bytes) -> None:
        await ws.send(json.dumps({"type": "audio_start", "sample_rate": SAMPLE_RATE}))
        for off in range(0, len(pcm), FRAME_BYTES):
            chunk = pcm[off : off + FRAME_BYTES]
            await ws.send(chunk)
            await asyncio.sleep(0.018)  # Pace slightly faster than real-time (20 ms)
        await ws.send(json.dumps({"type": "audio_end"}))

    async def handle_client(self, ws: ServerConnection) -> None:
        peer = ws.remote_address
        LOG.info("ESP32 connected: %s", peer)
        history: list[dict[str, str]] = []
        audio_buf = bytearray()
        recording = False

        try:
            async for msg in ws:
                if isinstance(msg, bytes):
                    if recording:
                        audio_buf.extend(msg)
                    continue

                try:
                    ev = json.loads(msg)
                except json.JSONDecodeError:
                    continue

                ev_type = ev.get("type")
                if ev_type == "hello":
                    LOG.info("Device hello: %s", ev)
                    await ws.send(json.dumps({"type": "state", "state": "idle", "activity": "none"}))
                elif ev_type == "ping":
                    await ws.send(json.dumps({"type": "pong"}))
                elif ev_type == "audio_start":
                    audio_buf.clear()
                    recording = True
                    LOG.info("Receiving mic audio...")
                elif ev_type == "audio_end":
                    recording = False
                    pcm_in = bytes(audio_buf)
                    audio_buf.clear()
                    dur_s = len(pcm_in) / (SAMPLE_RATE * SAMPLE_WIDTH)
                    LOG.info("Received %.2fs of audio (%d bytes)", dur_s, len(pcm_in))
                    if len(pcm_in) < FRAME_BYTES * 5:
                        await ws.send(json.dumps({"type": "state", "state": "idle", "activity": "none"}))
                        continue

                    await self._process_turn(ws, history, pcm_in)
        except websockets.ConnectionClosed:
            LOG.info("ESP32 disconnected: %s", peer)

    async def _process_turn(
        self, ws: ServerConnection, history: list[dict[str, str]], pcm_in: bytes
    ) -> None:
        try:
            await ws.send(json.dumps({"type": "state", "state": "idle", "activity": "think"}))
            transcript = await self.transcribe(pcm_in)
            LOG.info("STT: %r", transcript)
            if not transcript:
                await ws.send(json.dumps({"type": "state", "state": "idle", "activity": "none"}))
                return

            state, reply = await self.ask_llm(history, transcript)
            LOG.info("LLM [%s]: %s", state.upper(), reply)

            await ws.send(json.dumps({"type": "state", "state": state, "activity": "speak"}))
            pcm_out = await self.synthesize(reply, state)
            await self.stream_pcm_to_device(ws, pcm_out)

            # Let the YES/NO polyhedron morph linger briefly after speech finishes
            await asyncio.sleep(1.2)
            await ws.send(json.dumps({"type": "state", "state": "idle", "activity": "none"}))
        except Exception as exc:
            LOG.exception("Voice turn failed: %s", exc)
            await ws.send(json.dumps({"type": "state", "state": "no", "activity": "none"}))
            await asyncio.sleep(0.8)
            await ws.send(json.dumps({"type": "state", "state": "idle", "activity": "none"}))


def parse_args() -> RelayConfig:
    p = argparse.ArgumentParser(description="Tron Bit ESP32-C6 AI Voice Relay Server")
    p.add_argument("--host", default=os.getenv("BIT_HOST", "0.0.0.0"))
    p.add_argument("--port", type=int, default=int(os.getenv("BIT_PORT", "8765")))
    p.add_argument("--llm-url", default=os.getenv("BIT_LLM_URL", "http://127.0.0.1:8080/v1"))
    p.add_argument("--llm-model", default=os.getenv("BIT_LLM_MODEL", "Qwen/Qwen4-35B-A3B"))
    p.add_argument("--api-key", default=os.getenv("BIT_API_KEY", "no-key"))
    p.add_argument("--stt-url", default=os.getenv("BIT_STT_URL", "http://127.0.0.1:8081/v1/audio/transcriptions"))
    p.add_argument("--stt-model", default=os.getenv("BIT_STT_MODEL", "whisper-1"))
    p.add_argument("--tts-backend", choices=["auto", "openai", "piper", "tone"], default=os.getenv("BIT_TTS_BACKEND", "auto"))
    p.add_argument("--tts-url", default=os.getenv("BIT_TTS_URL", "http://127.0.0.1:8880/v1/audio/speech"))
    p.add_argument("--tts-model", default=os.getenv("BIT_TTS_MODEL", "kokoro"))
    p.add_argument("--tts-voice", default=os.getenv("BIT_TTS_VOICE", "af_heart"))
    p.add_argument("--piper-model", default=os.getenv("BIT_PIPER_MODEL", ""))
    p.add_argument("--mock", action="store_true", help="Run standalone mock AI + Bit chime synth (no LLM/STT/TTS needed)")
    a = p.parse_args()
    return RelayConfig(**vars(a))


async def run_server(cfg: RelayConfig) -> None:
    relay = BitRelay(cfg)
    LOG.info(
        "Bit Relay listening on ws://%s:%d/ws (mode=%s, llm=%s)",
        cfg.host, cfg.port, "MOCK" if cfg.mock else "LIVE", cfg.llm_url,
    )
    try:
        async with serve(relay.handle_client, cfg.host, cfg.port):
            await asyncio.Future()
    finally:
        await relay.close()


def main() -> None:
    logging.basicConfig(level=logging.INFO, format="%(asctime)s [%(levelname)s] %(name)s: %(message)s")
    cfg = parse_args()
    try:
        asyncio.run(run_server(cfg))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
