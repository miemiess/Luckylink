#include "recorder.h"

#include <string.h>
#include "board.h"
#include "board_config.h"
#include "clip_store.h"
#include "audio_hw.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

/* I2S 每次读取 20 ms：ES8388 输出 16 位立体声，左右声道都是同一路麦克风信号 */
#define CHUNK_FRAMES        AUDIO_HW_CHUNK_FRAMES
#define STEREO_FRAME_BYTES  AUDIO_HW_FRAME_BYTES
#define MONO_CHUNK_BYTES    (CHUNK_FRAMES * 2)

/* 最新的 200 ms 数据先留在内存里不写 Flash：松开事件经过去抖才到达，
 * 到达时可以按截止点丢掉这段里多录的尾部，而不必回头截断已写入的数据 */
#define HOLD_BYTES          (LL_AUDIO_BYTES_PER_SEC / 5)

#define MIN_CLIP_BYTES      (LL_AUDIO_BYTES_PER_SEC * LL_AUDIO_MIN_MS / 1000)
#define DISCARD_FRAMES      (LL_AUDIO_SAMPLE_RATE * BOARD_MIC_STARTUP_DISCARD_MS / 1000)
#define I2S_READ_TIMEOUT_MS 200
#define RECORDER_TASK_PRIORITY  7
#define ERASE_TASK_PRIORITY     1

typedef enum {
    CMD_START,
    CMD_STOP,
    CMD_ERASE,
} command_type_t;

typedef struct {
    command_type_t type;
    uint32_t clip_id;
    int64_t cutoff_us;
} command_t;

static const char *TAG = "recorder";

static recorder_callback_t s_callback;
static QueueHandle_t s_queue;
static i2s_chan_handle_t s_rx;
static volatile bool s_overflow;
static volatile bool s_recording;
static volatile uint32_t s_elapsed_ms;
static volatile bool s_busy;        /* 已提交开始命令、本次录音还没结束 */
static volatile bool s_cancel;      /* 恢复出厂：作废正在录的片段 */

static int16_t s_stereo[CHUNK_FRAMES * 2];
static uint8_t s_pending[HOLD_BYTES + MONO_CHUNK_BYTES] __attribute__((aligned(4)));

/* ---------------- I2S ---------------- */

static bool IRAM_ATTR on_receive_overflow(i2s_chan_handle_t handle, i2s_event_data_t *event,
                                          void *context)
{
    s_overflow = true;
    return false;
}

/* ---------------- 录音 ---------------- */

/* 录音过程中查看是否收到停止命令。收到返回 true 并给出截止时刻 */
static bool poll_stop(int64_t *cutoff_us)
{
    command_t command;
    while (xQueueReceive(s_queue, &command, 0) == pdTRUE) {
        if (command.type == CMD_STOP) {
            *cutoff_us = command.cutoff_us;
            return true;
        }
        /* 录音期间不会有新的开始命令；擦除请求在录音结束后统一检查 */
    }
    return false;
}

/* 读一块 I2S 数据，取左声道，按板级配置抽取到 16 kHz 并放大，返回单声道字节数；出错返回 -1 */
static int read_mono_chunk(uint8_t *out)
{
    size_t got = 0;
    esp_err_t ret = i2s_channel_read(s_rx, s_stereo, sizeof(s_stereo), &got,
                                     I2S_READ_TIMEOUT_MS);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S read failed: %s", esp_err_to_name(ret));
        return -1;
    }
    if (s_overflow) {
        ESP_LOGE(TAG, "I2S overflow, samples lost");
        return -1;
    }
    const size_t frames = got / STEREO_FRAME_BYTES / BOARD_MIC_DECIMATION;
    int16_t *mono = (int16_t *)out;
    for (size_t i = 0; i < frames; ++i) {
        int32_t sum = 0;
        for (int k = 0; k < BOARD_MIC_DECIMATION; ++k) {
            sum += s_stereo[(i * BOARD_MIC_DECIMATION + k) * 2];
        }
        int32_t sample = sum * BOARD_MIC_DIGITAL_GAIN / BOARD_MIC_DECIMATION;
        if (sample > INT16_MAX) sample = INT16_MAX;
        if (sample < INT16_MIN) sample = INT16_MIN;
        mono[i] = (int16_t)sample;
    }
    return (int)(frames * 2);
}

