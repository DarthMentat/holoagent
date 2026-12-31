#include "audio.h"
#include "board_pins.h"

#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <math.h>
#include <string.h>

static const char *TAG = "audio";

#define PLAYBACK_BUF_BYTES      (16 * 1024) // ~512 ms @ 16 kHz 16-bit mono
#define I2S_CHUNK_SAMPLES       AUDIO_FRAME_SAMPLES

static i2s_chan_handle_t s_tx_chan = NULL;
static i2s_chan_handle_t s_rx_chan = NULL;
static StreamBufferHandle_t s_play_buf = NULL;
static volatile bool s_ready = false;
static volatile bool s_playing = false;
static volatile uint8_t s_mic_level = 0;
static volatile uint8_t s_play_level = 0;

static uint8_t compute_level_u8(const int16_t *samples, size_t count)
{
    if (count == 0) {
        return 0;
    }
    uint64_t sum_sq = 0;
    for (size_t i = 0; i < count; i++) {
        int32_t v = samples[i];
        sum_sq += (uint64_t)(v * v);
    }
    uint32_t mean_sq = (uint32_t)(sum_sq / count);
    // Fast integer sqrt
    uint32_t rms = 0;
    uint32_t bit = 1UL << 30;
    while (bit > mean_sq) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (mean_sq >= rms + bit) {
            mean_sq -= rms + bit;
            rms = (rms >> 1) + bit;
        } else {
            rms >>= 1;
        }
        bit >>= 2;
    }
    // Map conversational speech RMS (0..6500) -> 0..255
    uint32_t lvl = (rms * 255U) / 6500U;
    return (lvl > 255U) ? 255U : (uint8_t)lvl;
}

static void audio_tx_task(void *arg)
{
    (void)arg;
    static int16_t pcm16[I2S_CHUNK_SAMPLES];
    static int32_t i2s32[I2S_CHUNK_SAMPLES];

#ifdef CONFIG_BIT_SPEAKER_VOLUME_PCT
    const int32_t vol_pct = CONFIG_BIT_SPEAKER_VOLUME_PCT;
#else
    const int32_t vol_pct = 70;
#endif

    while (1) {
        size_t got = xStreamBufferReceive(
            s_play_buf, pcm16, sizeof(pcm16), pdMS_TO_TICKS(40)
        );
        if (got >= sizeof(int16_t)) {
            size_t n = got / sizeof(int16_t);
            s_playing = true;
            s_play_level = compute_level_u8(pcm16, n);

            // Convert 16-bit PCM -> 32-bit left-aligned Philips I2S slot for MAX98357A
            for (size_t i = 0; i < n; i++) {
                int32_t scaled = ((int32_t)pcm16[i] * vol_pct) / 100;
                i2s32[i] = scaled << 16;
            }
            size_t written = 0;
            i2s_channel_write(s_tx_chan, i2s32, n * sizeof(int32_t), &written, pdMS_TO_TICKS(100));
        } else {
            if (s_playing) {
                // Feed one silent frame so MAX98357A cleanly returns to zero
                memset(i2s32, 0, sizeof(i2s32));
                size_t written = 0;
                i2s_channel_write(s_tx_chan, i2s32, sizeof(i2s32), &written, pdMS_TO_TICKS(50));
                s_playing = false;
            }
            s_play_level = 0;
        }
    }
}

esp_err_t audio_init(void)
{
#ifndef CONFIG_BIT_AUDIO_ENABLED
    ESP_LOGI(TAG, "I2S audio disabled via menuconfig");
    return ESP_OK;
#else
    // Full-duplex I2S_NUM_0: shared BCLK/WS for MAX98357A (TX) + INMP441 (RX)
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = I2S_CHUNK_SAMPLES;
    chan_cfg.auto_clear = true;

    esp_err_t err = i2s_new_channel(&chan_cfg, &s_tx_chan, &s_rx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        return err;
    }

    // 32-bit Philips I2S mono (LEFT slot): matches INMP441 (L/R=GND) & MAX98357A cleanly
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO
        ),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_I2S_BCLK,
            .ws   = PIN_I2S_WS,
            .dout = PIN_I2S_DOUT,
            .din  = PIN_I2S_DIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;

    err = i2s_channel_init_std_mode(s_tx_chan, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TX init failed: %s", esp_err_to_name(err));
        return err;
    }
    err = i2s_channel_init_std_mode(s_rx_chan, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RX init failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_ERROR_CHECK(i2s_channel_enable(s_tx_chan));
    ESP_ERROR_CHECK(i2s_channel_enable(s_rx_chan));

    s_play_buf = xStreamBufferCreate(PLAYBACK_BUF_BYTES, AUDIO_FRAME_BYTES);
    if (!s_play_buf) {
        ESP_LOGE(TAG, "Failed to allocate audio playback buffer");
        return ESP_ERR_NO_MEM;
    }

    xTaskCreate(audio_tx_task, "audio_tx", 3072, NULL, 5, NULL);
    s_ready = true;
    ESP_LOGI(TAG, "Full-duplex I2S ready (%d Hz, BCLK=%d WS=%d DOUT=%d DIN=%d)",
             AUDIO_SAMPLE_RATE, PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_DOUT, PIN_I2S_DIN);
    return ESP_OK;
#endif
}

bool audio_is_ready(void)
{
    return s_ready;
}

size_t audio_read_pcm16(int16_t *dst, size_t max_samples, uint32_t timeout_ms)
{
    if (!s_ready || !s_rx_chan || !dst || max_samples == 0) {
        return 0;
    }
    int32_t raw[I2S_CHUNK_SAMPLES];
    size_t want = (max_samples > I2S_CHUNK_SAMPLES) ? I2S_CHUNK_SAMPLES : max_samples;
    size_t bytes_read = 0;

    esp_err_t err = i2s_channel_read(
        s_rx_chan, raw, want * sizeof(int32_t), &bytes_read, pdMS_TO_TICKS(timeout_ms)
    );
    if (err != ESP_OK || bytes_read < sizeof(int32_t)) {
        return 0;
    }

    size_t n = bytes_read / sizeof(int32_t);
    // INMP441 delivers 24-bit signed audio MSB-aligned in 32-bit slot; >>14 gives +12 dB gain
    for (size_t i = 0; i < n; i++) {
        int32_t s = raw[i] >> 14;
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        dst[i] = (int16_t)s;
    }
    s_mic_level = compute_level_u8(dst, n);
    return n;
}

size_t audio_play_enqueue(const uint8_t *pcm_bytes, size_t len)
{
    if (!s_ready || !s_play_buf || !pcm_bytes || len == 0) {
        return 0;
    }
    return xStreamBufferSend(s_play_buf, pcm_bytes, len, pdMS_TO_TICKS(20));
}

void audio_play_flush(void)
{
    if (s_play_buf) {
        xStreamBufferReset(s_play_buf);
    }
    s_playing = false;
    s_play_level = 0;
}

bool audio_is_playing(void)
{
    return s_playing;
}

uint8_t audio_get_mic_level(void)
{
    return s_mic_level;
}

uint8_t audio_get_playback_level(void)
{
    return s_play_level;
}
