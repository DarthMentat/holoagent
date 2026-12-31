#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AUDIO_SAMPLE_RATE       16000
#define AUDIO_FRAME_MS          20
#define AUDIO_FRAME_SAMPLES     ((AUDIO_SAMPLE_RATE * AUDIO_FRAME_MS) / 1000) // 320 samples
#define AUDIO_FRAME_BYTES       (AUDIO_FRAME_SAMPLES * sizeof(int16_t))       // 640 bytes

esp_err_t audio_init(void);
bool audio_is_ready(void);

// Read 16-bit mono PCM samples from INMP441 microphone (returns samples read)
size_t audio_read_pcm16(int16_t *dst, size_t max_samples, uint32_t timeout_ms);

// Non-blocking enqueue of 16-bit mono PCM bytes to MAX98357A playback ringbuffer
size_t audio_play_enqueue(const uint8_t *pcm_bytes, size_t len);
void audio_play_flush(void);
bool audio_is_playing(void);

// Smoothed RMS energy levels (0..255) for Bit hologram reactivity
uint8_t audio_get_mic_level(void);
uint8_t audio_get_playback_level(void);
