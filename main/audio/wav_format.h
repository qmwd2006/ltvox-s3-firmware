#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint16_t channels;
    uint16_t bits;
    uint32_t rate;
    const uint8_t *pcm;
    size_t pcm_len;
    size_t frames;
} xz_music_wav_t;

/* Parse RIFF/WAVE PCM container. Returns 1 when a valid fmt/data pair was
 * found, 0 otherwise. */
int xz_music_wav_parse(const uint8_t *wav, size_t len, xz_music_wav_t *out);
