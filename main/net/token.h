#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

void xz_music_token_load(void);
esp_err_t xz_music_token_save(const char *token);
const char *xz_music_token(void);
esp_err_t xz_music_token_endpoint(uint32_t session_id, const uint8_t *inbuf, ssize_t inlen, uint8_t **outbuf, ssize_t *outlen, void *priv_data);

#ifdef __cplusplus
}
#endif
