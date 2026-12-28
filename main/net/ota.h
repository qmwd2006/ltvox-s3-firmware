#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t xz_music_ota_start(const char *path);
const char *xz_music_ota_version(void);

#ifdef __cplusplus
}
#endif
