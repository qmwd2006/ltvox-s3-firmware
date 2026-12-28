#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t xz_music_wifi_start(void);
bool xz_music_wifi_connected(void);
esp_err_t xz_music_wifi_reset(void);

#ifdef __cplusplus
}
#endif
