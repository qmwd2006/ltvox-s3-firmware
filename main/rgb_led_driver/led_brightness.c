#include "led_brightness.h"

uint8_t ltvox_led_scale(uint8_t value, uint8_t percent)
{
    return (uint8_t)(((uint16_t)value * (uint16_t)percent) / 100u);
}
