#include <stdio.h>
#include <stdlib.h>

#include <stdint.h>
#include "led_brightness.h"

static void fail(const char *name)
{
    printf("FAIL: %s\n", name);
    exit(1);
}

static void check(int cond, const char *name)
{
    if (!cond) fail(name);
}

int main(void)
{
    check(xz_music_led_scale(255, 100) == 255, "100 percent");
    check(xz_music_led_scale(255, 50) == 127, "50 percent");
    check(xz_music_led_scale(255, 20) == 51, "20 percent");
    check(xz_music_led_scale(0, 20) == 0, "zero value");
    check(xz_music_led_scale(255, 0) == 0, "zero percent");
    check(xz_music_led_scale(255, 75) == 191, "75 percent");
    printf("PASS: led_brightness tests\n");
    return 0;
}
