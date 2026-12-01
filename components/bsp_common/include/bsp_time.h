/*
 * 时间工具：统一的开机时长读取和毫秒延时。全部基于 esp_timer（单调递增，不受系统时间影响）。
 */
#pragma once

#include <stdint.h>

/* 开机后的微秒数 */
int64_t bsp_time_us(void);

/* 开机后的毫秒数（低 32 位，约 49 天回绕；用无符号减法比较间隔即可） */
uint32_t bsp_time_ms(void);

/* 开机后的秒数 */
uint32_t bsp_time_s(void);

/* 当前任务延时 ms 毫秒（至少 1 个 tick） */
void bsp_delay_ms(uint32_t ms);
