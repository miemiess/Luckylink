/*
 * 板级驱动接口：把产品功能（按键、录音灯、RGB 灯、睡眠唤醒）映射到具体硬件。
 *
 * 实现按 Kconfig 选择：board_devboard.c（开发板）或 board_product.c（产品 PCB）。
 * 业务模块只能使用本文件声明的函数；只属于某块板的函数放在对应的 #if 里。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "board_config.h"
#include "esp_err.h"

/* board_buttons_read() 返回值的位定义，1 表示按下 */
#define BOARD_BTN_HELLO     0x01
#define BOARD_BTN_VOICE     0x02
#define BOARD_BTN_PAIR      0x04    /* 仅开发板：BOOT 键（不承担产品功能） */

/* 初始化板级硬件，第一件事是让录音灯熄灭。
 * 开发板：BOOT 键、I2C、XL9555、LCD（LCD 失败只记录日志）。
 * 产品板：按键 GPIO、录音灯、WS2812 */
esp_err_t board_init(void);

/* 红色录音灯 */
void board_rec_led_set(bool on);

/* 读取按键的原始状态（未去抖） */
uint8_t board_buttons_read(void);

/* 设置中央 RGB 灯颜色（0..255 的逻辑亮度）。
 * 产品板按 BOARD_RGB_MAX_BRIGHTNESS 缩放后写 WS2812；开发板画在 LCD 的圆点里 */
void board_rgb_set(uint8_t r, uint8_t g, uint8_t b);

/* 本次启动是否由按键从深度睡眠唤醒（上电、复位、烧录后返回 false） */
bool board_woken_by_button(void);

/* 进入深度睡眠，只能由按键唤醒（唤醒后芯片重新启动）。
 * 会关闭录音灯、RGB 灯和喇叭；开发板上把 message 显示在 LCD 上方便演示。不返回 */
void board_enter_deep_sleep(const char *message) __attribute__((noreturn));

#if BOARD_HAS_XL9555
#include "driver/i2c_master.h"

/* 共享的 I2C 总线（ES8388 等器件挂在上面） */
i2c_master_bus_handle_t board_i2c_bus(void);

/* 把 XL9555 上 mask 指定的引脚设为输出，电平取 levels 中对应位 */
esp_err_t board_xl9555_write(uint16_t mask, uint16_t levels);

/* 读取 XL9555 全部 16 个引脚的电平 */
esp_err_t board_xl9555_read(uint16_t *levels);
#endif