static void record_clip(uint32_t clip_id)
{
    recorder_event_t result = {
        .type = RECORDER_EVT_FINISHED,
        .clip_id = clip_id,
        .status = LL_IO_ERROR,
        .reason = LL_STOP_ERROR,
    };
    int64_t cutoff_us = 0;
    bool enabled = false;

    if (s_cancel) goto done;
    esp_err_t ret = clip_store_begin(clip_id);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "clip_store_begin failed: %s", esp_err_to_name(ret));
        goto done;
    }
    s_overflow = false;
    ret = audio_hw_rx_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S enable failed: %s", esp_err_to_name(ret));
        goto done;
    }
    enabled = true;

    /* 丢弃时钟启动后的稳定段；期间松开按键则取消本次录音 */
    for (int discarded = 0; discarded < DISCARD_FRAMES;) {
        if (poll_stop(&cutoff_us)) {
            result.status = LL_TOO_SHORT;
            result.reason = LL_STOP_RELEASED;
            goto done;
        }
        const int bytes = read_mono_chunk(s_pending);
        if (bytes < 0) goto done;
        discarded += bytes / 2;
    }

    const int64_t start_us = esp_timer_get_time();
    s_elapsed_ms = 0;
    s_recording = true;
    result.started = true;
    const recorder_event_t started = {.type = RECORDER_EVT_STARTED, .clip_id = clip_id};
    s_callback(&started);

    /* target：本次录音应保留的字节数，起初是容量上限，松开后改为截止点 */
    uint32_t target = clip_store_capacity();
    uint32_t written = 0;
    uint32_t pending = 0;
    result.reason = LL_STOP_LIMIT;
    for (;;) {
        if (s_cancel) goto failed;
        if (result.reason != LL_STOP_RELEASED && poll_stop(&cutoff_us)) {
            int64_t us = cutoff_us - start_us;
            if (us < 0) us = 0;
            const uint64_t samples = (uint64_t)us * LL_AUDIO_SAMPLE_RATE / 1000000;
            if (samples * 2 < target) target = (uint32_t)(samples * 2);
            result.reason = LL_STOP_RELEASED;
        }
        const uint32_t captured = written + pending;
        if (captured >= target) break;

        int bytes = read_mono_chunk(s_pending + pending);
        if (bytes < 0) goto failed;
        if ((uint32_t)bytes > target - captured) bytes = (int)(target - captured);
        pending += (uint32_t)bytes;

        if (pending > HOLD_BYTES) {
            const uint32_t flush = pending - HOLD_BYTES;
            ret = clip_store_append(s_pending, flush);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "write failed: %s", esp_err_to_name(ret));
                goto failed;
            }
            written += flush;
            pending -= flush;
            memmove(s_pending, s_pending + flush, pending);
        }
        s_elapsed_ms = (written + pending) / (LL_AUDIO_BYTES_PER_SEC / 1000);
    }

    /* 停止采集，把截止点之前还没写的数据写完 */
    audio_hw_rx_stop();
    enabled = false;
    s_recording = false;
    const uint32_t keep = target > written ? target - written : 0;
    if (keep > pending) {
        ESP_LOGE(TAG, "internal error: keep %lu > pending %lu", (unsigned long)keep,
                 (unsigned long)pending);
        goto failed;
    }
    if (keep > 0) {
        ret = clip_store_append(s_pending, keep);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "write failed: %s", esp_err_to_name(ret));
            goto failed;
        }
        written += keep;
    }

    if (s_cancel) goto failed;
    result.bytes = written;
    result.duration_ms = written / (LL_AUDIO_BYTES_PER_SEC / 1000);
    if (written < MIN_CLIP_BYTES) {
        result.status = LL_TOO_SHORT;
    } else {
        clip_info_t info;
        ret = clip_store_finish(&info);
        if (ret == ESP_OK) {
            result.status = LL_OK;
            result.crc32 = info.crc32;
        } else {
            result.reason = LL_STOP_ERROR;
        }
    }
    goto done;

