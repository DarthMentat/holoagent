#include "audio.h"
#include "bit_renderer.h"
#include "board_pins.h"
#include "display.h"
#include "net_voice.h"

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "bit_holo";

static void boot_button_init(void)
{
    gpio_config_t btn_cfg = {
        .pin_bit_mask = 1ULL << PIN_BOOT_BTN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_cfg));
}

void app_main(void)
{
    ESP_LOGI(TAG, "Starting Tron Bit hologram assistant on Waveshare ESP32-C6-LCD-1.47");

    boot_button_init();
    ESP_ERROR_CHECK(display_init());
    bit_renderer_init();
    ESP_ERROR_CHECK(audio_init());
    ESP_ERROR_CHECK(net_voice_init());

    // Double-buffered 172x172 RGB565 framebuffers in DMA-capable SRAM (~59 KB each)
    uint16_t *fbs[2] = {
        heap_caps_calloc(HOLO_SIZE * HOLO_SIZE, sizeof(uint16_t), MALLOC_CAP_DMA),
        heap_caps_calloc(HOLO_SIZE * HOLO_SIZE, sizeof(uint16_t), MALLOC_CAP_DMA),
    };
    if (!fbs[0] || !fbs[1]) {
        ESP_LOGE(TAG, "Failed to allocate double hologram framebuffers (%u B each)",
                 (unsigned)(HOLO_SIZE * HOLO_SIZE * sizeof(uint16_t)));
        return;
    }
    int cur_fb = 0;

    int64_t last_us = esp_timer_get_time();
    int64_t last_fps_log_us = last_us;
    int64_t last_auto_cycle_us = last_us;
    uint32_t frame_count = 0;
    int prev_btn = 1;
    bool auto_cycle = !net_voice_is_configured();

    while (1) {
        int64_t now_us = esp_timer_get_time();
        uint32_t dt_ms = (uint32_t)((now_us - last_us) / 1000);
        if (dt_ms == 0) {
            dt_ms = 1;
        }
        last_us = now_us;

        bool connected = net_voice_is_connected();

        if (connected) {
            // Online AI mode: BOOT button is Push-To-Talk (handled in voice_tx_task);
            // feed live speaker or mic RMS energy into the Bit hologram.
            uint8_t lvl = audio_is_playing()
                              ? audio_get_playback_level()
                              : (net_voice_is_streaming_mic() ? audio_get_mic_level() : 0);
            bit_renderer_set_audio_level(lvl);
            prev_btn = gpio_get_level(PIN_BOOT_BTN);
        } else {
            // Offline demo mode: BOOT cycles IDLE -> YES -> NO
            bit_renderer_set_audio_level(0);
            int btn = gpio_get_level(PIN_BOOT_BTN);
            if (prev_btn == 1 && btn == 0) {
                auto_cycle = false;
                bit_state_t next = (bit_state_t)((bit_renderer_get_state() + 1) % BIT_STATE_COUNT);
                bit_renderer_set_state(next);
                ESP_LOGI(TAG, "Manual state -> %d", (int)next);
            }
            prev_btn = btn;

            if (auto_cycle && (now_us - last_auto_cycle_us) >= 4000000LL) {
                last_auto_cycle_us = now_us;
                bit_state_t next = (bit_state_t)((bit_renderer_get_state() + 1) % BIT_STATE_COUNT);
                bit_renderer_set_state(next);
            }
        }

        bit_renderer_render_frame(fbs[cur_fb], dt_ms);
        display_flush_holo(fbs[cur_fb]);
        cur_fb ^= 1;

        frame_count++;
        if ((now_us - last_fps_log_us) >= 5000000LL) {
            float fps = (frame_count * 1000000.0f) / (float)(now_us - last_fps_log_us);
            ESP_LOGI(TAG, "FPS: %.1f | ws: %s | free heap: %lu B",
                     fps, connected ? "UP" : "offline",
                     (unsigned long)esp_get_free_heap_size());
            frame_count = 0;
            last_fps_log_us = now_us;
        }

        // Yield briefly to keep watchdog, Wi-Fi, and I2S tasks responsive
        vTaskDelay(1);
    }
}
