#include "portal_form.h"

static int is_hex(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

void xz_music_url_decode(const char *src, char *dst, size_t dst_len)
{
    size_t j = 0;
    if (!dst || dst_len == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    for (size_t i = 0; src[i] && j + 1 < dst_len; i++) {
        if (src[i] == '+') {
            dst[j++] = ' ';
        } else if (src[i] == '%' && is_hex((uint8_t)src[i + 1]) && is_hex((uint8_t)src[i + 2])) {
            uint8_t hi = (uint8_t)src[i + 1];
            uint8_t lo = (uint8_t)src[i + 2];
            hi = (hi <= '9') ? (hi - '0') : ((hi <= 'F') ? (hi - 'A' + 10) : (hi - 'a' + 10));
            lo = (lo <= '9') ? (lo - '0') : ((lo <= 'F') ? (lo - 'A' + 10) : (lo - 'a' + 10));
            dst[j++] = (char)((hi << 4) | lo);
            i += 2;
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

static size_t text_len(const char *p)
{
    size_t n = 0;
    if (p) while (p[n]) n++;
    return n;
}

static int starts_with(const char *p, const char *name, size_t name_len)
{
    for (size_t i = 0; i < name_len; i++) {
        if (p[i] != name[i]) return 0;
    }
    return 1;
}

int xz_music_form_value(const char *body, const char *name, char *out, size_t out_len)
{
    if (!body || !name || !out || out_len == 0) return 0;
    size_t name_len = text_len(name);
    if (name_len == 0) return 0;
    const char *p = body;
    while (*p) {
        if ((p == body || p[-1] == '&') && starts_with(p, name, name_len) &&
            p[name_len] == '=') {
            p += name_len + 1;
            size_t i = 0;
            while (*p && *p != '&' && i + 1 < out_len) {
                out[i++] = *p++;
            }
            out[i] = '\0';
            xz_music_url_decode(out, out, out_len);
            return 1;
        }
        p++;
    }
    return 0;
}
