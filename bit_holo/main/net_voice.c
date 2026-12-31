#include "net_voice.h"
#include "audio.h"
#include "bit_renderer.h"
#include "board_pins.h"

#include "cJSON.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_websocket_client.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "net_voice";

static esp_websocket_client_handle_t s_ws = NULL;
static volatile bool s_configured = false;
static volatile bool s_wifi_connected = false;
static volatile bool s_ws_connected = false;
static volatile bool s_streaming_mic = false;

static void send_json_text(const char *json_str)
{
    if (s_ws && s_ws_connected && esp_websocket_client_is_connected(s_ws)) {
        esp_websocket_client_send_text(s_ws, json_str, (int)strlen(json_str), pdMS_TO_TICKS(100));
    }
}

static void handle_server_json(const char *data, int len)
{
    if (!data || len <= 0) {
        return;
    }
    char *buf = malloc((size_t)len + 1);
    if (!buf) {
        return;
    }
    memcpy(buf, data, (size_t)len);
    buf[len] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        return;
    }

    const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (cJSON_IsString(type) && type->valuestring) {
        if (strcmp(type->valuestring, "state") == 0) {
            const cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "state");
            if (cJSON_IsString(st) && st->valuestring) {
                if (strcmp(st->valuestring, "yes") == 0) {
                    bit_renderer_set_state(BIT_STATE_YES);
                } else if (strcmp(st->valuestring, "no") == 0) {
                    bit_renderer_set_state(BIT_STATE_NO);
                } else if (strcmp(st->valuestring, "idle") == 0) {
                    bit_renderer_set_state(BIT_STATE_IDLE);
                }
            }
            const cJSON *act = cJSON_GetObjectItemCaseSensitive(root, "activity");
            if (cJSON_IsString(act) && act->valuestring) {
                if (strcmp(act->valuestring, "listen") == 0) {
                    bit_renderer_set_activity(BIT_ACT_LISTEN);
                } else if (strcmp(act->valuestring, "think") == 0) {
                    bit_renderer_set_activity(BIT_ACT_THINK);
                } else if (strcmp(act->valuestring, "speak") == 0) {
                    bit_renderer_set_activity(BIT_ACT_SPEAK);
                } else {
                    bit_renderer_set_activity(BIT_ACT_NONE);
                }
            }
        } else if (strcmp(type->valuestring, "audio_start") == 0) {
            bit_renderer_set_activity(BIT_ACT_SPEAK);
        } else if (strcmp(type->valuestring, "audio_end") == 0) {
            // Playback task will finish draining the ringbuffer naturally
            ESP_LOGI(TAG, "Server finished audio stream");
        }
    }

    cJSON_Delete(root);
}

static void ws_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        s_ws_connected = true;
        ESP_LOGI(TAG, "WebSocket connected to AI relay");
        send_json_text("{\"type\":\"hello\",\"device\":\"esp32-c6-bit\",\"sample_rate\":16000,\"channels\":1,\"bits\":16}");
        break;

    case WEBSOCKET_EVENT_DISCONNECTED:
        s_ws_connected = false;
        s_streaming_mic = false;
        bit_renderer_set_activity(BIT_ACT_NONE);
        ESP_LOGW(TAG, "WebSocket disconnected");
        break;

    case WEBSOCKET_EVENT_DATA:
        if (data->op_code == 0x01) {
            // Text JSON control frame
            handle_server_json((const char *)data->data_ptr, data->data_len);
        } else if (data->op_code == 0x02) {
            // Binary 16 kHz 16-bit LE mono PCM audio frame for MAX98357A speaker
            audio_play_enqueue((const uint8_t *)data->data_ptr, (size_t)data->data_len);
        }
        break;

    case WEBSOCKET_EVENT_ERROR:
        ESP_LOGW(TAG, "WebSocket error");
        break;

    default:
        break;
    }
}

static void start_websocket_client(void)
{
#ifdef CONFIG_BIT_SERVER_URI
    if (s_ws) {
        return;
    }
    esp_websocket_client_config_t ws_cfg = {
        .uri = CONFIG_BIT_SERVER_URI,
        .reconnect_timeout_ms = 3000,
        .network_timeout_ms = 5000,
        .buffer_size = 2048,
    };
    s_ws = esp_websocket_client_init(&ws_cfg);
    if (!s_ws) {
        ESP_LOGE(TAG, "Failed to init WebSocket client");
        return;
    }
    esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, ws_event_handler, NULL);
    esp_websocket_client_start(s_ws);
    ESP_LOGI(TAG, "Connecting WebSocket -> %s", CONFIG_BIT_SERVER_URI);
