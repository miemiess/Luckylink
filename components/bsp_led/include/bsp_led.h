/*
 * GPIO 单色指示灯驱动（最多 BSP_LED_MAX 个）。初始化时先写熄灭电平再切换为输出，
 * 上电过程中不会闪一下。所有函数可在任意任务调用。
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

#define BSP_LED_MAX     4

typedef struct {
    int gpio;
    int on_level;       /* 点亮时的电平 */
} bsp_led_config_t;

esp_err_t bsp_led_init(const bsp_led_config_t *leds, int count);

void bsp_led_set(int index, bool on);

void bsp_led_all_off(void);
