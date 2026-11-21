/*
 * 音频硬件：录音（recorder）和播放（player）用到的 I2S 通道。
 *
 * 按板级配置 BOARD_AUDIO_ES8388 选择实现：
 *  - audio_hw_es8388.c（开发板）：ES8388 编解码器 + I2S0 全双工，RX/TX 共用时钟；
 *    ADC 和 DAC 一直上电，播放时才打开 DAC 输出和喇叭功放。
 *  - audio_hw_discrete.c（产品板）：ICS-43434 麦克风用 I2S0 RX，MAX98357A 用 I2S1 TX，
 *    两个通道互相独立；功放不能关断，空闲时停止 TX 时钟即无输出。
 * 两种实现对上层的数据格式相同：16 kHz（麦克风为 16 kHz × BOARD_MIC_DECIMATION）、
 * 16 位立体声帧，麦克风数据在左声道。录音与播放互斥由业务控制器保证，本模块不做仲裁。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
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

/* 打开 / 关闭喇叭输出（开发板：DAC 输出和功放使能；产品板：无操作） */
esp_err_t audio_hw_speaker(bool on);

/* 播放前对单声道样本做软件音量（开发板音量在 ES8388 里调，此函数不改数据） */
void audio_hw_apply_volume(int16_t *samples, size_t count);
