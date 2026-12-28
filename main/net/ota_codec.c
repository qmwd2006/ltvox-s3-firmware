#include "ota_codec.h"

uint32_t xz_music_crc32_update(uint32_t crc, const uint8_t *bytes, size_t len)
{
    if (!bytes) return crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 1) crc = (crc >> 1) ^ 0xedb88320u;
            else crc >>= 1;
        }
    }
    return crc;
}

uint32_t xz_music_crc32(const uint8_t *bytes, size_t len)
{
    return xz_music_crc32_update(0xffffffffu, bytes, len) ^ 0xffffffffu;
}

static uint32_t version_part(const char *text, size_t len, size_t *pos)
{
    uint32_t value = 0;
    while (*pos < len && text[*pos] != '.') {
        if (text[*pos] >= '0' && text[*pos] <= '9') {
            value = value * 10 + (uint32_t)(text[*pos] - '0');
        }
        (*pos)++;
    }
    if (*pos < len) (*pos)++;
    return value;
}

int xz_music_version_compare(const char *current, const char *target)
{
    if (!current || !target) return 0;
    size_t clen = 0, tlen = 0;
    while (current[clen]) clen++;
    while (target[tlen]) tlen++;
    size_t ci = 0, ti = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t cv = version_part(current, clen, &ci);
        uint32_t tv = version_part(target, tlen, &ti);
        if (cv < tv) return -1;
        if (cv > tv) return 1;
    }
    return 0;
}
