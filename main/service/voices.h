/*
 * 展示版本内置语音（showcase 分支，Docs/展示版本.md）：
 * main/voices 目录里的 WAV 在编译时由 tools/make_voices.py 转成 IMA ADPCM 嵌入固件，
 * 这里按需解码成 16 kHz PCM16，供 player 播放。只读，不占 Flash 数据分区。
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

/* 校验嵌入的数据；数据损坏时按 0 条处理并返回错误 */
esp_err_t voices_init(void);

uint32_t voices_count(void);

/* 第 index 条解码后的 PCM 字节数；index 越界返回 0 */
uint32_t voices_size(uint32_t index);

/* 解码第 index 条从 offset（字节，偶数）开始的 len 字节 PCM16 到 out */
esp_err_t voices_read(uint32_t index, uint32_t offset, int16_t *out, uint32_t len);
