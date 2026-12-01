/*
 * 单颗 WS2812 RGB 灯驱动（RMT 发送）。
 *
 *  - 颜色用 0..255 的逻辑亮度给出，驱动按 max_brightness 缩放后再发送，
 *    上层不必关心灯珠的实际亮度上限；
 *  - 与上次颜色相同时不重发；发送完成后才返回（锁存需要 >50 us 低电平）；
 *  - 只应由一个任务调用（通常是灯效任务）。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    int gpio;
    uint32_t resolution_hz;     /* RMT 计数频率，10 MHz 时 1 tick = 100 ns */
    bool order_grb;             /* true：GRB（WS2812 常见）；false：RGB */
    uint8_t max_brightness;     /* 逻辑亮度 255 对应的实际值 */
} bsp_ws2812_config_t;

esp_err_t bsp_ws2812_init(const bsp_ws2812_config_t *config);

void bsp_ws2812_set(uint8_t r, uint8_t g, uint8_t b);
