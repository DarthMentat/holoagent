#pragma once

#include <stdint.h>

typedef enum {
    BIT_STATE_IDLE = 0, // Cyan icosahedron
    BIT_STATE_YES  = 1, // Golden-yellow octahedron
    BIT_STATE_NO   = 2, // Crimson spiky star polyhedron
    BIT_STATE_COUNT
} bit_state_t;

typedef enum {
    BIT_ACT_NONE   = 0,
    BIT_ACT_LISTEN = 1, // Mic streaming to AI server
    BIT_ACT_THINK  = 2, // Waiting for STT + LLM response
    BIT_ACT_SPEAK  = 3, // Playing TTS audio out speaker
} bit_activity_t;

void bit_renderer_init(void);
void bit_renderer_set_state(bit_state_t state);
bit_state_t bit_renderer_get_state(void);
void bit_renderer_set_activity(bit_activity_t activity);
void bit_renderer_set_audio_level(uint8_t level_0_255);
void bit_renderer_render_frame(uint16_t *fb_rgb565, uint32_t dt_ms);
