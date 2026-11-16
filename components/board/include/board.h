/*
 * 板级驱动接口：把产品功能（按键、录音灯、RGB 灯）映射到开发板资源。
 * 换到最终产品 PCB 时只需要重写 board 组件。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

/* board_buttons_read() 返回值的位定义，1 表示按下 */
#define BOARD_BTN_HELLO     0x01
#define BOARD_BTN_VOICE     0x02
#define BOARD_BTN_PAIR      0x04

/* 初始化板级硬件：录音灯（先熄灭）、BOOT 键、I2C、XL9555、LCD。
 * LCD 初始化失败只记录日志，不影响其余功能 */
esp_err_t board_init(void);

/* 共享的 I2C 总线（ES8388 等器件挂在上面） */
i2c_master_bus_handle_t board_i2c_bus(void);

/* 把 XL9555 上 mask 指定的引脚设为输出，电平取 levels 中对应位 */
esp_err_t board_xl9555_write(uint16_t mask, uint16_t levels);

/* 读取 XL9555 全部 16 个引脚的电平 */
esp_err_t board_xl9555_read(uint16_t *levels);

/* 红色录音灯 */
void board_rec_led_set(bool on);

/* 读取三个按键的原始状态（未去抖）。I2C 读失败时返回上一次的结果 */
uint8_t board_buttons_read(void);

/* 设置中央 RGB 灯颜色（0..255 的逻辑亮度）。开发板上画在 LCD 的圆点里 */
void board_rgb_set(uint8_t r, uint8_t g, uint8_t b);
