#include "player.h"

#include <math.h>
#include <string.h>
#include "app_config.h"
#include "bsp_board.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "inbox_store.h"
#include "ll_protocol.h"
#include "voices.h"

#define CHUNK_SAMPLES       BOARD_AUDIO_CHUNK_FRAMES        /* 20 ms */
#define CHUNK_BYTES         (CHUNK_SAMPLES * 2)
#define DRAIN_MS            200     /* 自然播完后等 DMA 里的数据放完 */
#define WRITE_TIMEOUT_MS    500
#define START_TIMEOUT_MS    500
#define STOP_TIMEOUT_MS     500
#define DING_MS             400
#define DING_BYTES          (LL_AUDIO_BYTES_PER_SEC / 1000 * DING_MS)
#define WAKE_MS             650     /* 唤醒提示音：两个上行的音，第二个在 WAKE_NOTE_MS 处响起 */
#define WAKE_NOTE_MS        180
#define WAKE_BYTES          (LL_AUDIO_BYTES_PER_SEC / 1000 * WAKE_MS)

/* 内置提示音：不读收件箱、不回调 */
typedef enum {
    SOUND_NONE = 0,     /* 播放收件箱里的留言 */
    SOUND_DING,         /* “叮”：列表为空、短按播放关闭 */
    SOUND_WAKE,         /* “叮咚”（上行）：从深度睡眠被按键唤醒 */
} builtin_sound_t;

typedef struct {
    uint32_t msg_id;
    uint32_t size;
    uint32_t token;
    builtin_sound_t sound;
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

/* 一个带 3 ms 起音、指数衰减的音（加一点二次泛音），t 为该音开始后的秒数 */
static float bell(float freq, float t, float decay)
{
    if (t < 0.0f) return 0.0f;
    const float env = expf(-t * decay) * (t < 0.003f ? t / 0.003f : 1.0f);
    return env * (sinf(2.0f * (float)M_PI * freq * t) + 0.3f * sinf(4.0f * (float)M_PI * freq * t));
}

/* 读一块单声道 PCM 到 s_mono，返回样本数；出错返回 -1。音量和左右声道由功放驱动处理 */
static int load_chunk(const play_command_t *command, uint32_t offset)
{
    uint32_t len = command->size - offset;
    if (len > CHUNK_BYTES) len = CHUNK_BYTES;
    if (command->sound == SOUND_WAKE) {
        /* “叮咚”：C6 → G6，第二个音在前一个还没完全消失时响起，听起来是“醒来了” */
        for (uint32_t i = 0; i < len / 2; ++i) {
            const float t = (float)(offset / 2 + i) / LL_AUDIO_SAMPLE_RATE;
            const float wave = bell(1046.5f, t, 9.0f) + bell(1568.0f, t - WAKE_NOTE_MS / 1000.0f, 7.0f);
            s_mono[i] = (int16_t)(8000.0f * wave);
        }
    } else if (command->sound == SOUND_DING) {
        /* “叮”：1318 Hz 加一点 2637 Hz 泛音，指数衰减 */
        for (uint32_t i = 0; i < len / 2; ++i) {
            const float t = (float)(offset / 2 + i) / LL_AUDIO_SAMPLE_RATE;
            const float env = expf(-t * 9.0f) * (t < 0.003f ? t / 0.003f : 1.0f);
            const float wave = sinf(2.0f * (float)M_PI * 1318.5f * t) +
                               0.3f * sinf(2.0f * (float)M_PI * 2637.0f * t);
            s_mono[i] = (int16_t)(9000.0f * env * wave);
        }
    } else if (LL_SHOW_IS_VOICE(command->msg_id)) {
        /* 展示版本内置语音：从固件里解码 */
        if (voices_read(command->msg_id - LL_SHOW_VOICE_ID_BASE, offset, s_mono, len) != ESP_OK) {
            return -1;
        }
    } else if (inbox_store_read(command->msg_id, offset, s_mono, len) != ESP_OK) {
        return -1;
    }
    return (int)(len / 2);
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
    } else if (command->sound == SOUND_NONE) {
        s_callback(&finished);
    }
}

static void play(const play_command_t *command)
{
    max98357a_handle_t speaker = bsp_board()->speaker;
    s_played_bytes = 0;
    bool error = false;
    uint32_t offset = 0;

    /* 第一块随启动一起装入 DMA，开头没有静音空隙 */
    int samples = load_chunk(command, 0);
    esp_err_t ret = samples > 0 ? max98357a_start(speaker, s_mono, (size_t)samples) : ESP_FAIL;

    /* 通知 player_play()：已经开始输出，或启动失败 */
    s_start_result = ret;
    xSemaphoreGive(s_started);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(ret));
        error = true;
        goto done;
    }
    offset = (uint32_t)samples * 2;
    s_played_bytes = offset;

    while (ret == ESP_OK && offset < command->size && !s_stop_request) {
        samples = load_chunk(command, offset);
        if (samples < 0) {
            ret = ESP_FAIL;
            break;
        }
        ret = max98357a_write(speaker, s_mono, (size_t)samples, WRITE_TIMEOUT_MS);
        offset += (uint32_t)samples * 2;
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
    max98357a_stop(speaker);    /* 停止时钟：功放不能关断，没有时钟即无输出 */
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
    if (!bsp_board()->speaker) return ESP_ERR_INVALID_STATE;  /* 须先 bsp_board_audio_init() */
    s_callback = callback;
    s_queue = xQueueCreate(1, sizeof(play_command_t));
    s_started = xSemaphoreCreateBinary();
    s_stopped = xSemaphoreCreateBinary();
    if (!s_queue || !s_started || !s_stopped) return ESP_ERR_NO_MEM;
    if (xTaskCreate(player_task, "player", APP_TASK_PLAYER_STACK, NULL, APP_TASK_PLAYER_PRIO,
                    NULL) != pdPASS) {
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

/* 播放内置提示音：正在播放时不打断，直接放弃 */
static void play_builtin(builtin_sound_t sound, uint32_t size)
{
    portENTER_CRITICAL(&s_mux);
    const bool busy = s_playing;
    if (!busy) {
        s_playing = true;
        s_stop_request = false;
    }
    portEXIT_CRITICAL(&s_mux);
    if (busy) return;
    const play_command_t command = {.size = size, .sound = sound};
    if (xQueueSend(s_queue, &command, 0) != pdTRUE) s_playing = false;
}

void player_ding(void)
{
    play_builtin(SOUND_DING, DING_BYTES);
}

void player_wake_chime(void)
{
    play_builtin(SOUND_WAKE, WAKE_BYTES);
}