failed:
    result.status = LL_IO_ERROR;
    result.reason = LL_STOP_ERROR;

done:
    if (enabled) audio_hw_rx_stop();
    s_recording = false;
    s_elapsed_ms = 0;
    if (result.status != LL_OK) clip_store_abort();
    if (s_cancel) {
        /* 被恢复出厂作废：控制器在 recorder_cancel() 里等待，不再回调 */
        ESP_LOGI(TAG, "clip %lu cancelled", (unsigned long)clip_id);
        s_busy = false;
        return;
    }
    ESP_LOGI(TAG, "clip %lu finished: status %d, reason %d, %lu bytes",
             (unsigned long)clip_id, result.status, result.reason,
             (unsigned long)result.bytes);
    s_busy = false;
    s_callback(&result);
}

static void recorder_task(void *arg)
{
    bool erase_allowed = true;
    for (;;) {
        if (erase_allowed && clip_store_needs_erase()) {
            /* 擦除可能持续数秒：降到低优先级进行，不抢按键和 BLE 的处理时间 */
            vTaskPrioritySet(NULL, ERASE_TASK_PRIORITY);
            const esp_err_t erased = clip_store_erase();
            vTaskPrioritySet(NULL, RECORDER_TASK_PRIORITY);
            if (erased == ESP_OK) {
                const recorder_event_t ready = {.type = RECORDER_EVT_SLOT_READY};
                s_callback(&ready);
            } else {
                erase_allowed = false;  /* 失败后等下一次明确请求再试，避免死循环 */
            }
        }
        command_t command;
        if (xQueueReceive(s_queue, &command, portMAX_DELAY) != pdTRUE) continue;
        switch (command.type) {
        case CMD_START:
            record_clip(command.clip_id);
            erase_allowed = true;
            break;
        case CMD_ERASE:
            erase_allowed = true;
            break;
        case CMD_STOP:
            break;      /* 已经结束的录音留下的停止命令，忽略 */
        }
    }
}

esp_err_t recorder_init(recorder_callback_t callback)
{
    if (!callback) return ESP_ERR_INVALID_ARG;
    s_callback = callback;
    s_queue = xQueueCreate(4, sizeof(command_t));
    if (!s_queue) return ESP_ERR_NO_MEM;

    /* ES8388 和 I2S 由 audio_hw_init() 初始化 */
    s_rx = audio_hw_rx();
    if (!s_rx) return ESP_ERR_INVALID_STATE;
    const i2s_event_callbacks_t callbacks = {.on_recv_q_ovf = on_receive_overflow};
    esp_err_t ret = i2s_channel_register_event_callback(s_rx, &callbacks, NULL);
    if (ret != ESP_OK) return ret;
    if (xTaskCreate(recorder_task, "recorder", 4096, NULL, RECORDER_TASK_PRIORITY, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t recorder_start(uint32_t clip_id)
{
    const command_t command = {.type = CMD_START, .clip_id = clip_id};
    s_cancel = false;
    s_busy = true;
    if (xQueueSend(s_queue, &command, 0) != pdTRUE) {
        s_busy = false;
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

bool recorder_cancel(uint32_t timeout_ms)
{
    if (!s_busy) return true;
    s_cancel = true;
    recorder_stop(esp_timer_get_time());    /* 唤醒还在丢弃稳定段的录音 */
    for (uint32_t waited = 0; s_busy && waited < timeout_ms; waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return !s_busy;
}

void recorder_stop(int64_t cutoff_us)
{
    const command_t command = {.type = CMD_STOP, .cutoff_us = cutoff_us};
    xQueueSend(s_queue, &command, 0);
}

void recorder_request_erase(void)
{
    const command_t command = {.type = CMD_ERASE};
    xQueueSend(s_queue, &command, 0);
}

uint32_t recorder_elapsed_ms(void)
{
    return s_recording ? s_elapsed_ms : 0;
}
