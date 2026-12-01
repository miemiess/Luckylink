/*
 * PCM16 常用处理（纯函数）。立体声帧为 [L, R] 交错的 int16。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define BSP_PCM_STEREO_FRAME_BYTES  4

/* 饱和到 int16 */
static inline int16_t bsp_pcm_saturate(int32_t sample)
{
    return sample > INT16_MAX ? INT16_MAX : sample < INT16_MIN ? INT16_MIN : (int16_t)sample;
}

/* 取立体声的左声道，每 decimation 帧求平均抽取为 1 个样本，再乘 gain（饱和）。
 * 返回输出的单声道样本数 = frames / decimation */
size_t bsp_pcm_left_to_mono(const int16_t *stereo, size_t frames, unsigned decimation,
                            int gain, int16_t *mono);

/* 单声道复制到左右声道 */
void bsp_pcm_mono_to_stereo(const int16_t *mono, size_t samples, int16_t *stereo);

/* 软件音量：percent 0..100 */
void bsp_pcm_volume(int16_t *samples, size_t count, unsigned percent);
