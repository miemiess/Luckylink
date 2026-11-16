/*
 * DNESP32S3 2.4 寸 ST7789 SPI LCD 驱动，接口说明见 lcd.h。
 *
 * 实现要点：
 *  - 不使用整屏帧缓冲，所有绘制都先写入一块可 DMA 的条带缓冲区，再分块发送；
 *  - 每块发送后等待传输完成回调，再复用缓冲区；
 *  - 屏幕按大端接收 RGB565，写入缓冲区前交换颜色的高低字节；
 *  - 对外函数用递归互斥锁保护，可在多个任务中调用。
 */
#include "lcd.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "board.h"
#include "board_config.h"
#include "lcd_font.h"

/* 引脚和 SPI 参数见 board_config.h；复位和背光经 XL9555 控制，高电平有效 */
#define LCD_SPI_HOST        ((spi_host_device_t)BOARD_LCD_SPI_HOST)

/* 条带缓冲区：横屏下一次最多发送 16 行 */
#define LCD_BUF_PIXELS      (LCD_WIDTH * 16)
#define LCD_FLUSH_TIMEOUT_MS 1000

#define LCD_SWAP16(c)       ((uint16_t)(((c) << 8) | ((c) >> 8)))
#define LCD_TRY(call)       do { ret = (call); if (ret != ESP_OK) goto fail; } while (0)

static const char *LCD_TAG = "lcd";

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static bool s_spi_ready;

static SemaphoreHandle_t s_lock;        /* 保护对外接口的递归互斥锁 */
static SemaphoreHandle_t s_flush_done;  /* 一块颜色数据发送完成 */
static uint16_t *s_buf;                 /* 条带缓冲区（DMA） */

static uint16_t s_width = LCD_WIDTH;
static uint16_t s_height = LCD_HEIGHT;
static uint16_t s_back_color = LCD_BLACK;
static bool s_ready;

/* ---------------- 内部函数 ---------------- */

static bool lcd_on_flush_done(esp_lcd_panel_io_handle_t io,
                              esp_lcd_panel_io_event_data_t *event, void *context)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(s_flush_done, &wake);
    return wake == pdTRUE;
}

