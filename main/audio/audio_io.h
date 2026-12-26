#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t audio_play_wav(const uint8_t *wav, size_t len);
esp_err_t audio_play_pcm16(const int16_t *samples, size_t count);
void audio_pa_enable(bool enable);
bool audio_is_tts_playing(void);

#ifdef __cplusplus
}
#endif
