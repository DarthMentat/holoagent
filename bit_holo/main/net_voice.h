#pragma once

#include "esp_err.h"
#include <stdbool.h>

esp_err_t net_voice_init(void);
bool net_voice_is_configured(void);
bool net_voice_is_connected(void);
bool net_voice_is_streaming_mic(void);
