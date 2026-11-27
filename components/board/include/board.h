/*
 * 板级驱动接口：把产品功能（按键、录音灯、RGB 灯、睡眠唤醒）映射到产品 PCB 的硬件，
 * 实现在 board_product.c。业务模块只能使用本文件声明的函数。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "board_config.h"
#include "esp_err.h"

/* board_buttons_read() 返回值的位定义，1 表示按下 */
#define BOARD_BTN_HELLO     0x01
#define BOARD_BTN_VOICE     0x02

/* 初始化板级硬件（按键 GPIO、录音灯、WS2812），第一件事是让录音灯熄灭 */
esp_err_t board_init(void);

/* 红色录音灯 */
void board_rec_led_set(bool on);

/* 读取按键的原始状态（未去抖） */
uint8_t board_buttons_read(void);

/* 设置中央 RGB 灯颜色（0..255 的逻辑亮度），按 BOARD_RGB_MAX_BRIGHTNESS 缩放后写 WS2812 */
void board_rgb_set(uint8_t r, uint8_t g, uint8_t b);

/* 本次启动是否由按键从深度睡眠唤醒（上电、复位、烧录后返回 false） */
bool board_woken_by_button(void);

/* 进入深度睡眠，只能由按键唤醒（唤醒后芯片重新启动）。会关闭录音灯和 RGB 灯。不返回 */
void board_enter_deep_sleep(const char *message) __attribute__((noreturn));
