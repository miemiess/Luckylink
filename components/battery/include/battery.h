/*
 * 电池电压采样与分级（开发规范第 10 节）。
 *  - ADC oneshot + 校准，16 次采样做截尾平均，再按分压比换算；
 *  - 电量百分比未标定，固定报 255（未知）；
 *  - 低电量 / 严重低电量带回差，并要求连续 3 次有效采样才切换；
 *  - 读数不在合理的电池电压范围内时报“未知”，不把 0 mV 当作耗尽；
 *  - 硬件没有充电检测，不报告充电状态。
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef enum {
    BATTERY_UNKNOWN = 0,
    BATTERY_NORMAL = 1,
    BATTERY_LOW = 2,
    BATTERY_CRITICAL = 3,
} battery_level_t;

typedef struct {
    uint16_t mv;            /* 电池电压，未知为 0 */
    uint8_t percent;        /* 0..100，未知为 255 */
    battery_level_t level;
} battery_status_t;

/* 初始化 ADC 并启动周期采样任务 */
esp_err_t battery_init(void);

/* 读取最近一次的结果，可在任意任务调用 */
void battery_get(battery_status_t *out);
