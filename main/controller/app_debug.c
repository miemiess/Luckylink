/*
 * 调试命令（只由串口控制台经控制器队列触发，在控制器任务里执行）。
 */
#include "app_priv.h"
#include "esp_log.h"

#define TONE_CHUNK_SAMPLES      256

static const char *TAG = "app";

/* 1 kHz 提示音：响 200 ms、停 100 ms，循环 */
static int16_t tone_sample(uint32_t index)
{
    static const int16_t sine16[16] = {
        0, 2296, 4243, 5543, 6000, 5543, 4243, 2296,
        0, -2296, -4243, -5543, -6000, -5543, -4243, -2296,
    };
    const uint32_t ms = index / (LL_AUDIO_SAMPLE_RATE / 1000);
    return ms % 300 >= 200 ? 0 : sine16[index % 16];
}

/* 生成 offset 起的一块提示音，返回字节数 */
static uint32_t tone_chunk(int16_t *chunk, uint32_t offset, uint32_t size)
{
    const uint32_t len = BSP_MIN(size - offset, (uint32_t)(TONE_CHUNK_SAMPLES * 2));
    for (uint32_t i = 0; i < len / 2; ++i) chunk[i] = tone_sample(offset / 2 + i);
    return len;
}

/* 不经过 BLE，直接在收件箱里生成一条完整留言（走与下行相同的 begin/write/commit） */
void app_debug_add_tone(uint32_t duration_ms)
{
    static int16_t chunk[TONE_CHUNK_SAMPLES];
    duration_ms = BSP_CLAMP(duration_ms, (uint32_t)LL_AUDIO_MIN_MS, (uint32_t)LL_AUDIO_MAX_MS);
    const uint32_t size = duration_ms * (LL_AUDIO_BYTES_PER_SEC / 1000);

    uint32_t crc = 0;
    for (uint32_t offset = 0; offset < size;) {
        const uint32_t len = tone_chunk(chunk, offset, size);
        crc = bsp_crc32(crc, chunk, len);
        offset += len;
    }

    const uint32_t id = inbox_store_max_id() + 1;
    const inbox_begin_result_t begin = inbox_store_begin(id, size, crc);
    if (begin.status != LL_OK) {
        app_set_message("Tone refused: status %d", begin.status);
        return;
    }
    esp_err_t ret = ESP_OK;
    for (uint32_t offset = 0; offset < size && ret == ESP_OK;) {
        const uint32_t len = tone_chunk(chunk, offset, size);
        ret = inbox_store_write(id, offset, chunk, len);
        offset += len;
    }
    if (ret == ESP_OK) ret = inbox_store_set_received(id, size);
    const ll_status_t status = ret == ESP_OK ? inbox_store_commit(id, size, crc) : LL_IO_ERROR;
    if (status != LL_OK) {
        inbox_store_abort(id);
        app_set_message("Tone failed: status %d", status);
        return;
    }
    app_set_message("Test message #%lu added (%lu ms)", (unsigned long)id,
                    (unsigned long)duration_ms);
}

void app_debug_list_inbox(void)
{
    static const char *const states[] = {"receiving", "queued", "playing"};
    inbox_msg_t messages[INBOX_MAX_MSGS];
    const size_t count = inbox_store_list(messages, INBOX_MAX_MSGS);
    ESP_LOGI(TAG, "playlist v%lu: %u messages, play %s", (unsigned long)inbox_store_version(),
             (unsigned)count, g_app.play_enabled ? "ON" : "OFF");
    for (size_t i = 0; i < count; ++i) {
        const bool playing = g_app.play_token != 0 && messages[i].id == g_app.play_msg;
        ESP_LOGI(TAG, "  %u. #%lu %lu bytes %s (%lu received)", (unsigned)i + 1,
                 (unsigned long)messages[i].id, (unsigned long)messages[i].size,
                 states[playing ? LL_MSG_PLAYING : messages[i].state],
                 (unsigned long)messages[i].received);
    }
}
