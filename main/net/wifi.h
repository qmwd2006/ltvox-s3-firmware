#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ltvox_wifi_start(void);
bool ltvox_wifi_connected(void);
esp_err_t ltvox_wifi_reset(void);

#ifdef __cplusplus
}
#endif
