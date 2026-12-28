#pragma once

#include <stddef.h>
#include <stdint.h>

uint32_t xz_music_crc32_update(uint32_t crc, const uint8_t *bytes, size_t len);
uint32_t xz_music_crc32(const uint8_t *bytes, size_t len);
int xz_music_version_compare(const char *current, const char *target);
