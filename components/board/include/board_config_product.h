/*
 * 板级配置：LuckyLink 产品 PCB（开发规范第 3 节"硬件与GPIO唯一映射"）。
 * 只能经 board_config.h 引用。
 *
 * 新板到手后要核实的项目都标了【待实测】，清单见 Docs/换板指南.md。
 *
 * 模组：选型为 ESP32-S3-WROOM-1U-N8R8（2026-11-25），但 2026-11-27 正式 PCB 实测 Flash 只有 4MB，
 * 实装型号待核对，sdkconfig.product 按 4MB 配置。选型规格：8MB Flash，8MB 八线 PSRAM（固件不使用），
 * 外接天线（IPEX）。八线 PSRAM 占用 GPIO33～37，这些脚不能分配给板上功能。
 */
#pragma once

#ifndef BOARD_CONFIG_SELECTED
#define BOARD_CONFIG_SELECTED
#else
#error "only one board_config_<board>.h may be included"
#endif

/* ---------------- 板子的能力 ---------------- */
#define BOARD_HW_NAME                   "luckylink-pcb-v1"     /* 写入 INFO 特征 */
#define BOARD_HAS_LCD                   0       /* 没有屏幕：不编译演示界面 */
#define BOARD_HAS_XL9555                0
#define BOARD_AUDIO_ES8388              0       /* 独立的 I2S 麦克风 + MAX98357A 功放 */
#define BOARD_DEBUG_CONSOLE             1       /* Type-C（USB Serial/JTAG）调试命令；量产前改 0 */

/* ---------------- 按键（低有效，内部上拉）----------------
 * 按键1=SW5/GPIO17、按键2=SW4/GPIO18 是规范的首版逻辑映射，
 * 【待实测】实物左右 / 外壳丝印若不同，只改这两行。 */
#define BOARD_PIN_BTN_HELLO             17      /* 按键1：打招呼 */
#define BOARD_PIN_BTN_VOICE             18      /* 按键2：短按播放、长按录音 */
#define BOARD_BTN_ACTIVE_LEVEL          0

/* ---------------- 深度睡眠唤醒（规范 7.2）----------------
 * 两个按键都在 RTC GPIO 上，用 EXT1 任一为低唤醒。BOOT（GPIO0）不是产品按键，不用于唤醒。 */
#define BOARD_WAKE_PIN_MASK             ((1ULL << BOARD_PIN_BTN_HELLO) | (1ULL << BOARD_PIN_BTN_VOICE))
/* 【临时】正式 PCB 联调期间屏蔽深度睡眠（2026-11-27）：未绑定时不睡眠、配对窗口到期自动重开，
 * 恢复出厂后重启而不是睡眠。恢复规范 7.2 的行为时改回 1 */
#define BOARD_DEEP_SLEEP_ENABLED        0
#define BOARD_WAKE_HINT                 "press any key"         /* 只出现在日志里 */

/* ---------------- 红色录音灯 LED3（经 R3）----------------
 * 【待实测】规范说明原图 LED 颜色须用实物核实。 */
#define BOARD_PIN_REC_LED               48
#define BOARD_REC_LED_ON_LEVEL          1       /* 高电平点亮 */

/* ---------------- 中央 RGB 灯 LED1（WS2812）----------------
 * 【待实测】颜色字节顺序（默认 GRB）和亮度上限（约 8%）。 */
#define BOARD_PIN_RGB                   47
#define BOARD_RGB_ORDER_GRB             1       /* 1 = GRB（WS2812 常见），0 = RGB */
#define BOARD_RGB_MAX_BRIGHTNESS        20      /* 逻辑亮度 255 对应的实际值，约 8% */
#define BOARD_RGB_RMT_RESOLUTION_HZ     (10 * 1000 * 1000)

/* ---------------- 电池电压采样（R4/R6 中点，100k/100k，100nF 对地）---------------- */
/* 【临时】正式 PCB 联调期间屏蔽电压读取（2026-11-27）：电量一直报“未知”（STATUS 电压 0），
 * 不会因电量拒绝录音和播放，也不亮低电量灯。恢复时改回 1 */
#define BOARD_BAT_ENABLED               0
#define BOARD_BAT_ADC_CHANNEL           0       /* ADC1_CH0 = GPIO1 */
#define BOARD_BAT_DIVIDER_NUM           2       /* Vbat = Vadc * 2 */
#define BOARD_BAT_DIVIDER_DEN           1
#define BOARD_BAT_OFFSET_MV             0       /* 【待实测】用万用表对比后修正 */
#define BOARD_BAT_SAMPLE_PERIOD_MS      30000   /* 规范：30 s */

/* ---------------- 麦克风 ICS-43434（I2S0 RX，LR 接地 = 左声道）---------------- */
#define BOARD_MIC_I2S_PORT              0
#define BOARD_PIN_MIC_WS                4       /* MCU 输出 */
#define BOARD_PIN_MIC_BCLK              5       /* MCU 输出 */
#define BOARD_PIN_MIC_SD                6       /* MCU 输入，外部 100k 下拉 */
#define BOARD_MIC_STARTUP_DISCARD_MS    100     /* 【待实测】上电稳定时间，数据手册约 50～100 ms */
/* 麦克风输出 24 位、占 32 位时隙，驱动取高 16 位。正常说话音量会偏小，
 * 【待实测】录一段听感后调整（1、2、4、8；过大会削顶，录音程序会做饱和处理） */
#define BOARD_MIC_DIGITAL_GAIN          4
/* 麦克风采样率 = 16 kHz × 此值，录音时求平均抽取回 16 kHz。
 * 【待实测】若麦克风在 16 kHz（BCLK 1.024 MHz）下不出数据或底噪大，改为 2（32 kHz）或 3（48 kHz） */
#define BOARD_MIC_DECIMATION            1

/* ---------------- 喇叭功放 MAX98357A（I2S1 TX，独立通道）----------------
 * SD_MODE 直接接 3.3V，功放不能被 GPIO 关断；空闲时停止 I2S 时钟避免杂音。 */
#define BOARD_SPK_I2S_PORT              1
#define BOARD_PIN_SPK_DIN               7       /* MCU 输出 */
#define BOARD_PIN_SPK_BCLK              15
#define BOARD_PIN_SPK_WS                16
#define BOARD_SPK_VOLUME                60      /* 软件音量 0..100（%）【待实测】听感 */
