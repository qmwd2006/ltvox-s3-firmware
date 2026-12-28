#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdint.h>
#include "wav_format.h"

static void fail(const char *name)
{
    printf("FAIL: %s\n", name);
    exit(1);
}

static void check(int cond, const char *name)
{
    if (!cond) fail(name);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

static size_t build_wav(uint8_t *out, uint16_t channels, uint32_t rate,
                       uint16_t bits, size_t frames, int extra_pad_chunk)
{
    size_t pos = 0;
    out[pos++] = 'R'; out[pos++] = 'I'; out[pos++] = 'F'; out[pos++] = 'F';
    put32(out + pos, 0); pos += 4;
    out[pos++] = 'W'; out[pos++] = 'A'; out[pos++] = 'V'; out[pos++] = 'E';

    if (extra_pad_chunk) {
        out[pos++] = 'J'; out[pos++] = 'U'; out[pos++] = 'N'; out[pos++] = 'K';
        put32(out + pos, 3); pos += 4;
        out[pos++] = 'x'; out[pos++] = 'y'; out[pos++] = 'z';
        out[pos++] = 0;
    }

    out[pos++] = 'f'; out[pos++] = 'm'; out[pos++] = 't'; out[pos++] = ' ';
    put32(out + pos, 16); pos += 4;
    put16(out + pos, 1); pos += 2;
    put16(out + pos, channels); pos += 2;
    put32(out + pos, rate); pos += 4;
    put32(out + pos, rate * channels * (bits / 8)); pos += 4;
    put16(out + pos, (uint16_t)(channels * (bits / 8))); pos += 2;
    put16(out + pos, bits); pos += 2;

    out[pos++] = 'd'; out[pos++] = 'a'; out[pos++] = 't'; out[pos++] = 'a';
    put32(out + pos, (uint32_t)(frames * channels * 2)); pos += 4;
    for (size_t i = 0; i < frames * channels; i++) {
        put16(out + pos, (uint16_t)(i & 0x7fff));
        pos += 2;
    }
    return pos;
}

int main(void)
{
    uint8_t wav[512] = {0};
    xz_music_wav_t wav_po = {0};

    size_t len = build_wav(wav, 1, 16000, 16, 8, 0);
    check(xz_music_wav_parse(wav, len, &wav_po), "mono wav parse");
    check(wav_po.channels == 1 && wav_po.rate == 16000 && wav_po.bits == 16, "mono fields");
    check(wav_po.frames == 8 && wav_po.pcm_len == 16, "mono frames");
    check(wav_po.pcm == wav + 44, "mono pcm pointer");

    len = build_wav(wav, 2, 16000, 16, 16, 1);
    check(xz_music_wav_parse(wav, len, &wav_po), "stereo padded chunk parse");
    check(wav_po.channels == 2 && wav_po.frames == 16 && wav_po.pcm_len == 64, "stereo fields");

    wav[0] = 'X';
    check(!xz_music_wav_parse(wav, len, &wav_po), "bad riff rejected");
    wav[0] = 'R';
    wav[8] = 'X';
    check(!xz_music_wav_parse(wav, len, &wav_po), "bad wave rejected");

    len = build_wav(wav, 1, 16000, 16, 8, 0);
    check(!xz_music_wav_parse(wav, len - 5, &wav_po), "truncated data rejected");
    check(!xz_music_wav_parse(NULL, 0, &wav_po), "null wav rejected");

    printf("PASS: wav_format tests\n");
    return 0;
}
