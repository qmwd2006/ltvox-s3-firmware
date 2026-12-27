#pragma once

#include <stddef.h>
#include <stdint.h>

uint32_t ltvox_crc32_update(uint32_t crc, const uint8_t *bytes, size_t len);
uint32_t ltvox_crc32(const uint8_t *bytes, size_t len);
int ltvox_version_compare(const char *current, const char *target);
