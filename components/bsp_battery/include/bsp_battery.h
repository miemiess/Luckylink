/*
 * 电池电压采样驱动：ADC1 oneshot + 曲线拟合校准。
 *
 * 每次读数采 16 个样本、排序后两端各丢 4 个求平均，再按分压比和偏移换算成电池电压。
 * 没有校准数据时 init 失败，不按理想的 满量程/4095 换算（那样误差太大）。
 * 只读电压，分级和告警由上层决定。
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef struct {
    int adc_channel;        /* ADC1 通道号 */
    int atten_db;           /* 衰减：0 / 2 / 6 / 12 dB */
    uint16_t divider_num;   /* Vbat = Vadc * num / den + offset */
    uint16_t divider_den;
    int16_t offset_mv;
} bsp_battery_config_t;

esp_err_t bsp_battery_init(const bsp_battery_config_t *config);

/* 读一次电池电压（mV），约 40 ms */
esp_err_t bsp_battery_read_mv(uint32_t *mv);
