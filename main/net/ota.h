#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ltvox_ota_start(const char *path);
const char *ltvox_ota_version(void);

#ifdef __cplusplus
}
#endif
