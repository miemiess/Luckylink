#include "player.h"

#include <math.h>
#include <string.h>
#include "audio_hw.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "inbox_store.h"
#include "ll_protocol.h"

#define CHUNK_SAMPLES       AUDIO_HW_CHUNK_FRAMES           /* 20 ms */
#define CHUNK_BYTES         (CHUNK_SAMPLES * 2)
#define DRAIN_MS            200     /* 自然播完后等 DMA 里的数据放完 */
#define WRITE_TIMEOUT_MS    500
#define START_TIMEOUT_MS    500
#define STOP_TIMEOUT_MS     500
#define PLAYER_TASK_PRIORITY 7
#define DING_MS             400
#define DING_BYTES          (LL_AUDIO_BYTES_PER_SEC / 1000 * DING_MS)

typedef struct {
    uint32_t msg_id;
    uint32_t size;
    uint32_t token;
    bool ding;          /* 内置提示音，不读收件箱、不回调 */
} play_command_t;

static const char *TAG = "player";

static player_callback_t s_callback;
static QueueHandle_t s_queue;
static SemaphoreHandle_t s_started;     /* 播放已开始或启动失败 */
static SemaphoreHandle_t s_stopped;     /* 应停止请求而结束 */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_playing;
static volatile bool s_stop_request;
static volatile uint32_t s_played_bytes;
static esp_err_t s_start_result;

static int16_t s_mono[CHUNK_SAMPLES];
static int16_t s_stereo[CHUNK_SAMPLES * 2];

/* 读一块单声道 PCM 并复制到左右声道，返回立体声字节数；出错返回 -1 */
static int load_chunk(const play_command_t *command, uint32_t offset)
{
    uint32_t len = command->size - offset;
    if (len > CHUNK_BYTES) len = CHUNK_BYTES;
    if (command->ding) {
        /* “叮”：1318 Hz 加一点 2637 Hz 泛音，指数衰减 */
        for (uint32_t i = 0; i < len / 2; ++i) {
            const float t = (float)(offset / 2 + i) / LL_AUDIO_SAMPLE_RATE;
            const float env = expf(-t * 9.0f) * (t < 0.003f ? t / 0.003f : 1.0f);
            const float wave = sinf(2.0f * (float)M_PI * 1318.5f * t) +
                               0.3f * sinf(2.0f * (float)M_PI * 2637.0f * t);
            s_mono[i] = (int16_t)(9000.0f * env * wave);
        }
    } else if (inbox_store_read(command->msg_id, offset, s_mono, len) != ESP_OK) {
        return -1;
    }
    const size_t samples = len / 2;
    audio_hw_apply_volume(s_mono, samples);
    for (size_t i = 0; i < samples; ++i) {
        s_stereo[i * 2] = s_mono[i];
        s_stereo[i * 2 + 1] = s_mono[i];
    }
    return (int)(samples * AUDIO_HW_FRAME_BYTES);
}

/* 播放结束时决定由谁收尾：停止请求方等信号量，否则回调 */
static void finish(const play_command_t *command, bool error)
{
    bool stopped_by_request;
    portENTER_CRITICAL(&s_mux);
    stopped_by_request = s_stop_request;
    s_playing = false;
    s_stop_request = false;
    portEXIT_CRITICAL(&s_mux);

    const player_finished_t finished = {
        .token = command->token,
        .msg_id = command->msg_id,
        .played_ms = s_played_bytes / (LL_AUDIO_BYTES_PER_SEC / 1000),
        .error = error,
    };
    if (stopped_by_request) {
        xSemaphoreGive(s_stopped);
    } else if (!command->ding) {
        s_callback(&finished);
    }
}

