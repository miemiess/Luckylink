/*
 * GPIO 按键驱动（最多 BSP_KEY_MAX 个）。
 *
 *  - bsp_key_init() 按配置表初始化引脚；位于 RTC 域的引脚先交还给数字 GPIO
 *    （深度睡眠唤醒后它们还处在 RTC 模式）；
 *  - bsp_key_read() 返回原始电平（未去抖），第 i 位为 1 表示第 i 个键按下；
 *  - bsp_key_debounce_*() 是与引脚无关的去抖器：连续 N 次采样都是新电平才确认变化，
 *    并记下电平开始变化的时刻（不含去抖等待），可用于任何周期采样的开关量。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define BSP_KEY_MAX     8

typedef struct {
    int gpio;
    int active_level;       /* 按下时的电平 */
    bool internal_pull;     /* 打开内部上拉（低有效）或下拉（高有效） */
} bsp_key_config_t;

esp_err_t bsp_key_init(const bsp_key_config_t *keys, int count);

/* 原始按键位图，第 i 位对应配置表第 i 项 */
uint32_t bsp_key_read(void);

/* 第 index 个键的 GPIO 编号（未配置返回 -1） */
int bsp_key_gpio(int index);

/* ---------------- 去抖器 ---------------- */

typedef struct {
    uint32_t stable;                    /* 已确认的电平位图 */
    uint8_t samples;                    /* 确认变化所需的连续采样次数 */
    uint8_t count[BSP_KEY_MAX];
    int64_t change_us[BSP_KEY_MAX];     /* 最近一次变化开始的时刻 */
} bsp_key_debounce_t;

/* initial 为起始的稳定状态；poll_ms 为采样周期，debounce_ms 为要求的稳定时长 */
void bsp_key_debounce_init(bsp_key_debounce_t *d, uint32_t initial, uint32_t poll_ms,
                           uint32_t debounce_ms);

/* 输入一次采样，返回本次确认发生变化的位（d->stable 已更新，变化时刻见 d->change_us） */
uint32_t bsp_key_debounce_update(bsp_key_debounce_t *d, uint32_t raw, int64_t now_us);
