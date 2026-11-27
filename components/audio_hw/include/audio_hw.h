/*
 * 音频硬件：录音（recorder）和播放（player）用到的 I2S 通道，实现在 audio_hw_discrete.c。
 *
 * ICS-43434 麦克风用 I2S0 RX，MAX98357A 功放用 I2S1 TX，两个通道互相独立；
 * 功放不能关断，空闲时停止 TX 时钟即无输出。
 * 数据格式：16 kHz（麦克风为 16 kHz × BOARD_MIC_DECIMATION）、16 位立体声帧，麦克风数据在左声道。
 * 录音与播放互斥由业务控制器保证，本模块不做仲裁。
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

/* 录音用：启动 / 停止麦克风 RX 通道 */
esp_err_t audio_hw_rx_start(void);
void audio_hw_rx_stop(void);

/* 喇叭输出开关：MAX98357A 不能关断，此函数只检查通道已初始化 */
esp_err_t audio_hw_speaker(bool on);

/* 播放前对单声道样本做软件音量（BOARD_SPK_VOLUME） */
void audio_hw_apply_volume(int16_t *samples, size_t count);
