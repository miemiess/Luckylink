/*
 * 音频硬件：ES8388 编解码器 + I2S0 全双工（开发板专用）。
 *
 * 录音（recorder）和播放（player）共用同一个 I2S 控制器和编解码器：
 *  - RX 通道读麦克风，TX 通道写喇叭，两者共用时钟，可以分别启停；
 *  - ADC 和 DAC 一直上电，播放时才打开 DAC 输出和喇叭功放；
 *  - 录音与播放互斥由业务控制器保证，本模块不做仲裁。
 * 产品使用独立的 I2S 麦克风和 MAX98357A，只需替换本模块。
 */
#pragma once

#include <stdbool.h>
#include "driver/i2s_std.h"
#include "esp_err.h"

/* 每个 DMA 缓冲 320 帧 = 20 ms；样本格式为 16 位立体声 */
#define AUDIO_HW_CHUNK_FRAMES   320
#define AUDIO_HW_FRAME_BYTES    4

esp_err_t audio_hw_init(void);

i2s_chan_handle_t audio_hw_rx(void);
i2s_chan_handle_t audio_hw_tx(void);

/* 录音用：启动 / 停止 RX 通道。全双工模式下 RX 是从机，时钟由 TX 通道产生，
 * 所以录音时也要让 TX 通道运行（自动输出静音，喇叭保持关闭） */
esp_err_t audio_hw_rx_start(void);
void audio_hw_rx_stop(void);

/* 打开 / 关闭 DAC 输出和喇叭功放 */
esp_err_t audio_hw_speaker(bool on);
