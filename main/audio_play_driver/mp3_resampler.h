#pragma once

#include <stddef.h>
#include <stdint.h>

#define MP3_RESAMPLER_SRC_RATE 44100u
#define MP3_RESAMPLER_DST_RATE 16000u

typedef struct {
    uint32_t phase_q16;
} mp3_resampler_t;

void mp3_resampler_reset(mp3_resampler_t *rs);

/* Resample stereo int16 frames from MP3 44.1 kHz to board 16 kHz.
 * Returns the number of output frames written, or 0 when dst_frames is too
 * small for the requested input block. */
size_t mp3_resampler_process(mp3_resampler_t *rs,
                             const int16_t *src, size_t in_frames,
                             int16_t *dst, size_t dst_frames);
