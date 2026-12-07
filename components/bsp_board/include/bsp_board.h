/*
 * 板级入口：LuckyLink 产品 PCB。业务代码只 include 这个文件。
 *
 * 驱动都来自 ESP32S3_Luca_BSP 库（ws2812、ics43434、max98357a、esp32s3_*），本组件只做一件事：
 * 按 bsp_board_config.h 的引脚创建各设备，之后业务代码用 bsp_board() 拿到句柄，
 * 再直接调用库里的函数，例如 esp32s3_led_set(bsp_board()->rec_led, true)。
 */
#pragma once

#include <stdbool.h>
#include "bsp_board_config.h"
#include "bsp_common.h"
#include "bsp_ota.h"
#include "esp32s3_adc_battery.h"
#include "esp32s3_key.h"
#include "esp32s3_led.h"
#include "esp32s3_power.h"
#include "esp_err.h"
#include "ics43434.h"
#include "max98357a.h"
#include "ws2812.h"

/* esp32s3_key_read(bsp_board()->keys) 的位序号 */
typedef enum {
    BOARD_KEY_HELLO = 0,    /* 按键1 */
    BOARD_KEY_VOICE = 1,    /* 按键2 */
    BOARD_KEY_COUNT,
} board_key_t;

typedef struct {
    esp32s3_key_handle_t keys;
    esp32s3_key_handle_t boot_key;          /* BOOT（SW1），只用于生产测试；不可用时为 NULL */
    esp32s3_led_handle_t rec_led;           /* 红色录音灯 */
    ws2812_handle_t rgb;                    /* 中央 RGB 灯；不可用时为 NULL */
    ics43434_handle_t mic;                  /* bsp_board_audio_init() 成功后有效 */
    max98357a_handle_t speaker;             /* 同上 */
    esp32s3_adc_battery_handle_t battery;   /* bsp_board_battery_init() 成功后有效 */
    esp32s3_power_lock_handle_t ota_lock;   /* OTA 期间阻止自动浅睡的唤醒锁 */
} bsp_board_t;

/* 按键、录音灯、RGB 灯。第一件事是让录音灯熄灭；RGB 不可用只告警 */
esp_err_t bsp_board_init(void);

/* 板级 Flash 容量与双 OTA 分区表完整性审计；若新 OTA 固件自检不过则自动回滚旧版本 */
esp_err_t bsp_board_verify_partitions(const bsp_ota_protected_data_t *data_parts, size_t count,
                                      bsp_ota_diag_t *out);

/* 麦克风（I2S0 RX）和功放（I2S1 TX） */
esp_err_t bsp_board_audio_init(void);

/* 电池电压采样。板级配置关闭了电压读取时返回 ESP_ERR_NOT_SUPPORTED */
esp_err_t bsp_board_battery_init(void);

/* 各设备的句柄 */
const bsp_board_t *bsp_board(void);

/* 本次启动是否由按键从深度睡眠唤醒（之后的浅睡不影响结果） */
bool bsp_board_woken_by_key(void);

/* 低功耗：空闲时动态降频并自动浅睡（BLE 保持），任一按键立即唤醒；浅睡时灯和 I2S 引脚保持原电平。
 * 在 bsp_board_init() 之后调用。板级配置关闭了浅睡时返回 ESP_ERR_NOT_SUPPORTED（一直全速运行）。
 * 只有所有任务都阻塞 ≥ CONFIG_FREERTOS_IDLE_TIME_BEFORE_SLEEP 个节拍时才会真的浅睡，
 * 业务里周期很短的轮询会让芯片保持醒着（只剩降频的收益），见 esp32s3_power.h。
 * 需要“这段时间别睡”时用 esp32s3_power_lock_*()。 */
esp_err_t bsp_board_low_power_init(void);

/* 关灯、等按键松开（最多 5 秒），然后进入深度睡眠，任一按键唤醒。不返回 */
void bsp_board_deep_sleep(const char *reason) __attribute__((noreturn));
