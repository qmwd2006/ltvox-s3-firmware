#include "wav_format.h"

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int tag_eq(const uint8_t *p, const char *tag)
{
    return p[0] == (uint8_t)tag[0] && p[1] == (uint8_t)tag[1] &&
           p[2] == (uint8_t)tag[2] && p[3] == (uint8_t)tag[3];
}

int xz_music_wav_parse(const uint8_t *wav, size_t len, xz_music_wav_t *out)
{
    if (!wav || !out || len < 12) return 0;
    if (!tag_eq(wav, "RIFF") || !tag_eq(wav + 8, "WAVE")) return 0;

    xz_music_wav_t wav_po = {0};
    size_t pos = 12;
    while (pos + 8 <= len) {
        const uint8_t *chunk = wav + pos;
        uint32_t chunk_len = le32(chunk + 4);
        pos += 8;
        if ((size_t)chunk_len > len - pos) break;
        if (tag_eq(chunk, "fmt ") && chunk_len >= 16) {
            wav_po.channels = le16(chunk + 10);
            wav_po.rate = le32(chunk + 12);
            wav_po.bits = le16(chunk + 22);
        } else if (tag_eq(chunk, "data")) {
            wav_po.pcm = chunk + 8;
            wav_po.pcm_len = (size_t)chunk_len;
            break;
        }
        pos += (size_t)chunk_len + ((size_t)chunk_len & 1);
    }

    if (!wav_po.channels) return 0;
    if (!wav_po.pcm || wav_po.channels > 8) return 0;
    wav_po.frames = wav_po.pcm_len / ((size_t)wav_po.channels * 2);
    *out = wav_po;
    return 1;
}
