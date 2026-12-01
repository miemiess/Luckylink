/*
 * 下行留言的分包接收（开发规范 10.1、10.2）。
 *
 *  - BLE 回调把 RX_AUDIO 写入值原样放进队列（rx_transfer_push），不做 Flash 操作；
 *  - 业务控制器周期调用 rx_transfer_poll()：只接受偏移等于当前连续点的包，
 *    重复包和跳跃包丢弃；数据写入收件箱后，满半个窗口（ceil(window/2) 个包）、
 *    收齐、最后一包后 200 ms 或收到跳跃包时，先持久化连续偏移，再要求控制器发送 RX_ACK。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    RX_POLL_IDLE,       /* 没有需要做的事 */
    RX_POLL_ACK,        /* 发送 RX_ACK(msg_id, *ack_offset) */
    RX_POLL_IO_ERROR,   /* 写 Flash 失败，本次接收已停止 */
} rx_poll_result_t;

esp_err_t rx_transfer_init(void);

/* BLE 回调里调用：复制写入值入队。队列满时返回 false（APP 会超时重发） */
bool rx_transfer_push(const uint8_t *data, size_t len);

/* 开始（或续传）接收。resume 为已持久化的连续偏移 */
void rx_transfer_start(uint32_t msg_id, uint32_t size, uint32_t resume, uint32_t window);

/* 停止接收并丢弃队列里的数据（断线、录音、中止、提交后） */
void rx_transfer_stop(void);

bool rx_transfer_active(void);
uint32_t rx_transfer_msg_id(void);
uint32_t rx_transfer_received(void);
uint32_t rx_transfer_size(void);

rx_poll_result_t rx_transfer_poll(uint32_t *ack_offset);