#endif
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_connected = false;
        s_ws_connected = false;
        ESP_LOGW(TAG, "Wi-Fi disconnected, retrying...");
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        s_wifi_connected = true;
        ESP_LOGI(TAG, "Wi-Fi connected, IP: " IPSTR, IP2STR(&event->ip_info.ip));
        start_websocket_client();
    }
}

static uint32_t pcm_rms(const int16_t *samples, size_t count)
{
    uint64_t sum = 0;
    for (size_t i = 0; i < count; i++) {
        int32_t v = samples[i];
        sum += (uint64_t)(v * v);
    }
    uint32_t mean = (uint32_t)(sum / (count ? count : 1));
    uint32_t r = 0, bit = 1UL << 30;
    while (bit > mean) bit >>= 2;
    while (bit != 0) {
        if (mean >= r + bit) {
            mean -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

static void voice_tx_task(void *arg)
{
    (void)arg;
    static int16_t pcm[AUDIO_FRAME_SAMPLES];
    bool active = false;
    int silence_frames = 0;

    while (1) {
        if (!s_ws_connected || !audio_is_ready()) {
            if (active) {
                active = false;
                s_streaming_mic = false;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        size_t n = audio_read_pcm16(pcm, AUDIO_FRAME_SAMPLES, 40);
        if (n == 0) {
            continue;
        }

        // Push-to-talk via BOOT button (active-low)
        bool ptt_held = (gpio_get_level(PIN_BOOT_BTN) == 0);
        bool vad_triggered = false;

#ifdef CONFIG_BIT_VAD_ENABLED
        if (!audio_is_playing()) {
            uint32_t rms = pcm_rms(pcm, n);
            if (rms >= CONFIG_BIT_VAD_THRESHOLD) {
                vad_triggered = true;
                silence_frames = 0;
            } else if (active && !ptt_held) {
                silence_frames++;
                if (silence_frames < 35) { // ~700 ms hangover
                    vad_triggered = true;
                }
            }
        }
#else
        (void)pcm_rms;
        (void)silence_frames;
#endif

        bool want_stream = ptt_held || vad_triggered;

        if (want_stream && !active) {
            active = true;
            s_streaming_mic = true;
            audio_play_flush(); // Barge-in: stop current playback if user speaks
            bit_renderer_set_state(BIT_STATE_IDLE);
            bit_renderer_set_activity(BIT_ACT_LISTEN);
            send_json_text("{\"type\":\"audio_start\",\"sample_rate\":16000,\"channels\":1,\"bits\":16}");
            ESP_LOGI(TAG, "Mic stream -> START");
        }

        if (active) {
            if (want_stream) {
                esp_websocket_client_send_bin(
                    s_ws, (const char *)pcm, (int)(n * sizeof(int16_t)), pdMS_TO_TICKS(100)
                );
            } else {
                active = false;
                s_streaming_mic = false;
                bit_renderer_set_activity(BIT_ACT_THINK);
                send_json_text("{\"type\":\"audio_end\"}");
                ESP_LOGI(TAG, "Mic stream -> END");
            }
        }
    }
}

esp_err_t net_voice_init(void)
{
#if !defined(CONFIG_BIT_WIFI_ENABLED)
    ESP_LOGI(TAG, "Wi-Fi voice relay disabled via menuconfig");
    return ESP_OK;
#else
    if (strlen(CONFIG_BIT_WIFI_SSID) == 0) {
        ESP_LOGW(TAG, "CONFIG_BIT_WIFI_SSID is empty — running in offline hologram demo mode");
        return ESP_OK;
    }

    s_configured = true;

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_config_t wifi_cfg = { 0 };
    strncpy((char *)wifi_cfg.sta.ssid, CONFIG_BIT_WIFI_SSID, sizeof(wifi_cfg.sta.ssid) - 1);
    strncpy((char *)wifi_cfg.sta.password, CONFIG_BIT_WIFI_PASSWORD, sizeof(wifi_cfg.sta.password) - 1);
    wifi_cfg.sta.threshold.authmode = strlen(CONFIG_BIT_WIFI_PASSWORD) > 0
                                      ? WIFI_AUTH_WPA2_PSK
                                      : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    xTaskCreate(voice_tx_task, "voice_tx", 4096, NULL, 4, NULL);
    ESP_LOGI(TAG, "Wi-Fi STA connecting to '%s'", CONFIG_BIT_WIFI_SSID);
    return ESP_OK;
#endif
}

bool net_voice_is_configured(void)
{
    return s_configured;
}

bool net_voice_is_connected(void)
{
    return s_ws_connected;
}

bool net_voice_is_streaming_mic(void)
{
    return s_streaming_mic;
}
