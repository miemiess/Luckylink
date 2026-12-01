#include "bsp_color.h"

void bsp_color_wheel(uint32_t hue, uint8_t *r, uint8_t *g, uint8_t *b)
{
    const uint8_t f = (uint8_t)(hue & 0xFF);
    switch ((hue >> 8) % 6) {
    case 0: *r = 255; *g = f; *b = 0; break;
    case 1: *r = 255 - f; *g = 255; *b = 0; break;
    case 2: *r = 0; *g = 255; *b = f; break;
    case 3: *r = 0; *g = 255 - f; *b = 255; break;
    case 4: *r = f; *g = 0; *b = 255; break;
    default: *r = 255; *g = 0; *b = 255 - f; break;
    }
}

void bsp_color_rainbow(uint32_t now_ms, uint32_t period_ms, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (period_ms == 0) period_ms = 1;
    bsp_color_wheel((uint32_t)((uint64_t)(now_ms % period_ms) * BSP_COLOR_HUE_MAX / period_ms),
                    r, g, b);
}

uint8_t bsp_color_breath(uint32_t now_ms, uint32_t period_ms, uint8_t min, uint8_t step)
{
    const int half = (int)period_ms / 2;
    if (half == 0) return 255;
    const int phase = (int)(now_ms % period_ms);
    const int ramp = phase < half ? phase : (int)period_ms - phase;
    const int level = min + (255 - min) * ramp / half;
    if (step <= 1) return (uint8_t)level;
    return (uint8_t)(level / step * step);
}