/* 把缓冲区前 w * h 个像素发送到屏幕的 (x, y) 处，并等待发送完成 */
static esp_err_t lcd_flush(uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    xSemaphoreTake(s_flush_done, 0);    /* 清掉可能残留的完成信号 */
    esp_err_t ret = esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, s_buf);
    if (ret == ESP_OK &&
        xSemaphoreTake(s_flush_done, pdMS_TO_TICKS(LCD_FLUSH_TIMEOUT_MS)) != pdTRUE) {
        ret = ESP_ERR_TIMEOUT;
    }
    if (ret != ESP_OK) {
        ESP_LOGE(LCD_TAG, "flush failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

/* 填充已裁剪好的区域：左上角 (x, y)，宽 w 高 h */
static esp_err_t lcd_fill_area(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                               uint16_t color)
{
    const uint16_t rows_per_chunk = LCD_BUF_PIXELS / w;
    const uint16_t first_rows = h < rows_per_chunk ? h : rows_per_chunk;
    const uint32_t count = (uint32_t)w * first_rows;
    const uint16_t raw = LCD_SWAP16(color);
    for (uint32_t i = 0; i < count; ++i) {
        s_buf[i] = raw;
    }
    while (h > 0) {
        const uint16_t rows = h < rows_per_chunk ? h : rows_per_chunk;
        esp_err_t ret = lcd_flush(x, y, w, rows);
        if (ret != ESP_OK) return ret;
        y += rows;
        h -= rows;
    }
    return ESP_OK;
}

static esp_err_t lcd_apply_dir(uint8_t dir)
{
    const bool landscape = dir != 0;
    esp_err_t ret = esp_lcd_panel_swap_xy(s_panel, landscape);
    if (ret == ESP_OK) ret = esp_lcd_panel_mirror(s_panel, landscape, false);
    if (ret == ESP_OK) {
        s_width = landscape ? LCD_WIDTH : LCD_HEIGHT;
        s_height = landscape ? LCD_HEIGHT : LCD_WIDTH;
    }
    return ret;
}

/* 取字符点阵：逐行取模，高位在左，每行 (size / 2 + 7) / 8 个字节 */
static const uint8_t *lcd_font_glyph(char chr, uint8_t size)
{
    if (chr < ' ' || chr > '~') chr = ' ';
    const uint8_t index = (uint8_t)(chr - ' ');
    switch (size) {
    case 12: return asc2_1206[index];
    case 16: return asc2_1608[index];
    case 24: return asc2_2412[index];
    case 32: return asc2_3216[index];
    default: return NULL;
    }
}

static bool lcd_lock(void)
{
    if (!s_ready) return false;
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    return true;
}

static void lcd_unlock(void)
{
    xSemaphoreGiveRecursive(s_lock);
}

/* 释放 lcd_init 申请的全部资源（初始化失败时使用） */
static void lcd_release(void)
{
    if (s_panel) esp_lcd_panel_del(s_panel);
    if (s_io) esp_lcd_panel_io_del(s_io);
    if (s_spi_ready) spi_bus_free(LCD_SPI_HOST);
    free(s_buf);
    if (s_flush_done) vSemaphoreDelete(s_flush_done);
    if (s_lock) vSemaphoreDelete(s_lock);
    s_panel = NULL;
    s_io = NULL;
    s_spi_ready = false;
    s_buf = NULL;
    s_flush_done = NULL;
    s_lock = NULL;
}

/* ---------------- 初始化与显示控制 ---------------- */

esp_err_t lcd_init(void)
{
    if (s_ready) return ESP_OK;
    esp_err_t ret = ESP_OK;

    s_lock = xSemaphoreCreateRecursiveMutex();
    s_flush_done = xSemaphoreCreateBinary();
    s_buf = heap_caps_malloc(LCD_BUF_PIXELS * sizeof(uint16_t),
                             MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_lock || !s_flush_done || !s_buf) {
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    /* 硬件复位，期间保持背光关闭，避免看到初始化过程中的花屏 */
    LCD_TRY(board_xl9555_write(BOARD_XL_LCD_RESET | BOARD_XL_LCD_BACKLIGHT, 0));
    vTaskDelay(pdMS_TO_TICKS(100));
    LCD_TRY(board_xl9555_write(BOARD_XL_LCD_RESET, BOARD_XL_LCD_RESET));
    vTaskDelay(pdMS_TO_TICKS(100));

    /* SPI 总线和 ST7789 面板 */
    const spi_bus_config_t spi_config = {
        .sclk_io_num = BOARD_PIN_LCD_SCLK,
        .mosi_io_num = BOARD_PIN_LCD_MOSI,
        .miso_io_num = BOARD_PIN_LCD_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_BUF_PIXELS * sizeof(uint16_t),
    };
    LCD_TRY(spi_bus_initialize(LCD_SPI_HOST, &spi_config, SPI_DMA_CH_AUTO));
    s_spi_ready = true;
    const esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = BOARD_PIN_LCD_DC,
        .cs_gpio_num = BOARD_PIN_LCD_CS,
        .pclk_hz = BOARD_LCD_SPI_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 1,
        .on_color_trans_done = lcd_on_flush_done,
    };
    LCD_TRY(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST,
                                     &io_config, &s_io));
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    LCD_TRY(esp_lcd_new_panel_st7789(s_io, &panel_config, &s_panel));
    LCD_TRY(esp_lcd_panel_reset(s_panel));
    LCD_TRY(esp_lcd_panel_init(s_panel));
    LCD_TRY(esp_lcd_panel_invert_color(s_panel, true));
    LCD_TRY(lcd_apply_dir(1));

    /* 先清屏再开显示和背光 */
    s_back_color = LCD_BLACK;
    LCD_TRY(lcd_fill_area(0, 0, s_width, s_height, LCD_BLACK));
    LCD_TRY(esp_lcd_panel_disp_on_off(s_panel, true));
    LCD_TRY(board_xl9555_write(BOARD_XL_LCD_BACKLIGHT, BOARD_XL_LCD_BACKLIGHT));

    s_ready = true;
    ESP_LOGI(LCD_TAG, "ST7789 %ux%u ready", s_width, s_height);
    return ESP_OK;

fail:
    ESP_LOGE(LCD_TAG, "init failed: %s", esp_err_to_name(ret));
    lcd_release();
    return ret;
}

void lcd_set_backlight(bool on)
{
    if (!lcd_lock()) return;
    esp_err_t ret = board_xl9555_write(BOARD_XL_LCD_BACKLIGHT,
                                       on ? BOARD_XL_LCD_BACKLIGHT : 0);
    if (ret != ESP_OK) {
        ESP_LOGE(LCD_TAG, "backlight failed: %s", esp_err_to_name(ret));
    }
    lcd_unlock();
}

void lcd_display_on(void)
{
    if (!lcd_lock()) return;
    esp_lcd_panel_disp_on_off(s_panel, true);
    lcd_set_backlight(true);
    lcd_unlock();
}

void lcd_display_off(void)
{
    if (!lcd_lock()) return;
    lcd_set_backlight(false);
    esp_lcd_panel_disp_on_off(s_panel, false);
    lcd_unlock();
}

void lcd_display_dir(uint8_t dir)
{
    if (!lcd_lock()) return;
    esp_err_t ret = lcd_apply_dir(dir);
    if (ret != ESP_OK) {
        ESP_LOGE(LCD_TAG, "set direction failed: %s", esp_err_to_name(ret));
    }
    lcd_unlock();
}

uint16_t lcd_get_width(void)
{
    return s_width;
}

uint16_t lcd_get_height(void)
{
    return s_height;
}

/* ---------------- 绘图 ---------------- */

void lcd_clear(uint16_t color)
{
    if (!lcd_lock()) return;
    s_back_color = color;
    lcd_fill_area(0, 0, s_width, s_height, color);
    lcd_unlock();
}

void lcd_fill(uint16_t sx, uint16_t sy, uint16_t ex, uint16_t ey, uint16_t color)
{
    if (!lcd_lock()) return;
    if (sx > ex) { uint16_t t = sx; sx = ex; ex = t; }
    if (sy > ey) { uint16_t t = sy; sy = ey; ey = t; }
    if (sx < s_width && sy < s_height) {
        if (ex >= s_width) ex = s_width - 1;
        if (ey >= s_height) ey = s_height - 1;
        lcd_fill_area(sx, sy, ex - sx + 1, ey - sy + 1, color);
    }
    lcd_unlock();
}

void lcd_draw_point(uint16_t x, uint16_t y, uint16_t color)
{
    lcd_fill(x, y, x, y, color);
}

void lcd_draw_hline(uint16_t x, uint16_t y, uint16_t len, uint16_t color)
{
    if (len == 0) return;
    const uint32_t end = (uint32_t)x + len - 1;
    lcd_fill(x, y, end > UINT16_MAX ? UINT16_MAX : (uint16_t)end, y, color);
}

void lcd_draw_vline(uint16_t x, uint16_t y, uint16_t len, uint16_t color)
{
    if (len == 0) return;
    const uint32_t end = (uint32_t)y + len - 1;
    lcd_fill(x, y, x, end > UINT16_MAX ? UINT16_MAX : (uint16_t)end, color);
}

void lcd_draw_line(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color)
{
    if (x1 == x2 || y1 == y2) {     /* 水平线、垂直线直接按区域填充 */
        lcd_fill(x1, y1, x2, y2, color);
        return;
    }
    if (!lcd_lock()) return;
    /* Bresenham 画线 */
    const int dx = abs((int)x2 - (int)x1), step_x = x1 < x2 ? 1 : -1;
    const int dy = -abs((int)y2 - (int)y1), step_y = y1 < y2 ? 1 : -1;
    int err = dx + dy, x = x1, y = y1;
    for (;;) {
        lcd_draw_point((uint16_t)x, (uint16_t)y, color);
        if (x == x2 && y == y2) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x += step_x; }
        if (e2 <= dx) { err += dx; y += step_y; }
    }
    lcd_unlock();
}

