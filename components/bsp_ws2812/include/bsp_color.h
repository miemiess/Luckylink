/*
 * 灯效常用的颜色计算（纯函数，与具体灯珠无关）。
 */
#pragma once

#include <stdint.h>

#define BSP_COLOR_HUE_MAX   1536    /* 色环一圈的刻度数：6 段 × 256 */

/* 色环：hue 0..1535（红→黄→绿→青→蓝→品红→红），饱和度和亮度取最大 */
void bsp_color_wheel(uint32_t hue, uint8_t *r, uint8_t *g, uint8_t *b);

/* 按时间在色环上循环：period_ms 转一圈 */
void bsp_color_rainbow(uint32_t now_ms, uint32_t period_ms, uint8_t *r, uint8_t *g,
                       uint8_t *b);

/* 三角波呼吸亮度：min..255，按 step 量化（减少重绘次数，step 为 1 不量化） */
uint8_t bsp_color_breath(uint32_t now_ms, uint32_t period_ms, uint8_t min, uint8_t step);

/* 方波闪烁：前半周期返回 1，后半周期返回 0（half_ms 为亮或灭的时长） */
static inline int bsp_color_blink(uint32_t now_ms, uint32_t half_ms)
{
    return (now_ms / half_ms) % 2 == 0;
}
