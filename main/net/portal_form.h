#pragma once

#include <stddef.h>
#include <stdint.h>

void xz_music_url_decode(const char *src, char *dst, size_t dst_len);
int xz_music_form_value(const char *body, const char *name, char *out, size_t out_len);