void lcd_draw_rectangle(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color)
{
    if (!lcd_lock()) return;
    lcd_fill(x0, y0, x1, y0, color);
    lcd_fill(x0, y1, x1, y1, color);
    lcd_fill(x0, y0, x0, y1, color);
    lcd_fill(x1, y0, x1, y1, color);
    lcd_unlock();
}

/* 画一个可能落在屏幕外的点 */
static void lcd_plot(int x, int y, uint16_t color)
{
    if (x >= 0 && y >= 0 && x <= UINT16_MAX && y <= UINT16_MAX) {
        lcd_draw_point((uint16_t)x, (uint16_t)y, color);
    }
}

/* 画一段可能部分落在屏幕外的水平线，xa <= xb */
static void lcd_hspan(int xa, int xb, int y, uint16_t color)
{
    if (y < 0 || y > UINT16_MAX || xb < 0) return;
    if (xa < 0) xa = 0;
    if (xb > UINT16_MAX) xb = UINT16_MAX;
    lcd_fill((uint16_t)xa, (uint16_t)y, (uint16_t)xb, (uint16_t)y, color);
}

void lcd_draw_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color)
{
    if (!lcd_lock()) return;
    /* 中点画圆法，每步画 8 个对称点 */
    int x = 0, y = r, d = 1 - (int)r;
    while (x <= y) {
        lcd_plot(x0 + x, y0 + y, color);
        lcd_plot(x0 - x, y0 + y, color);
        lcd_plot(x0 + x, y0 - y, color);
        lcd_plot(x0 - x, y0 - y, color);
        lcd_plot(x0 + y, y0 + x, color);
        lcd_plot(x0 - y, y0 + x, color);
        lcd_plot(x0 + y, y0 - x, color);
        lcd_plot(x0 - y, y0 - x, color);
        if (d < 0) {
            d += 2 * x + 3;
        } else {
            d += 2 * (x - y) + 5;
            --y;
        }
        ++x;
    }
    lcd_unlock();
}

