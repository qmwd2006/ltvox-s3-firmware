#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdint.h>
#include "portal_form.h"

static void fail(const char *name)
{
    printf("FAIL: %s\n", name);
    exit(1);
}

static void check(int cond, const char *name)
{
    if (!cond) fail(name);
}

static void check_str(const char *got, const char *want, const char *name)
{
    size_t i = 0;
    while (got[i] && want[i] && got[i] == want[i]) i++;
    if (got[i] != want[i]) fail(name);
}

int main(void)
{
    char out[64];
    xz_music_url_decode("ChinaNet%204ZvN+5G", out, sizeof(out));
    check_str(out, "ChinaNet 4ZvN 5G", "url decode plus and percent");

    xz_music_url_decode("a%2Bb%2Fc%00d", out, sizeof(out));
    check_str(out, "a+b/c", "url decode hex case and nul");

    xz_music_url_decode("bad%2", out, sizeof(out));
    check_str(out, "bad%2", "incomplete percent kept");

    xz_music_url_decode("abc", out, 2);
    check_str(out, "a", "url decode bounded");

    const char *body = "ssid=ChinaNet%204ZvN&password=p%2Bq+r%26s&token=deadbeef&pop=xz_music1234";
    check(xz_music_form_value(body, "ssid", out, sizeof(out)), "find ssid");
    check_str(out, "ChinaNet 4ZvN", "ssid decode");

    check(xz_music_form_value(body, "password", out, sizeof(out)), "find password");
    check_str(out, "p+q r&s", "password decode");

    check(xz_music_form_value(body, "token", out, sizeof(out)), "find token");
    check_str(out, "deadbeef", "token value");

    check(xz_music_form_value(body, "pop", out, sizeof(out)), "find pop");
    check_str(out, "xz_music1234", "pop value");

    check(!xz_music_form_value(body, "sid", out, sizeof(out)), "name prefix mismatch");
    check(!xz_music_form_value(body, "missing", out, sizeof(out)), "missing field");
    check(!xz_music_form_value(NULL, "ssid", out, sizeof(out)), "null body");

    char small[4];
    check(xz_music_form_value("ssid=abcdefgh", "ssid", small, sizeof(small)), "bounded field found");
    check_str(small, "abc", "bounded field truncated");

    printf("PASS: portal_form tests\n");
    return 0;
}
