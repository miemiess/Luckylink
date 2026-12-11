/*
 * 板级配置：LuckyLink 产品 PCB（开发规范第 3 节“硬件与GPIO唯一映射”）。
 * 本工程的引脚和电气参数只在这里定义，业务代码经 bsp_board.h 引用，不得硬编码。
 * 驱动来自 ESP32S3_Luca_BSP 库（版本见 bsp_board/idf_component.yml），装配在 bsp_board.c。
 *
 * 新板到手后要核实的项目都标了【待实测】，清单见 Docs/产品板指南.md。
 *
 * 模组：ESP32-S3-WROOM-1U-N8R8，2026-12-11 核对实装型号确认。标称 8MB Flash、8MB 八线 PSRAM
 * （固件不使用）、外接天线（IPEX）。但 2026-11-27 启动日志检测到 Flash 只有 4MB，原因待查；
 * sdkconfig.defaults 按 4MB 配置（在 8MB 芯片上也能正常运行）。八线 PSRAM 占用 GPIO33～37，
 * 这些脚不能分配给板上功能。
 */
#pragma once

/* ---------------- 板子的能力 ---------------- */
#define BOARD_HW_NAME                   "luckylink-pcb-v1"     /* 写入 INFO 特征 */
#define BOARD_DEBUG_CONSOLE             1       /* Type-C（USB Serial/JTAG）调试命令；出货保留（ship、uid 要用） */
#define BOARD_FLASH_MIN_BYTES           (4 * 1024 * 1024)       /* 分区表按 4MB 布局 */
#define BOARD_OTA_MIN_APP_BYTES         (1024 * 1024)           /* 双 OTA 应用槽各 1MB */

/* ---------------- 按键（低有效，内部上拉）----------------
 * 按键1=SW5/GPIO17、按键2=SW4/GPIO18 是规范的首版逻辑映射，
 * 【待实测】实物左右 / 外壳丝印若不同，只改这两行。 */
#define BOARD_PIN_BTN_HELLO             17      /* 按键1：打招呼 */
#define BOARD_PIN_BTN_VOICE             18      /* 按键2：短按播放、长按录音 */
#define BOARD_BTN_ACTIVE_LEVEL          0
/* BOOT 键 SW1（GPIO0，外部 R7 10k 上拉，按下接地）：启动绑带脚，不是产品按键，
 * 只给生产测试读电平；不参与业务按键和睡眠唤醒 */
#define BOARD_PIN_BTN_BOOT              0

/* ---------------- 深度睡眠唤醒 ----------------
 * 两个按键都在 RTC GPIO 上，用 EXT1 任一为低唤醒（bsp_board_deep_sleep）。BOOT（GPIO0）不是产品按键，不用于唤醒。
 * 只有“恢复出厂并睡眠”指令会让挂坠深睡（2026-12-11，见 main/app_config.h 的 APP_QUIET_MODE_ENABLED 说明）；
 * 未绑定、配对窗口到期、两键 8 秒恢复出厂都不睡眠。唤醒后芯片重新启动：未绑定，直接开放配对 */
#define BOARD_WAKE_PIN_MASK             ((1ULL << BOARD_PIN_BTN_HELLO) | (1ULL << BOARD_PIN_BTN_VOICE))

/* ---------------- 浅睡低功耗（规范第 11 节）----------------
 * 空闲时 CPU 降到最低频率并自动浅睡，BLE 广播和连接保持（modem sleep），任一按键立即醒来；
 * 浅睡时录音灯、RGB 数据线和 I2S 引脚保持原电平。板上没有 32.768 kHz 晶振，
 * BLE 低功耗时钟用主晶振（浅睡时主晶振不断电），sdkconfig 已按此配置。
 * 【待实测】BLE 连接稳定性、按键唤醒、整板电流。实测前暂不启用（2026-12-02），测试时改 1 */
#define BOARD_LIGHT_SLEEP_ENABLED       0
#define BOARD_CPU_FREQ_MAX_MHZ          160     /* 有任务运行时（= CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ） */
#define BOARD_CPU_FREQ_MIN_MHZ          40      /* 空闲时，= 主晶振频率；用 BLE 时不能更低 */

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
/* 初始化电池 ADC。目前只供 BLE READ_BATTERY、调试命令 bat、生产测试按需读取；
 * 周期采样和电量分级由 main/app_config.h 的 APP_BAT_AUTO_SAMPLE 控制（目前关闭） */
#define BOARD_BAT_ENABLED               1
#define BOARD_PIN_BAT_ADC               1       /* ADC1_CH0；12 dB 衰减覆盖 4.2 V 经 1:2 分压后的 2.1 V */
#define BOARD_BAT_DIVIDER_NUM           2       /* Vbat = Vadc * 2 */
#define BOARD_BAT_DIVIDER_DEN           1
#define BOARD_BAT_OFFSET_MV             0       /* 【待实测】用万用表对比后修正 */

/* ---------------- 音频公共参数 ---------------- */
#define BOARD_AUDIO_SAMPLE_RATE         16000   /* 与协议固定的 16 kHz 一致 */
#define BOARD_AUDIO_DMA_DESC_NUM        8
#define BOARD_AUDIO_CHUNK_FRAMES        320     /* 每个 DMA 缓冲 320 帧 = 20 ms */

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
