/*
 * 电源管理：深度睡眠与唤醒、重启、Flash 容量查询。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* 本次启动是否由 EXT0/EXT1 引脚从深度睡眠唤醒（上电、复位、烧录后返回 false） */
bool bsp_power_woken_by_pin(void);

/* 进入深度睡眠，pin_mask 中任一引脚到达唤醒电平即唤醒（唤醒后芯片重新启动）。
 * wake_low 为 true 时低电平唤醒，睡眠期间这些引脚由 RTC 上拉保持高电平；否则相反。
 * 调用前应先关掉灯并等唤醒键松开。不返回 */
void bsp_power_deep_sleep(uint64_t pin_mask, bool wake_low, const char *reason)
    __attribute__((noreturn));

/* 软件重启。不返回 */
void bsp_power_restart(void) __attribute__((noreturn));

/* 芯片实际连接的 Flash 容量（字节），读取失败返回 0 */
uint32_t bsp_power_flash_size(void);
