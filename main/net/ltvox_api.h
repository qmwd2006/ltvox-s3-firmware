#pragma once

#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t xz_music_api_voice(const uint8_t *wav, size_t wav_len, cJSON **response);
esp_err_t xz_music_api_download(const char *path, const char *dest_path);
esp_err_t xz_music_api_player(const char *action, int value, cJSON **response);
esp_err_t xz_music_api_progress(int position_ms, int duration_ms);
esp_err_t xz_music_api_state(cJSON **response);
esp_err_t xz_music_api_get_memory(const char *path, uint8_t **data, size_t *len);
void xz_music_api_free_response(cJSON *response);

#ifdef __cplusplus
}
#endif
