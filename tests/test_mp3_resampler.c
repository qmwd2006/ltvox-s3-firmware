#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdint.h>
#include "mp3_resampler.h"

static void fail(const char *name)
{
    printf("FAIL: %s\n", name);
    exit(1);
}

static void check(int cond, const char *name)
{
    if (!cond) fail(name);
}

static void fill_tone(int16_t *src, size_t frames, int16_t l, int16_t r)
{
    for (size_t i = 0; i < frames; i++) {
        src[i * 2] = l;
        src[i * 2 + 1] = r;
    }
}

int main(void)
{
    const size_t total_in = 44100;
    int16_t *src = malloc((size_t)total_in * 2 * sizeof(int16_t));
    int16_t *dst = malloc((size_t)total_in * 2 * sizeof(int16_t));
    if (!src || !dst) fail("alloc");

    fill_tone(src, total_in, 1000, -1000);

    mp3_resampler_t rs = {0};
    mp3_resampler_reset(&rs);
    check(rs.phase_q16 == 0, "reset phase");

    size_t out = mp3_resampler_process(&rs, src, total_in, dst, total_in);
    check(out >= 15998 && out <= 16002, "1s 44100 -> ~16000 frames");
    for (size_t i = 0; i < out; i++) {
        if (dst[i * 2] != 1000 || dst[i * 2 + 1] != -1000) {
            fail("constant stereo preservation");
        }
    }

    mp3_resampler_reset(&rs);
    const size_t chunks[] = {1, 7, 1024, 1152, 3333, 17, 4608, 333, 511};
    size_t off = 0;
    size_t total_chunked = 0;
    size_t ci = 0;
    while (off < total_in) {
        size_t n = chunks[ci % (sizeof(chunks) / sizeof(chunks[0]))];
        ci++;
        if (n > total_in - off) n = total_in - off;
        size_t got = mp3_resampler_process(&rs, src + off * 2, n,
                                           dst + total_chunked * 2,
                                           total_in - total_chunked);
        check(got > 0, "chunked block produces frames");
        total_chunked += got;
        off += n;
    }
    size_t diff = total_chunked > out ? total_chunked - out : out - total_chunked;
    check(diff <= 2, "phase continuity across chunk boundaries");

    mp3_resampler_t small = {0};
    int16_t guard_out[4] = {0, 0, 0, 0};
    size_t g = mp3_resampler_process(&small, src, 1152, guard_out, 1);
    check(g == 0, "undersized output buffer rejected");
    check(small.phase_q16 == 0, "rejected block keeps phase");

    check(mp3_resampler_process(&small, src, 0, guard_out, 2) == 0, "zero input");
    check(mp3_resampler_process(&small, NULL, 10, guard_out, 2) == 0, "null input");

    int16_t ramp_src[8] = {0, 0, 1000, -1000, 2000, -2000, 3000, -3000};
    int16_t ramp_dst[8] = {0};
    mp3_resampler_reset(&small);
    size_t r = mp3_resampler_process(&small, ramp_src, 4, ramp_dst, 8);
    check(r >= 1 && r <= 3, "short ramp output bounds");

    free(src);
    free(dst);
    printf("PASS: mp3_resampler tests\n");
    return 0;
}
