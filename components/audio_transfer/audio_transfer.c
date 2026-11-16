#include "audio_transfer.h"

#include "ble_service.h"
#include "esp_log.h"
#include "esp_timer.h"

#define ACK_TIMEOUT_US      (2 * 1000 * 1000)
#define MAX_STALLS          5
#define MAX_WINDOW          8

static const char *TAG = "audio_transfer";

static bool s_active;
static clip_info_t s_clip;
static uint32_t s_window;
static uint32_t s_acked;        /* APP 已持久化的连续偏移 */
static uint32_t s_send_pos;     /* 下一个要发送的偏移 */
static uint32_t s_sent_end;     /* 曾经发送到的最远偏移 */
static int64_t s_progress_us;   /* 最近一次有进展（开始、确认、重发）的时刻 */
static int s_stalls;

ll_status_t audio_transfer_start(const clip_info_t *clip, uint32_t offset, uint32_t window)
{
    if (window < 1 || window > MAX_WINDOW) return LL_BAD_ARGUMENT;
    if (offset % 2 != 0 || offset > clip->size) return LL_BAD_OFFSET;

    s_clip = *clip;
    s_window = window;
    s_acked = offset;
    s_send_pos = offset;
    s_sent_end = offset;
    s_progress_us = esp_timer_get_time();
    s_stalls = 0;
    s_active = true;
    ESP_LOGI(TAG, "upload clip %lu from %lu/%lu, window %lu", (unsigned long)clip->id,
             (unsigned long)offset, (unsigned long)clip->size, (unsigned long)window);
    return LL_OK;
}

ll_status_t audio_transfer_ack(uint32_t clip_id, uint32_t next_offset)
{
    if (!s_active) return LL_NOT_READY;
    if (clip_id != s_clip.id) return LL_NOT_FOUND;
    if (next_offset % 2 != 0 || next_offset > s_sent_end) return LL_BAD_OFFSET;
    if (next_offset <= s_acked) return LL_OK;   /* 相同或陈旧的确认：幂等，不回退 */

    s_acked = next_offset;
    if (s_send_pos < s_acked) s_send_pos = s_acked;     /* 重发途中已被确认的部分跳过 */
    s_progress_us = esp_timer_get_time();
    s_stalls = 0;
    return LL_OK;
}

void audio_transfer_stop(void)
{
    s_active = false;
}

bool audio_transfer_active(void)
{
    return s_active;
}

uint32_t audio_transfer_acked(void)
{
    return s_acked;
}

audio_transfer_result_t audio_transfer_poll(void)
{
    if (!s_active) return AUDIO_TRANSFER_IDLE;

    ble_link_state_t link;
    ble_service_get_state(&link);
    const uint32_t chunk = (uint32_t)ll_audio_max_data(link.mtu);

    /* 窗口上限：最后确认的偏移之后最多 window 个包 */
    uint32_t limit = s_acked + s_window * chunk;
    if (limit > s_clip.size) limit = s_clip.size;

    while (s_send_pos < limit) {
        uint8_t packet[LL_NOTIFY_MAX_LEN];
        uint32_t len = limit - s_send_pos;
        if (len > chunk) len = chunk;
        /* 只有片段的最后一包可以不满，中间不发短包 */
        if (len < chunk && s_send_pos + len < s_clip.size) break;
        ll_audio_header_encode(s_clip.id, s_send_pos, packet);
        if (clip_store_read(s_send_pos, packet + LL_AUDIO_HEADER_LEN, len) != ESP_OK) {
            ESP_LOGE(TAG, "read clip failed at %lu", (unsigned long)s_send_pos);
            s_active = false;
            return AUDIO_TRANSFER_IO_ERROR;
        }
        if (!ble_service_notify_audio(packet, LL_AUDIO_HEADER_LEN + len)) {
            break;      /* 发送缓冲已满或链路未就绪，下次轮询再发 */
        }
        s_send_pos += len;
        if (s_send_pos > s_sent_end) s_sent_end = s_send_pos;
    }

    /* 还有数据没被确认，而且 2 秒没有进展：从最后确认处重发 */
    const int64_t now = esp_timer_get_time();
    if (s_acked < s_clip.size && now - s_progress_us > ACK_TIMEOUT_US) {
        if (++s_stalls >= MAX_STALLS) {
            ESP_LOGW(TAG, "no progress, pausing at %lu", (unsigned long)s_acked);
            s_active = false;
            return AUDIO_TRANSFER_TIMEOUT;
        }
        ESP_LOGW(TAG, "ack timeout, resend from %lu (%d/%d)", (unsigned long)s_acked,
                 s_stalls, MAX_STALLS);
        s_send_pos = s_acked;
        s_progress_us = now;
    }
    return AUDIO_TRANSFER_RUNNING;
}
