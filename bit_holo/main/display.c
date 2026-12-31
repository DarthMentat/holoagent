#include "display.h"
#include "board_pins.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "display";

static esp_lcd_panel_handle_t s_panel = NULL;
static SemaphoreHandle_t s_trans_done_sem = NULL;

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t panel_io,
                                          esp_lcd_panel_io_event_data_t *edata,
                                          void *user_ctx)
{
    BaseType_t high_task_awoken = pdFALSE;
    if (s_trans_done_sem) {
        xSemaphoreGiveFromISR(s_trans_done_sem, &high_task_awoken);
    }
    return high_task_awoken == pdTRUE;
}

static void backlight_init(void)
{
    ledc_timer_config_t timer_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_cfg));

    ledc_channel_config_t ch_cfg = {
        .gpio_num = PIN_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ch_cfg));
}

void display_set_backlight(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    uint32_t duty = (percent * 255U) / 100U;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static void clear_full_screen_black(void)
{
    // Clear in 32-line strips to avoid allocating a full 172x320 buffer
    const int strip_lines = 32;
    size_t strip_bytes = LCD_H_RES * strip_lines * sizeof(uint16_t);
    uint16_t *zero_buf = heap_caps_calloc(1, strip_bytes, MALLOC_CAP_DMA);
    if (!zero_buf) {
        ESP_LOGW(TAG, "Failed to alloc clear strip");
        return;
    }

    for (int y = 0; y < LCD_V_RES; y += strip_lines) {
        int h = (y + strip_lines <= LCD_V_RES) ? strip_lines : (LCD_V_RES - y);
        xSemaphoreTake(s_trans_done_sem, portMAX_DELAY);
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_H_RES, y + h, zero_buf);
    }
    // Wait for the final strip DMA to complete before freeing zero_buf
    xSemaphoreTake(s_trans_done_sem, portMAX_DELAY);
    xSemaphoreGive(s_trans_done_sem);

    heap_caps_free(zero_buf);
}

esp_err_t display_init(void)
{
    backlight_init();

    s_trans_done_sem = xSemaphoreCreateBinary();
    configASSERT(s_trans_done_sem != NULL);
    xSemaphoreGive(s_trans_done_sem);

    spi_bus_config_t buscfg = {
        .sclk_io_num = PIN_LCD_SCLK,
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = HOLO_SIZE * HOLO_SIZE * sizeof(uint16_t) + 8,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = PIN_LCD_DC,
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = LCD_SPI_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
        .on_color_trans_done = on_color_trans_done,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io_handle));

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io_handle, &panel_config, &s_panel));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, LCD_X_GAP, LCD_Y_GAP));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, HOLO_MIRROR_X, HOLO_MIRROR_Y));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));

    clear_full_screen_black();
    display_set_backlight(85);

    ESP_LOGI(TAG, "ST7789 initialized (%dx%d, holo viewport %dx%d @ y=%d, mirror_x=%d)",
             LCD_H_RES, LCD_V_RES, HOLO_SIZE, HOLO_SIZE, HOLO_Y_OFFSET, HOLO_MIRROR_X);
    return ESP_OK;
}

void display_flush_holo(uint16_t *rgb565_native_buf)
{
    // ST7789 expects big-endian RGB565 over 8-bit SPI
    const size_t count = HOLO_SIZE * HOLO_SIZE;
    for (size_t i = 0; i < count; i++) {
        uint16_t p = rgb565_native_buf[i];
        rgb565_native_buf[i] = (uint16_t)((p >> 8) | (p << 8));
    }

    // Wait for previous frame's DMA transfer to finish before queuing the next one
    xSemaphoreTake(s_trans_done_sem, portMAX_DELAY);

    esp_lcd_panel_draw_bitmap(
        s_panel,
        0,
        HOLO_Y_OFFSET,
        HOLO_SIZE,
        HOLO_Y_OFFSET + HOLO_SIZE,
        rgb565_native_buf
    );
}
