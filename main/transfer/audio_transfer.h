/*
 * 录音片段的分包上传（开发规范第 9 节）。
 *
 *  - 每个 AUDIO 包带 clip_id 和绝对偏移，数据长度随 MTU 变化且恒为偶数；
 *  - 滑动窗口：未确认的数据最多 window 个包，APP 用 AUDIO_ACK 确认
 *    “从 0 到 next_offset 之前已持久化”，窗口随确认前移；
 *  - 相同或陈旧的 ACK 不产生动作、不回退；超出已发送范围的 ACK 报 BAD_OFFSET；
 *  - 2 秒没有进展则从最后确认的偏移重发，连续 5 次无进展暂停并报超时；
 *  - 发送缓冲已满时等下一次轮询再发，不把没发出去的包算作已发送。
 *
 * 只允许业务控制器任务调用；本模块不删除片段，片段的回收由 COMMIT 决定。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "clip_store.h"
#include "ll_protocol.h"

typedef enum {
    AUDIO_TRANSFER_IDLE,        /* 没有进行中的上传 */
    AUDIO_TRANSFER_RUNNING,
    AUDIO_TRANSFER_TIMEOUT,     /* 连续无进展，已停止，片段保留 */
    AUDIO_TRANSFER_IO_ERROR,    /* 读片段失败，已停止 */
} audio_transfer_result_t;

/* 开始（或从 offset 续传）上传。返回 LL_OK / LL_BAD_OFFSET / LL_BAD_ARGUMENT */
ll_status_t audio_transfer_start(const clip_info_t *clip, uint32_t offset, uint32_t window);

/* 处理 AUDIO_ACK。返回 LL_OK / LL_NOT_FOUND / LL_BAD_OFFSET / LL_NOT_READY */
ll_status_t audio_transfer_ack(uint32_t clip_id, uint32_t next_offset);

/* 停止上传（暂停、断线、提交后调用），片段保留 */
void audio_transfer_stop(void);

bool audio_transfer_active(void);

/* 最后确认的偏移；没有上传时为最近一次上传停下的位置 */
uint32_t audio_transfer_acked(void);

/* 周期调用：在窗口允许时发送数据包，并检查超时 */
audio_transfer_result_t audio_transfer_poll(void);
