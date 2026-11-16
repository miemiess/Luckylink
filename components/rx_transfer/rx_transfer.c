#include "rx_transfer.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "inbox_store.h"
#include "ll_protocol.h"

#define QUEUE_LEN           16
#define IDLE_ACK_US         (200 * 1000)    /* 最后一包后 200 ms 补一次确认 */
#define GAP_ACK_MIN_US      (100 * 1000)    /* 跳跃包触发的确认至少间隔 100 ms */

typedef struct {
    uint8_t len;
    uint8_t data[LL_NOTIFY_MAX_LEN];
} rx_packet_t;

static const char *TAG = "rx_transfer";

static QueueHandle_t s_queue;
static bool s_active;
static uint32_t s_msg_id;
static uint32_t s_size;
static uint32_t s_window;
static uint32_t s_next;         /* 已写入 Flash 的连续偏移 */
static uint32_t s_acked;        /* 已持久化并确认的偏移 */
static uint32_t s_since_ack;    /* 上次确认后收到的有效包数 */
static bool s_need_ack;         /* 收到重复包或跳跃包，需要告诉 APP 当前连续点 */
static int64_t s_last_packet_us;
static int64_t s_last_ack_us;

esp_err_t rx_transfer_init(void)
{
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(rx_packet_t));
    return s_queue ? ESP_OK : ESP_ERR_NO_MEM;
}

bool rx_transfer_push(const uint8_t *data, size_t len)
{
    if (len > LL_NOTIFY_MAX_LEN) return false;
    rx_packet_t packet = {.len = (uint8_t)len};
    memcpy(packet.data, data, len);
    return xQueueSend(s_queue, &packet, 0) == pdTRUE;
}

void rx_transfer_start(uint32_t msg_id, uint32_t size, uint32_t resume, uint32_t window)
{
    xQueueReset(s_queue);
    s_msg_id = msg_id;
    s_size = size;
    s_window = window;
    s_next = resume;
    s_acked = resume;
    s_since_ack = 0;
    s_need_ack = false;
    s_last_packet_us = 0;
    s_last_ack_us = esp_timer_get_time();
    s_active = true;
    ESP_LOGI(TAG, "receive message %lu from %lu/%lu, window %lu", (unsigned long)msg_id,
             (unsigned long)resume, (unsigned long)size, (unsigned long)window);
}

void rx_transfer_stop(void)
{
    s_active = false;
    xQueueReset(s_queue);
}

bool rx_transfer_active(void)
{
    return s_active;
}

uint32_t rx_transfer_msg_id(void)
{
    return s_msg_id;
}

uint32_t rx_transfer_received(void)
{
    return s_acked;
}

uint32_t rx_transfer_size(void)
{
    return s_size;
}

/* 处理一个包。返回 false 表示写 Flash 失败 */
static bool handle_packet(const rx_packet_t *packet)
{
    uint32_t msg_id = 0, offset = 0;
    if (!ll_audio_header_decode(packet->data, packet->len, &msg_id, &offset)) return true;
    const uint32_t len = packet->len - LL_AUDIO_HEADER_LEN;
    if (msg_id != s_msg_id || len == 0 || len % 2 != 0 || offset % 2 != 0) return true;

    s_last_packet_us = esp_timer_get_time();
    if (offset != s_next) {
        /* offset < 连续点：重复包；offset > 连续点：中间有包丢了。都只回当前连续点 */
        s_need_ack = true;
        return true;
    }
    if (offset + len > s_size) {
        s_need_ack = true;      /* 越界：不接受 */
        return true;
    }
    if (inbox_store_write(s_msg_id, offset, packet->data + LL_AUDIO_HEADER_LEN, len) != ESP_OK) {
        ESP_LOGE(TAG, "write message %lu at %lu failed", (unsigned long)s_msg_id,
                 (unsigned long)offset);
        return false;
    }
    s_next += len;
    s_since_ack++;
    return true;
}

rx_poll_result_t rx_transfer_poll(uint32_t *ack_offset)
{
    rx_packet_t packet;
    while (xQueueReceive(s_queue, &packet, 0) == pdTRUE) {
        if (!s_active) continue;
        if (!handle_packet(&packet)) {
            s_active = false;
            xQueueReset(s_queue);
            return RX_POLL_IO_ERROR;
        }
    }
    if (!s_active) return RX_POLL_IDLE;

    const int64_t now = esp_timer_get_time();
    /* 每收到半个窗口就确认一次：APP 用滑动窗口发送，确认到达前还有另一半在路上，
     * 链路不会空等 */
    const bool window_full = s_since_ack >= (s_window + 1) / 2;
    const bool finished = s_next == s_size && s_next > s_acked;
    const bool idle = s_last_packet_us != 0 && now - s_last_packet_us >= IDLE_ACK_US &&
                      (s_next > s_acked || s_need_ack);
    const bool gap = s_need_ack && now - s_last_ack_us >= GAP_ACK_MIN_US;
    if (!window_full && !finished && !idle && !gap) return RX_POLL_IDLE;

    /* 先持久化连续偏移，再确认：RX_ACK 表示这些数据掉电后仍在 */
    if (s_next != s_acked && inbox_store_set_received(s_msg_id, s_next) != ESP_OK) {
        s_active = false;
        return RX_POLL_IO_ERROR;
    }
    s_acked = s_next;
    s_since_ack = 0;
    s_need_ack = false;
    s_last_packet_us = 0;
    s_last_ack_us = now;
    *ack_offset = s_acked;
    return RX_POLL_ACK;
}