void lcd_fill_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color)
{
    if (!lcd_lock()) return;
    /* 中点画圆法，每步用水平线填满对称的 4 行 */
    int x = 0, y = r, d = 1 - (int)r;
    while (x <= y) {
        lcd_hspan(x0 - y, x0 + y, y0 + x, color);
        lcd_hspan(x0 - y, x0 + y, y0 - x, color);
        lcd_hspan(x0 - x, x0 + x, y0 + y, color);
        lcd_hspan(x0 - x, x0 + x, y0 - y, color);
        if (d < 0) {
            d += 2 * x + 3;
        } else {
            d += 2 * (x - y) + 5;
            --y;
        }
        ++x;
    }
    lcd_unlock();
}

void lcd_show_picture(uint16_t x, uint16_t y, uint16_t width, uint16_t height,
                      const uint16_t *pixels)
{
    if (!pixels || width == 0 || height == 0 || !lcd_lock()) return;
    if ((uint32_t)x + width <= s_width && (uint32_t)y + height <= s_height) {
        const uint16_t rows_per_chunk = LCD_BUF_PIXELS / width;
        while (height > 0) {
            const uint16_t rows = height < rows_per_chunk ? height : rows_per_chunk;
            const uint32_t count = (uint32_t)width * rows;
            for (uint32_t i = 0; i < count; ++i) {
                s_buf[i] = LCD_SWAP16(pixels[i]);
            }
            if (lcd_flush(x, y, width, rows) != ESP_OK) break;
            pixels += count;
            y += rows;
            height -= rows;
        }
    }
    lcd_unlock();
}

/* ---------------- 文字 ---------------- */

void lcd_set_back_color(uint16_t color)
{
    s_back_color = color;
}

/* 把同一行上的 count 个字符渲染进缓冲区，一次发送。
 * 调用者保证这些字符不超出屏幕，且 count * 字符面积不超过缓冲区 */
static void lcd_draw_run(uint16_t x, uint16_t y, const char *text, uint16_t count,
                         uint8_t size, uint16_t color)
{
    const uint16_t width = size / 2;
    const uint16_t bytes_per_row = (width + 7) / 8;
    const uint16_t run_width = count * width;
    const uint16_t fg = LCD_SWAP16(color);
    const uint16_t bg = LCD_SWAP16(s_back_color);
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t *glyph = lcd_font_glyph(text[i], size);
        for (uint16_t row = 0; row < size; ++row) {
            uint16_t *out = &s_buf[row * run_width + i * width];
            for (uint16_t col = 0; col < width; ++col) {
                const bool on = glyph[row * bytes_per_row + col / 8] & (0x80 >> (col % 8));
                out[col] = on ? fg : bg;
            }
        }
    }
    lcd_flush(x, y, run_width, size);
}

void lcd_show_char(uint16_t x, uint16_t y, char chr, uint8_t size, uint16_t color)
{
    if (!lcd_font_glyph(chr, size) || !lcd_lock()) return;
    if ((uint32_t)x + size / 2 <= s_width && (uint32_t)y + size <= s_height) {
        lcd_draw_run(x, y, &chr, 1, size, color);
    }
    lcd_unlock();
}

void lcd_show_string(uint16_t x, uint16_t y, const char *str, uint8_t size, uint16_t color)
{
    if (!str || !lcd_font_glyph(' ', size) || !lcd_lock()) return;
    const uint16_t start_x = x;
    const uint16_t width = size / 2;
    /* 一次发送最多能放进缓冲区的字符数；同一行的字符合并发送，比逐字发送快得多 */
    const uint16_t max_run = LCD_BUF_PIXELS / (width * size);
    while (*str) {
        if (*str == '\n') {
            x = start_x;
            y += size;
            ++str;
            continue;
        }
        if ((uint32_t)x + width > s_width) {
            x = start_x;
            y += size;
        }
        if ((uint32_t)y + size > s_height) break;

        uint16_t count = 0;
        while (str[count] && str[count] != '\n' && count < max_run &&
               (uint32_t)x + (count + 1) * width <= s_width) {
            ++count;
        }
        if (count == 0) break;      /* 起始列连一个字符都放不下 */
        lcd_draw_run(x, y, str, count, size, color);
        x += count * width;
        str += count;
    }
    lcd_unlock();
}

void lcd_show_num(uint16_t x, uint16_t y, uint32_t num, uint8_t len, uint8_t size,
                  uint16_t color)
{
    char text[11];      /* uint32_t 最多 10 位数字 */
    if (len > 10) len = 10;
    snprintf(text, sizeof(text), "%*lu", (int)len, (unsigned long)num);
    lcd_show_string(x, y, text, size, color);
}

void lcd_printf(uint16_t x, uint16_t y, uint8_t size, uint16_t color, const char *fmt, ...)
{
    char text[128];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    lcd_show_string(x, y, text, size, color);
}
