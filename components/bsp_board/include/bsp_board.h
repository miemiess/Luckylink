/*
 * 板级支持包总入口：把通用驱动（bsp_key / bsp_led / bsp_ws2812 / bsp_audio / bsp_battery /
 * bsp_power）按 bsp_board_config.h 的引脚装配到 LuckyLink 产品 PCB 上。
 *
 * 业务代码只 include 本文件：初始化用这里的 bsp_board_*()，运行时直接调用各驱动的函数，
 * 键和灯用下面的编号访问，例如 bsp_led_set(BSP_LED_REC, true)。
 */
#pragma once

#include <stdbool.h>
#include "bsp_battery.h"
#include "bsp_board_config.h"
#include "bsp_color.h"
#include "bsp_crc32.h"
#include "bsp_i2s_mic.h"
#include "bsp_i2s_spk.h"
#include "bsp_key.h"
#include "bsp_led.h"
#include "bsp_pcm.h"
#include "bsp_power.h"
#include "bsp_time.h"
#include "bsp_util.h"
#include "bsp_ws2812.h"
#include "esp_err.h"

/* bsp_key_read() 的位序号 */
typedef enum {
    BSP_KEY_HELLO = 0,      /* 按键1 */
    BSP_KEY_VOICE = 1,      /* 按键2 */
    BSP_KEY_COUNT,
} bsp_key_id_t;

/* bsp_led_set() 的编号 */
typedef enum {
    BSP_LED_REC = 0,        /* 红色录音灯 */
    BSP_LED_COUNT,
} bsp_led_id_t;

/* 按键、录音灯、RGB 灯。第一件事是让录音灯熄灭；RGB 不可用只告警 */
esp_err_t bsp_board_init(void);

/* 麦克风（I2S RX）和功放（I2S TX） */
esp_err_t bsp_board_audio_init(void);

/* 电池电压采样。板级配置关闭了电压读取时返回 ESP_ERR_NOT_SUPPORTED */
esp_err_t bsp_board_battery_init(void);

/* 本次启动是否由按键从深度睡眠唤醒 */
bool bsp_board_woken_by_key(void);

/* 关灯、等按键松开（最多 5 秒），然后进入深度睡眠，任一按键唤醒。不返回 */
void bsp_board_deep_sleep(const char *reason) __attribute__((noreturn));
