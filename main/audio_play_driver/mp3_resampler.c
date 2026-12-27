#include "mp3_resampler.h"

void mp3_resampler_reset(mp3_resampler_t *rs)
{
    if (rs) rs->phase_q16 = 0;
}

size_t mp3_resampler_process(mp3_resampler_t *rs,
                             const int16_t *src, size_t in_frames,
                             int16_t *dst, size_t dst_frames)
{
    if (!rs || !src || !dst || in_frames <= 0) return 0;

    const uint32_t step_q16 =
        (uint32_t)(((uint64_t)MP3_RESAMPLER_SRC_RATE << 16) / MP3_RESAMPLER_DST_RATE);
    const uint64_t end_q16 = (uint64_t)in_frames << 16;
    const size_t max_out =
        (size_t)(((uint64_t)in_frames * MP3_RESAMPLER_DST_RATE) / MP3_RESAMPLER_SRC_RATE) + 2;
    if (dst_frames < max_out) return 0;

    uint64_t pos_q16 = rs->phase_q16;
    size_t out_frames = 0;

    while (pos_q16 < end_q16 && out_frames < dst_frames) {
        size_t i = (size_t)(pos_q16 >> 16);
        uint32_t frac = (uint32_t)(pos_q16 & 0xffffu);
        int32_t l = src[i * 2];
        int32_t r = src[i * 2 + 1];
        if (i + 1 < in_frames) {
            int32_t ln = src[(i + 1) * 2];
            int32_t rn = src[(i + 1) * 2 + 1];
            l += (int32_t)(((int64_t)(ln - l) * frac) >> 16);
            r += (int32_t)(((int64_t)(rn - r) * frac) >> 16);
        }
        dst[out_frames * 2] = (int16_t)l;
        dst[out_frames * 2 + 1] = (int16_t)r;
        out_frames++;
        pos_q16 += step_q16;
    }

    rs->phase_q16 = (uint32_t)(pos_q16 - end_q16);
    return out_frames;
}
