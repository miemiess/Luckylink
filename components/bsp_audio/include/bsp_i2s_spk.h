/*
 * I2S 功放驱动（标准 Philips 格式，16 位立体声，主模式，单实例）。
 *
 * 没有新数据时 DMA 自动输出静音。对于不能被 GPIO 关断的功放（如 SD_MODE 直连电源的
 * MAX98357A），空闲时停止时钟（bsp_i2s_spk_stop）即无输出。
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
    int dout;
    uint32_t sample_rate;
    uint32_t dma_desc_num;
    uint32_t dma_frame_num;
} bsp_i2s_spk_config_t;

esp_err_t bsp_i2s_spk_init(const bsp_i2s_spk_config_t *config);
bool bsp_i2s_spk_ready(void);

/* 先把 preload 装入 DMA（*loaded 为实际装入的字节数）再启动时钟，开头不会有静音空隙 */
esp_err_t bsp_i2s_spk_start(const void *preload, size_t len, size_t *loaded);

void bsp_i2s_spk_stop(void);

esp_err_t bsp_i2s_spk_write(const void *data, size_t len, size_t *written, uint32_t timeout_ms);
