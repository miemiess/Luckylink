/*
 * 板级配置：正点原子 DNESP32S3 开发板上的 LuckyLink 功能演示。
 *
 * 所有引脚和板级参数只在这里定义，业务模块不得重复硬编码。
 * 与最终产品 PCB 的差异（按键、灯、麦克风、电池）见 README 的“硬件映射”。
 */
#pragma once

/* ---------------- I2C0：XL9555 IO 扩展、ES8388 编解码器 ---------------- */
#define BOARD_I2C_PORT                  0
#define BOARD_PIN_I2C_SDA               41
#define BOARD_PIN_I2C_SCL               42
#define BOARD_I2C_SPEED_HZ              400000
#define BOARD_XL9555_ADDR               0x20
#define BOARD_ES8388_ADDR               0x10

/* XL9555 引脚位：bit0..7 = P00..P07，bit8..15 = P10..P17 */
#define BOARD_XL_SPK_EN                 (1u << 2)   /* P02，喇叭功放使能，低电平打开 */
#define BOARD_XL_LCD_RESET              (1u << 10)  /* P12，高电平有效 */
#define BOARD_XL_LCD_BACKLIGHT          (1u << 11)  /* P13，高电平有效 */
#define BOARD_XL_KEY3                   (1u << 12)  /* P14，按下为低 */
#define BOARD_XL_KEY2                   (1u << 13)  /* P15，按下为低 */
#define BOARD_XL_KEY1                   (1u << 14)  /* P16，按下为低 */
#define BOARD_XL_KEY0                   (1u << 15)  /* P17，按下为低 */

/* ---------------- 按键 ---------------- */
#define BOARD_BTN_HELLO_XL_BIT          BOARD_XL_KEY0   /* 产品按键1：打招呼 */
#define BOARD_BTN_VOICE_XL_BIT          BOARD_XL_KEY1   /* 产品按键2：短按播放、长按录音 */
#define BOARD_PIN_BOOT                  0               /* BOOT 键：长按进入配对窗口 */
#define BOARD_BTN_POLL_MS               10
#define BOARD_BTN_DEBOUNCE_MS           30
#define BOARD_BTN_LONG_PRESS_MS         600             /* 按键2：达到此时长为长按（录音） */
#define BOARD_BTN_PAIR_HOLD_MS          5000

/* ---------------- 红色录音灯 ---------------- */
#define BOARD_PIN_REC_LED               1
#define BOARD_REC_LED_ON_LEVEL          0               /* 板载红色 LED 低电平点亮 */

/* ---------------- 电池电压采样 ----------------
 * 开发板没有电池：P3 跳线帽接 1-2 脚后，IO8 读到电位器 RV1 的电压，
 * 按产品的 1:2 分压关系换算成“电池电压”，转动 RV1 即可模拟不同电量。
 */
#define BOARD_BAT_ADC_CHANNEL           7               /* ADC1_CH7 = IO8 */
#define BOARD_BAT_DIVIDER_NUM           2               /* Vbat = Vadc * NUM / DEN */
#define BOARD_BAT_DIVIDER_DEN           1
#define BOARD_BAT_OFFSET_MV             0
#define BOARD_BAT_SAMPLE_PERIOD_MS      2000            /* 产品规范为 30 s，演示时缩短 */
#define BOARD_BAT_VALID_MIN_MV          2500            /* 超出此范围按“未知”处理 */
#define BOARD_BAT_VALID_MAX_MV          4500

/* ---------------- 麦克风和喇叭：ES8388 + I2S0（全双工）---------------- */
#define BOARD_I2S_PORT                  0
#define BOARD_PIN_I2S_MCLK              3
#define BOARD_PIN_I2S_BCLK              46
#define BOARD_PIN_I2S_WS                9
#define BOARD_PIN_I2S_DIN               14              /* ES8388 SDOUT -> MCU */
#define BOARD_PIN_I2S_DOUT              10              /* MCU -> ES8388 SDIN */
#define BOARD_MIC_PGA_GAIN              8               /* ES8388 PGA：每级 3 dB，8 = +24 dB */
#define BOARD_MIC_STARTUP_DISCARD_MS    60              /* 时钟启动后丢弃的稳定段 */
#define BOARD_SPK_VOLUME                22              /* ES8388 喇叭/耳机输出音量 0..33 */

/* ---------------- SPI LCD（ST7789，320x240）---------------- */
#define BOARD_LCD_SPI_HOST              1               /* SPI2_HOST */
#define BOARD_PIN_LCD_SCLK              12
#define BOARD_PIN_LCD_MOSI              11
#define BOARD_PIN_LCD_MISO              13
#define BOARD_PIN_LCD_CS                21
#define BOARD_PIN_LCD_DC                40
#define BOARD_LCD_SPI_CLOCK_HZ          (40 * 1000 * 1000)

/* 开发板没有 WS2812：在 LCD 右上角用一个小圆点模拟中央 RGB 灯。
 * 这里是圆点外接正方形的左上角坐标和边长（奇数） */
#define BOARD_RGB_SIM_X                 293
#define BOARD_RGB_SIM_Y                 0
#define BOARD_RGB_SIM_SIZE              23

/* ---------------- 录音和留言存储 ---------------- */
#define BOARD_CLIP_PARTITION_LABEL      "clips"
#define BOARD_INBOX_PARTITION_LABEL     "inbox"

/* ---------------- 调试 ---------------- */
#define BOARD_DEBUG_CONSOLE             1               /* 串口命令模拟按键，见 README */

/* 写入 INFO 特征的硬件标识 */
#define BOARD_HW_NAME                   "dnesp32s3-devboard"