static void play(const play_command_t *command)
{
    i2s_chan_handle_t tx = audio_hw_tx();
    s_played_bytes = 0;
    bool error = false;
    bool enabled = false;

    int bytes = load_chunk(command, 0);
    esp_err_t ret = bytes > 0 ? ESP_OK : ESP_FAIL;
    if (ret == ESP_OK) ret = audio_hw_speaker(true);
    size_t loaded = 0;
    if (ret == ESP_OK) ret = i2s_channel_preload_data(tx, s_stereo, (size_t)bytes, &loaded);
    if (ret == ESP_OK) ret = i2s_channel_enable(tx);
    enabled = (ret == ESP_OK);

    /* 通知 player_play()：已经开始输出，或启动失败 */
    s_start_result = ret;
    xSemaphoreGive(s_started);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(ret));
        error = true;
        goto done;
    }

    /* 预加载可能没有装下整块，剩余部分正常写入 */
    uint32_t offset = 0;
    size_t written = 0;
    if (loaded < (size_t)bytes) {
        ret = i2s_channel_write(tx, (uint8_t *)s_stereo + loaded, (size_t)bytes - loaded,
                                &written, WRITE_TIMEOUT_MS);
    }
    offset += (uint32_t)bytes / 2;
    s_played_bytes = offset;

    while (ret == ESP_OK && offset < command->size && !s_stop_request) {
        bytes = load_chunk(command, offset);
        if (bytes < 0) {
            ret = ESP_FAIL;
            break;
        }
        ret = i2s_channel_write(tx, s_stereo, (size_t)bytes, &written, WRITE_TIMEOUT_MS);
        offset += (uint32_t)bytes / 2;
        s_played_bytes = offset;
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "message %lu: playback error at %lu: %s",
                 (unsigned long)command->msg_id, (unsigned long)offset, esp_err_to_name(ret));
        error = true;
    } else if (!s_stop_request) {
        /* 自然播完：等 DMA 里的最后一段放完（自动补静音），期间也能被停止 */
        for (int waited = 0; waited < DRAIN_MS && !s_stop_request; waited += 20) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }

done:
    if (enabled) i2s_channel_disable(tx);
    audio_hw_speaker(false);
    finish(command, error);
}

static void player_task(void *arg)
{
    for (;;) {
        play_command_t command;
        if (xQueueReceive(s_queue, &command, portMAX_DELAY) == pdTRUE) play(&command);
    }
}

esp_err_t player_init(player_callback_t callback)
{
    if (!callback) return ESP_ERR_INVALID_ARG;
    s_callback = callback;
    s_queue = xQueueCreate(1, sizeof(play_command_t));
    s_started = xSemaphoreCreateBinary();
    s_stopped = xSemaphoreCreateBinary();
    if (!s_queue || !s_started || !s_stopped) return ESP_ERR_NO_MEM;
    if (xTaskCreate(player_task, "player", 3072, NULL, PLAYER_TASK_PRIORITY, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t player_play(uint32_t msg_id, uint32_t size, uint32_t token)
{
    if (size < 2) return ESP_ERR_INVALID_SIZE;
    portENTER_CRITICAL(&s_mux);
    const bool busy = s_playing;
    if (!busy) {
        s_playing = true;
        s_stop_request = false;
    }
    portEXIT_CRITICAL(&s_mux);
    if (busy) return ESP_ERR_INVALID_STATE;

    xSemaphoreTake(s_started, 0);   /* 清掉可能残留的信号 */
    const play_command_t command = {.msg_id = msg_id, .size = size, .token = token};
    if (xQueueSend(s_queue, &command, 0) != pdTRUE) {
        s_playing = false;
        return ESP_ERR_TIMEOUT;
    }
    if (xSemaphoreTake(s_started, pdMS_TO_TICKS(START_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    return s_start_result;
}

bool player_stop(uint32_t *played_ms)
{
    portENTER_CRITICAL(&s_mux);
    const bool playing = s_playing;
    if (playing) s_stop_request = true;
    portEXIT_CRITICAL(&s_mux);
    if (!playing) return false;

    if (xSemaphoreTake(s_stopped, pdMS_TO_TICKS(STOP_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "stop timed out");
    }
    if (played_ms) *played_ms = s_played_bytes / (LL_AUDIO_BYTES_PER_SEC / 1000);
    return true;
}

bool player_active(void)
{
    return s_playing;
}

void player_ding(void)
{
    portENTER_CRITICAL(&s_mux);
    const bool busy = s_playing;
    if (!busy) {
        s_playing = true;
        s_stop_request = false;
    }
    portEXIT_CRITICAL(&s_mux);
    if (busy) return;
    const play_command_t command = {.size = DING_BYTES, .ding = true};
    if (xQueueSend(s_queue, &command, 0) != pdTRUE) s_playing = false;
}
