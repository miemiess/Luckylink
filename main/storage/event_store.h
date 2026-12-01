/*
 * HELLO 事件的持久化队列（开发规范第 6 节末、第 8 节）。
 *  - 每个事件有持久化递增的 u32 ID，0 保留，重启后不重复、不回绕；
 *  - 队列最多 32 条，满了拒绝新事件，不覆盖旧事件；
 *  - APP 确认（ACK_HELLO）后才删除。
 * 只允许业务控制器任务调用。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define EVENT_STORE_CAPACITY    32

typedef struct {
    uint32_t id;
    uint32_t uptime_ms;     /* 产生时刻的 uptime 低 32 位 */
    uint32_t battery_mv;    /* 产生时的电池电压，未知为 0 */
} hello_record_t;

/* 从 NVS 读取队列和下一个 ID */
esp_err_t event_store_init(void);

/* 先持久化再返回新事件。
 * 队列满返回 ESP_ERR_NO_MEM；ID 用尽返回 ESP_ERR_INVALID_SIZE */
esp_err_t event_store_add(uint32_t uptime_ms, uint32_t battery_mv, hello_record_t *out);

/* 未确认事件数 */
size_t event_store_count(void);

/* 取第 index 条未确认事件，0 为最早的一条 */
bool event_store_get(size_t index, hello_record_t *out);

/* 删除已确认的事件。事件不存在（已确认过）返回 false */
bool event_store_ack(uint32_t id);

/* 清空队列（恢复出厂）；ID 计数不回退 */
esp_err_t event_store_clear(void);
