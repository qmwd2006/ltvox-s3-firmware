#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdint.h>
#include "ota_codec.h"

static void fail(const char *name)
{
    printf("FAIL: %s\n", name);
    exit(1);
}

static void check(int cond, const char *name)
{
    if (!cond) fail(name);
}

static uint32_t ref_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1) ? ((crc >> 1) ^ 0xedb88320u) : (crc >> 1);
        }
    }
    return crc ^ 0xffffffffu;
}

int main(void)
{
    const uint8_t data[] = "hello OTA CRC32 vector 0123456789";
    const size_t len = (size_t)(sizeof(data) - 1);
    check(xz_music_crc32(data, 0) == 0, "empty crc32");
    check(xz_music_crc32(data, len) == ref_crc32(data, len), "crc32 reference");
    uint32_t partial = xz_music_crc32_update(0xffffffffu, data, 7);
    partial = xz_music_crc32_update(partial, data + 7, len - 7);
    check((partial ^ 0xffffffffu) == xz_music_crc32(data, len), "incremental crc32");
    check(xz_music_crc32(NULL, 0) == 0, "null crc32");

    check(xz_music_version_compare("0.1.0", "0.1.0") == 0, "same version");
    check(xz_music_version_compare("0.1.0", "0.1.1") < 0, "older version");
    check(xz_music_version_compare("0.1.1", "0.1.0") > 0, "newer version");
    check(xz_music_version_compare("0.1", "0.1.0") == 0, "missing component");
    check(xz_music_version_compare("1.0.0", "0.9.9") > 0, "major version");
    check(xz_music_version_compare(NULL, "0.1.0") == 0, "null version");

    printf("PASS: ota_codec tests\n");
    return 0;
}
