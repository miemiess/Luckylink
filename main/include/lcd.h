/*
 * DNESP32S3 2.4 寸 ST7789 SPI LCD 驱动（RGB565，默认横屏 320x240）
 *
 * 接线：SPI2  SCLK / MOSI / MISO = IO12 / IO11 / IO13，CS = IO21，DC = IO40
 *       复位 / 背光 = XL9555 P12 / P13（I2C0：SDA = IO41，SCL = IO42，地址 0x20）
 *
 * 用法：先调用一次 lcd_init()，之后可以在任意任务里调用其余函数（内部已加锁）。
 *       坐标原点在屏幕左上角，x 向右、y 向下，超出屏幕的部分自动裁剪。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* 默认（横屏）分辨率；切换方向后以 lcd_get_width() / lcd_get_height() 为准 */
#define LCD_WIDTH       320
#define LCD_HEIGHT      240

/* 常用颜色（RGB565） */
#define LCD_WHITE       0xFFFF
#define LCD_BLACK       0x0000
#define LCD_RED         0xF800
#define LCD_GREEN       0x07E0
#define LCD_BLUE        0x001F
#define LCD_YELLOW      0xFFE0
#define LCD_CYAN        0x07FF
#define LCD_MAGENTA     0xF81F
#define LCD_GRAY        0x8430
#define LCD_ORANGE      0xFD20

/* 由 8 位 R/G/B 分量合成 RGB565 颜色 */
#define LCD_RGB565(r, g, b) \
    ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

/* ---------------- 初始化与显示控制 ---------------- */

/* 初始化 LCD：黑色清屏、横屏、打开显示和背光。重复调用直接返回 ESP_OK */
esp_err_t lcd_init(void);

/* 打开 / 关闭显示（同时控制背光） */
void lcd_display_on(void);
void lcd_display_off(void);

/* 单独控制背光：true 亮，false 灭 */
void lcd_set_backlight(bool on);

/* 设置屏幕方向：0 竖屏（240x320），1 横屏（320x240）。切换后需要重新绘制 */
void lcd_display_dir(uint8_t dir);

/* 当前方向下的屏幕宽度 / 高度（像素） */
uint16_t lcd_get_width(void);
uint16_t lcd_get_height(void);

/* ---------------- 绘图 ---------------- */

/* 用 color 清屏，并把它设为文字背景色 */
void lcd_clear(uint16_t color);

/* 填充矩形区域，(sx, sy) 和 (ex, ey) 为对角坐标，均包含在内 */
void lcd_fill(uint16_t sx, uint16_t sy, uint16_t ex, uint16_t ey, uint16_t color);

/* 画点 */
void lcd_draw_point(uint16_t x, uint16_t y, uint16_t color);

/* 画线：任意直线 / 水平线 / 垂直线（len 为像素长度） */
void lcd_draw_line(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color);
void lcd_draw_hline(uint16_t x, uint16_t y, uint16_t len, uint16_t color);
void lcd_draw_vline(uint16_t x, uint16_t y, uint16_t len, uint16_t color);

/* 画矩形边框，(x0, y0) 和 (x1, y1) 为对角坐标 */
void lcd_draw_rectangle(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color);

/* 画圆 / 实心圆，(x0, y0) 为圆心，r 为半径 */
void lcd_draw_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color);
void lcd_fill_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color);

/* 显示图片：pixels 为逐行排列的 RGB565 数据（如 0xF800 为红色），
 * 共 width * height 个。图片必须完整落在屏幕内，否则不显示 */
void lcd_show_picture(uint16_t x, uint16_t y, uint16_t width, uint16_t height,
                      const uint16_t *pixels);

/* ---------------- 文字 ----------------
 * size 为字符高度，可选 12 / 16 / 24 / 32，字符宽度为 size / 2。
 * 只支持 ASCII 可见字符；文字带背景色（见 lcd_set_back_color），会覆盖原有内容。
 * (x, y) 为文字左上角坐标。
 */

/* 设置文字背景色（lcd_clear 会自动把它设为清屏颜色） */
void lcd_set_back_color(uint16_t color);

/* 显示一个字符 */
void lcd_show_char(uint16_t x, uint16_t y, char chr, uint8_t size, uint16_t color);

/* 显示字符串：遇到 '\n' 或屏幕右边缘自动换行，超出屏幕底部的部分不显示 */
void lcd_show_string(uint16_t x, uint16_t y, const char *str, uint8_t size, uint16_t color);

/* 显示无符号整数：占 len 个字符宽度并右对齐，高位用空格补齐（len 最大 10）。
 * 数字位数超过 len 时完整显示。适合在固定位置刷新数值 */
void lcd_show_num(uint16_t x, uint16_t y, uint32_t num, uint8_t len, uint8_t size,
                  uint16_t color);

/* 按 printf 格式显示，例如 lcd_printf(0, 0, 16, LCD_WHITE, "HR: %3d", hr);
 * 单次最多显示 127 个字符 */
void lcd_printf(uint16_t x, uint16_t y, uint8_t size, uint16_t color, const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));
