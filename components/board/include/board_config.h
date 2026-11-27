/*
 * 板级配置总入口：业务模块只 include 这个文件。
 *
 * 目标硬件由 Kconfig 的 LUCKYLINK_BOARD 选择（idf.py menuconfig → LuckyLink board，
 * 或用 sdkconfig.product 覆盖，见 Docs/换板指南.md）：
 *   - board_config_devboard.h：正点原子 DNESP32S3 开发板（演示）
 *   - board_config_product.h ：LuckyLink 产品 PCB（规范第 3 节）
 *
 * 规则：
 *   1. 所有引脚、外设编号、电气参数只在 board_config_<板>.h 里定义，业务模块不得硬编码。
 *   2. 与硬件无关、两块板必须一致的参数（交互时长、分区名）只在本文件定义。
 *   3. 两块板的配置文件必须定义同一组宏（文件末尾有检查）；新增宏时两边都要加。
 */
#pragma once

#include "sdkconfig.h"

/* ---------------- 与硬件无关的交互参数（规范第 5、7 节，两块板相同）---------------- */
#define BOARD_BTN_POLL_MS               10
#define BOARD_BTN_DEBOUNCE_MS           30
#define BOARD_BTN_LONG_PRESS_MS         600             /* 按键2：达到此时长为长按（录音） */
#define BOARD_BTN_FACTORY_RESET_MS      8000            /* 两个键同时按住此时长：恢复出厂 */
#define BOARD_PAIRING_WINDOW_S          120             /* 唤醒后开放配对的时长（规范 7.2） */

/* ---------------- 存储分区（partitions.csv，两块板都按 4MB 布局）---------------- */
#define BOARD_CLIP_PARTITION_LABEL      "clips"
#define BOARD_INBOX_PARTITION_LABEL     "inbox"

/* ---------------- 电池读数的有效范围 ---------------- */
#define BOARD_BAT_VALID_MIN_MV          2500            /* 超出此范围按"未知"处理 */
#define BOARD_BAT_VALID_MAX_MV          4500

/* ---------------- 选择目标硬件 ---------------- */
#if CONFIG_LUCKYLINK_BOARD_PRODUCT
#include "board_config_product.h"
#else
#include "board_config_devboard.h"
#endif

/* ---------------- 检查：每块板都必须定义的宏 ---------------- */
#if !defined(BOARD_HW_NAME) || !defined(BOARD_HAS_LCD) || !defined(BOARD_HAS_XL9555) || \
    !defined(BOARD_AUDIO_ES8388) || !defined(BOARD_DEBUG_CONSOLE)
#error "board_config_<board>.h: missing board capability macros"
#endif
#if !defined(BOARD_PIN_REC_LED) || !defined(BOARD_REC_LED_ON_LEVEL)
#error "board_config_<board>.h: missing record LED macros"
#endif
#if !defined(BOARD_BAT_ENABLED) || !defined(BOARD_BAT_ADC_CHANNEL) || !defined(BOARD_BAT_DIVIDER_NUM) || \
    !defined(BOARD_BAT_DIVIDER_DEN) || !defined(BOARD_BAT_OFFSET_MV) || \
    !defined(BOARD_BAT_SAMPLE_PERIOD_MS)
#error "board_config_<board>.h: missing battery macros"
#endif
#if !defined(BOARD_MIC_STARTUP_DISCARD_MS) || !defined(BOARD_MIC_DIGITAL_GAIN) || \
    !defined(BOARD_MIC_DECIMATION) || !defined(BOARD_SPK_VOLUME)
#error "board_config_<board>.h: missing audio macros"
#endif
#if !defined(BOARD_WAKE_HINT) || !defined(BOARD_DEEP_SLEEP_ENABLED)
#error "board_config_<board>.h: missing wake macros"
#endif
