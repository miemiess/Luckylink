# LCD 驱动说明

参考 `1，标准例程-IDF(v5.3.x)/10_spilcd`，适配该例程默认的 2.4 寸 ST7789 SPI LCD（320×240 横屏）。1.3 寸屏需要另行设置 240×240 分辨率和显示偏移。

| 信号 | 连接 |
| --- | --- |
| SPI SCLK / MOSI / MISO | GPIO12 / GPIO11 / GPIO13 |
| LCD CS / DC | GPIO21 / GPIO40 |
| XL9555 SDA / SCL | GPIO41 / GPIO42 |
| XL9555 地址 | 0x20 |
| LCD RESET / 背光 | XL9555 P12 / P13，高电平有效 |

LCD 现在用作 LuckyLink 演示的状态界面（见 README）：右上角的小圆点模拟产品的中央 RGB 灯，上半屏显示连接、主状态、电量、问候和录音片段，下半屏滚动显示调试日志。LCD 由 `board_init()` 初始化，失败只记录日志，其余功能照常运行。早期的 `Test success` 启动画面已经移除。

在 ESP-IDF 环境中运行 `idf.py build`，再运行 `idf.py -p PORT flash monitor`（将 `PORT` 换成实际串口号）。屏幕需接到开发板对应 SPI LCD 接口；SPI2 总线由 LCD 独占使用。I2C 总线和 XL9555 由 `components/board/board_devboard.c` 统一管理，LCD 的复位和背光通过它控制。

`components/board/include/lcd_font.h` 的 ASCII 字库（12 / 16 / 24 / 32 四种字号）摘自上述厂商例程，保留原作者版权说明。驱动使用分块绘制，并等待每块 DMA 传输结束后再复用缓冲区。

## 驱动接口

接口声明和说明在 `components/board/include/lcd.h`，引脚定义在 `board_config_devboard.h`。`board_init()` 会调用 `lcd_init()`，之后可以在任意任务里调用其余函数。

| 分类 | 函数 |
| --- | --- |
| 初始化与显示控制 | `lcd_init`、`lcd_display_on`、`lcd_display_off`、`lcd_set_backlight`、`lcd_display_dir`、`lcd_get_width`、`lcd_get_height` |
| 绘图 | `lcd_clear`、`lcd_fill`、`lcd_draw_point`、`lcd_draw_line`、`lcd_draw_hline`、`lcd_draw_vline`、`lcd_draw_rectangle`、`lcd_draw_circle`、`lcd_fill_circle`、`lcd_show_picture` |
| 文字 | `lcd_set_back_color`、`lcd_show_char`、`lcd_show_string`、`lcd_show_num`、`lcd_printf` |

示例：

```c
lcd_clear(LCD_BLACK);
lcd_show_string(10, 10, "Heart rate", 24, LCD_WHITE);
lcd_printf(10, 40, 32, LCD_RED, "%3d bpm", 72);
lcd_draw_rectangle(5, 5, 314, 80, LCD_GRAY);
```

颜色用 RGB565，常用颜色见 `LCD_RED` 等宏，也可以用 `LCD_RGB565(r, g, b)` 合成。文字带背景色，在同一位置重复显示会直接覆盖旧内容，不需要先擦除。
