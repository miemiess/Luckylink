/*
 * I2S 数字麦克风驱动（标准 Philips 格式，主模式，单实例）。
 *
 * 输出 16 位立体声帧（4 字节/帧），麦克风数据在 LR 选定的声道上。
 * 24 位麦克风（如 ICS-43434）把 slot_32bit 设为 true：时隙 32 位、数据取高 16 位。
 * DMA 接收队列溢出（丢样）会被记录，start 时清零，可用 bsp_i2s_mic_overflowed() 查询。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    int port;
    int bclk;
    int ws;
    int din;
    uint32_t sample_rate;
    bool slot_32bit;
    uint32_t dma_desc_num;
    uint32_t dma_frame_num;     /* 每个 DMA 缓冲的帧数 */
} bsp_i2s_mic_config_t;

esp_err_t bsp_i2s_mic_init(const bsp_i2s_mic_config_t *config);
bool bsp_i2s_mic_ready(void);

/* 开始 / 停止采集（停止后时钟也停止） */
esp_err_t bsp_i2s_mic_start(void);
void bsp_i2s_mic_stop(void);

/* 读立体声帧，阻塞至多 timeout_ms */
esp_err_t bsp_i2s_mic_read(void *buffer, size_t len, size_t *got, uint32_t timeout_ms);

/* 自上次 start 以来是否发生过 DMA 溢出（丢样） */
bool bsp_i2s_mic_overflowed(void);
