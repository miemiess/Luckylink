#include "app_controller.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "audio_hw.h"
#include "board.h"
#include "board_config.h"
#include "audio_transfer.h"
#include "buttons.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "event_store.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "inbox_store.h"
#include "indicators.h"
#include "nvs.h"
#include "player.h"
#include "recorder.h"
#include "rx_transfer.h"

#define EVENT_QUEUE_LEN         16
#define OUTBOX_LEN              48      /* 待发 EVENT 帧：握手时最多 结果+状态+32 条问候+元数据+模式 */
/* 最近处理过的 tx_id，用于重复请求的幂等应答。APP 的 tx_id 到 65535 后回绕到 1，
 * 同一个值要再过 65535 条命令才重现，早已被挤出这 32 条缓存，不会误判为重复请求 */
#define TX_CACHE_LEN            32
#define TICK_MS                 10

#define HELLO_RETRY_US          (5 * 1000 * 1000)
#define HELLO_ROUND_TRIES       3
#define HELLO_ROUND_PAUSE_US    (30 * 1000 * 1000)

#define NVS_NAMESPACE           "ll_app"
#define KEY_PLAY_ENABLED        "play"
#define KEY_FAMILY_HELLO        "fh"
#define KEY_FAMILY_RESULTS      "fh_res"

/* 家人问候：黄灯呼吸 5 分钟、暂停 10 分钟，循环；累计 12 小时没确认则超时取消 */
#define FAMILY_ON_S             (5 * 60)
#define FAMILY_CYCLE_S          (15 * 60)
#define FAMILY_MAX_S            (12 * 3600)
#define FAMILY_SAVE_PERIOD_S    60      /* 计时每分钟持久化一次，重启后接着计时 */
#define FAMILY_RESULTS_MAX      4

typedef enum {
    APP_EVT_BUTTON,
    APP_EVT_LINK,
    APP_EVT_CONTROL,
    APP_EVT_RECORDER,
    APP_EVT_PLAYER,
    APP_EVT_FACTORY_RESET,
    APP_EVT_DEBUG_TONE,
    APP_EVT_DEBUG_INBOX,
    APP_EVT_RX_WAKE,        /* 收到下行数据包：只为尽快唤醒控制器 */
    APP_EVT_DEBUG_FAMILY,
} app_event_type_t;

typedef struct {
    app_event_type_t type;
    union {
        struct {
            button_event_t event;
            int64_t time_us;
        } button;
        uint8_t frame[LL_FRAME_LEN];
        recorder_event_t recorder;
        player_finished_t player;
        uint32_t value;
    };
} app_event_t;

typedef struct {
    uint16_t tx_id;
    uint8_t request[LL_FRAME_LEN];
    ll_event_t response;
} tx_entry_t;

static const char *TAG = "app";

static QueueHandle_t s_queue;
static SemaphoreHandle_t s_snapshot_lock;
static app_snapshot_t s_snapshot;
static char s_message[sizeof(((app_snapshot_t *)0)->message)];
static nvs_handle_t s_nvs;

static ll_main_state_t s_state = LL_STATE_BOOT;
static bool s_session_ok;
static uint32_t s_sequence;

static bool s_audio_ok;
static uint32_t s_record_clip;
static bool s_record_started;

static tx_entry_t s_tx_cache[TX_CACHE_LEN];
static int s_tx_count;
static int s_tx_next;

static uint8_t s_outbox[OUTBOX_LEN][LL_FRAME_LEN];
static int s_outbox_head;
static int s_outbox_count;

static uint32_t s_hello_inflight;   /* 正在等待确认的 HELLO，0 表示没有 */
static int s_hello_tries;
static int64_t s_hello_next_us;

/* 下行与播放 */
static bool s_play_enabled = true;
static uint32_t s_play_token_next;
static uint32_t s_play_token;       /* 当前播放的标识，0 表示没有在播放 */
static uint32_t s_play_msg;
static uint32_t s_play_duration_ms;
/* 按键2按下时被停止的播放：结束原因要等判定出短按/长按后才知道 */
static bool s_voice_interrupted;
static uint32_t s_voice_interrupted_msg;
static uint32_t s_voice_interrupted_ms;
/* 家人问候：待确认的那一条，以及待发给 APP 的结果（确认 / 超时） */
typedef struct {
    uint32_t id;            /* app_hello_id，0 表示没有待确认的问候 */
    uint32_t pending_s;     /* 已等待的秒数 */
} family_hello_t;

typedef struct {
    uint32_t id;
    uint32_t result;        /* ll_hello_result_t */
    uint32_t elapsed_s;
} family_result_t;

static family_hello_t s_family;
static uint32_t s_family_saved_s;
static int64_t s_family_tick_us;
static family_result_t s_family_results[FAMILY_RESULTS_MAX];
static size_t s_family_result_count;
static uint32_t s_family_inflight;
static int s_family_tries;
static int64_t s_family_next_us;

/* 最近一次推送给 APP 的播放列表版本和开关，-1 表示本次会话还没推送过 */
static int64_t s_list_sent_version = -1;
static int s_list_sent_enabled = -1;

/* ---------------- 工具函数 ---------------- */

static void set_message(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(s_message, sizeof(s_message), format, args);
    va_end(args);
    ESP_LOGI(TAG, "%s", s_message);
}

static void set_state(ll_main_state_t state)
{
    s_state = state;
}

static bool is_ready(const ble_link_state_t *link)
{
    return link->authorized && link->event_subscribed && link->audio_subscribed &&
           s_session_ok;
}

static bool ready_now(void)
{
    ble_link_state_t link;
    ble_service_get_state(&link);
    return is_ready(&link);
}

static uint32_t uptime_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool battery_critical(void)
{
    battery_status_t battery;
    battery_get(&battery);
    return battery.level == BATTERY_CRITICAL;
}

/* ---------------- 发往 APP 的事件 ---------------- */

static void outbox_push(ll_event_t *event)
{
    if (s_outbox_count == OUTBOX_LEN) {
        ESP_LOGW(TAG, "outbox full, event 0x%02x dropped", event->type);
        return;
    }
    event->sequence = ++s_sequence;
    const int tail = (s_outbox_head + s_outbox_count) % OUTBOX_LEN;
    ll_event_encode(event, s_outbox[tail]);
    s_outbox_count++;
}

static void outbox_pump(void)
{
    while (s_outbox_count > 0) {
        if (!ble_service_notify_event(s_outbox[s_outbox_head], LL_FRAME_LEN)) break;
        s_outbox_head = (s_outbox_head + 1) % OUTBOX_LEN;
        s_outbox_count--;
    }
}

/* 业务事件只发给已完成握手的 APP；未就绪时不排队，
 * APP 重连握手后会通过 STATUS、HELLO 重发、CLIP_META 和 MSG_LIST 得到最新状态 */
static void send_event(ll_event_type_t type, ll_status_t status, uint32_t object_id,
                       uint32_t arg0, uint32_t arg1)
{
    if (!ready_now()) return;
    ll_event_t event = {
        .type = type, .status = status, .object_id = object_id, .arg0 = arg0, .arg1 = arg1,
    };
    outbox_push(&event);
}

static void send_status(void)
{
    battery_status_t battery;
    battery_get(&battery);
    clip_info_t clip = {0};
    const bool has_clip = clip_store_pending(&clip);
    const ll_status_fields_t fields = {
        .state = s_state,
        .percent = battery.percent,
        .battery_level = (uint8_t)battery.level,
        .has_clip = has_clip,
        .has_unacked_hello = event_store_count() > 0,
        .receiving = rx_transfer_active(),
        .play_enabled = s_play_enabled,
        .playing = s_play_token != 0,
        .family_hello = s_family.id != 0,
        .queued = inbox_store_queued_count(),
    };
    send_event(LL_EVT_STATUS, LL_OK, has_clip ? clip.id : 0, battery.mv,
               ll_status_bits(&fields));
}

static void send_hello(const hello_record_t *record)
{
    send_event(LL_EVT_HELLO, LL_OK, record->id, record->uptime_ms, record->battery_mv);
}

static void send_clip_meta(void)
{
    clip_info_t clip;
    if (clip_store_pending(&clip)) {
        send_event(LL_EVT_CLIP_META, LL_OK, clip.id, clip.size, clip.crc32);
    }
}

/* 推送完整的播放列表：按播放顺序每条一个 INBOX_ITEM，最后 PLAYLIST 作为结束标记 */
static void send_playlist(void)
{
    if (!ready_now()) return;
    inbox_msg_t messages[INBOX_MAX_MSGS];
    const size_t count = inbox_store_list(messages, INBOX_MAX_MSGS);
    uint8_t queued = 0;
    for (size_t i = 0; i < count; ++i) {
        ll_msg_state_t state = messages[i].state;
        if (state == LL_MSG_QUEUED) {
            queued++;
            if (s_play_token != 0 && messages[i].id == s_play_msg) state = LL_MSG_PLAYING;
        }
        send_event(LL_EVT_INBOX_ITEM, LL_OK, messages[i].id, messages[i].size,
                   (uint32_t)state | ((uint32_t)messages[i].position << 8));
    }
    const uint32_t version = inbox_store_version();
    send_event(LL_EVT_PLAYLIST, LL_OK, version, s_play_enabled, queued);
    s_list_sent_version = version;
    s_list_sent_enabled = s_play_enabled;
}

/* 拒绝一次操作：红色短闪并把原因告诉 APP */
static void refuse(ll_status_t status, uint32_t object_id, ll_module_t module,
                   const char *what)
{
    static const char *const names[] = {
        [LL_BUSY] = "BUSY", [LL_NO_SPACE] = "NO_SPACE", [LL_IO_ERROR] = "IO_ERROR",
        [LL_TOO_SHORT] = "TOO_SHORT", [LL_LOW_BATTERY] = "LOW_BATTERY",
        [LL_TIMEOUT] = "TIMEOUT",
    };
    const char *name = (status < sizeof(names) / sizeof(names[0]) && names[status])
                           ? names[status]
                           : "ERROR";
    indicators_notify_fault();
    send_event(LL_EVT_ERROR, status, object_id, module, 0);
    set_message("%s: %s", what, name);
}


/* ---------------- 播放 ---------------- */

/* 短按：播放列表第 1 条。播完才从列表删除（防误触） */
static void start_playback(const inbox_msg_t *message)
{
    if (player_active() && s_play_token == 0) player_stop(NULL);    /* “叮”还没响完 */
    const uint32_t token = ++s_play_token_next ? s_play_token_next : ++s_play_token_next;
    const esp_err_t ret = player_play(message->id, message->size, token);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "play message %lu failed: %s", (unsigned long)message->id,
                 esp_err_to_name(ret));
        refuse(LL_IO_ERROR, message->id, LL_MODULE_PLAYER, "Play failed");
        return;
    }
    s_play_token = token;
    s_play_msg = message->id;
    s_play_duration_ms = message->size / (LL_AUDIO_BYTES_PER_SEC / 1000);
    indicators_set_playing(true);
    send_event(LL_EVT_PLAYBACK_STARTED, LL_OK, message->id, s_play_duration_ms,
               inbox_store_queued_count());
    send_playlist();        /* 这条的状态变为“正在播放” */
    set_message("Playing message #%lu %lu.%lus", (unsigned long)message->id,
                (unsigned long)(s_play_duration_ms / 1000),
                (unsigned long)(s_play_duration_ms % 1000 / 100));
}

/* 完整播完：从列表删除（连同音频），列表变化会推送给 APP */
static void complete_playback(uint32_t id, uint32_t played_ms)
{
    send_event(LL_EVT_PLAYBACK_FINISHED, LL_OK, id, played_ms, LL_PLAY_END_COMPLETE);
    inbox_store_delete(id, NULL);
    set_message("Message #%lu played, removed", (unsigned long)id);
}

/* 由控制器主动停止播放。返回 true 表示打断了一次正在进行的播放，
 * *msg / *played_ms 给出被打断的留言和已播放时长，结束事件由调用者发送。
 * 如果播放恰好已经自然结束，这里直接按“播完”发送结束事件并返回 false */
static bool stop_playback(uint32_t *msg, uint32_t *played_ms)
{
    if (s_play_token == 0) return false;
    uint32_t ms = 0;
    const bool stopped = player_stop(&ms);
    const uint32_t id = s_play_msg;
    s_play_token = 0;       /* 之后到达的旧结束回调会被忽略 */
    s_play_msg = 0;
    indicators_set_playing(false);
    if (!stopped) {
        complete_playback(id, s_play_duration_ms);  /* 恰好已经自然播完 */
        return false;
    }
    if (msg) *msg = id;
    if (played_ms) *played_ms = ms;
    return true;
}

static void stop_playback_with_reason(ll_play_end_t reason)
{
    uint32_t id = 0, ms = 0;
    if (stop_playback(&id, &ms)) {
        send_event(LL_EVT_PLAYBACK_FINISHED, LL_OK, id, ms, reason);
    }
}

static void handle_player_finished(const player_finished_t *finished)
{
    if (finished->token != s_play_token) return;    /* 已被主动停止的旧播放 */
    s_play_token = 0;
    s_play_msg = 0;
    indicators_set_playing(false);
    if (finished->error) {
        /* 播放出错：留言保留在列表里 */
        send_event(LL_EVT_PLAYBACK_FINISHED, LL_OK, finished->msg_id, finished->played_ms,
                   LL_PLAY_END_ERROR);
        refuse(LL_IO_ERROR, finished->msg_id, LL_MODULE_PLAYER, "Playback error");
        return;
    }
    complete_playback(finished->msg_id, finished->played_ms);
}

/* 播放列表或开关有变化时推送给 APP，并更新黄色闪烁和低电量提示 */
static void playlist_service(void)
{
    indicators_set_unplayed(s_play_enabled && inbox_store_queued_count() > 0);
    battery_status_t battery;
    battery_get(&battery);
    indicators_set_low_battery(battery.level == BATTERY_LOW ||
                               battery.level == BATTERY_CRITICAL);
    if (!ready_now() || s_list_sent_version < 0) return;
    if (s_list_sent_version != (int64_t)inbox_store_version() ||
        s_list_sent_enabled != (int)s_play_enabled) {
        send_playlist();
    }
}

static void save_play_enabled(void)
{
    esp_err_t ret = nvs_set_u8(s_nvs, KEY_PLAY_ENABLED, s_play_enabled);
    if (ret == ESP_OK) ret = nvs_commit(s_nvs);
    if (ret != ESP_OK) ESP_LOGE(TAG, "save play mode failed: %s", esp_err_to_name(ret));
}

/* ---------------- 下行接收 ---------------- */

static void stop_receiving(void)
{
    if (!rx_transfer_active()) return;
    rx_transfer_stop();
}

/* MSG_BEGIN 通过后：确保续传点所在的块已擦除，然后发第一个 RX_ACK */
static void start_receiving(uint32_t id, uint32_t size, uint32_t resume, uint32_t window)
{
    esp_err_t ret = inbox_store_prepare(id, resume);
    if (ret != ESP_OK) {
        inbox_store_abort(id);
        refuse(LL_IO_ERROR, id, LL_MODULE_INBOX, "Receive failed");
        return;
    }
    rx_transfer_start(id, size, resume, window);
    send_event(LL_EVT_RX_ACK, LL_OK, id, resume, 0);
    set_message("Receiving message #%lu", (unsigned long)id);
}

static void rx_service(void)
{
    uint32_t ack = 0;
    switch (rx_transfer_poll(&ack)) {
    case RX_POLL_ACK:
        send_event(LL_EVT_RX_ACK, LL_OK, rx_transfer_msg_id(), ack, 0);
        break;
    case RX_POLL_IO_ERROR:
        refuse(LL_IO_ERROR, rx_transfer_msg_id(), LL_MODULE_RX_TRANSFER, "Receive failed");
        break;
    default:
        break;
    }
}

/* ---------------- 家人问候（规范 8.4） ---------------- */

static void family_save(void)
{
    esp_err_t ret;
    if (s_family.id != 0) {
        ret = nvs_set_blob(s_nvs, KEY_FAMILY_HELLO, &s_family, sizeof(s_family));
    } else {
        ret = nvs_erase_key(s_nvs, KEY_FAMILY_HELLO);
        if (ret == ESP_ERR_NVS_NOT_FOUND) ret = ESP_OK;
    }
    if (ret == ESP_OK) {
        ret = s_family_result_count
                  ? nvs_set_blob(s_nvs, KEY_FAMILY_RESULTS, s_family_results,
                                 s_family_result_count * sizeof(family_result_t))
                  : nvs_erase_key(s_nvs, KEY_FAMILY_RESULTS);
        if (ret == ESP_ERR_NVS_NOT_FOUND) ret = ESP_OK;
    }
    if (ret == ESP_OK) ret = nvs_commit(s_nvs);
    if (ret != ESP_OK) ESP_LOGE(TAG, "save family hello failed: %s", esp_err_to_name(ret));
    s_family_saved_s = s_family.pending_s;
}

static void family_load(void)
{
    size_t size = sizeof(s_family);
    if (nvs_get_blob(s_nvs, KEY_FAMILY_HELLO, &s_family, &size) != ESP_OK ||
        size != sizeof(s_family)) {
        s_family = (family_hello_t){0};
    }
    size = sizeof(s_family_results);
    s_family_result_count =
        nvs_get_blob(s_nvs, KEY_FAMILY_RESULTS, s_family_results, &size) == ESP_OK
            ? size / sizeof(family_result_t)
            : 0;
    s_family_saved_s = s_family.pending_s;
    if (s_family.id) {
        ESP_LOGI(TAG, "family hello #%lu still waiting (%lu s)", (unsigned long)s_family.id,
                 (unsigned long)s_family.pending_s);
    }
}

/* 黄灯是否在呼吸期：每 15 分钟的前 5 分钟 */
static bool family_lit(void)
{
    return s_family.id != 0 && s_family.pending_s % FAMILY_CYCLE_S < FAMILY_ON_S;
}

static void family_update_light(void)
{
    if (family_lit()) {
        indicators_start_family_hello();
    } else {
        indicators_stop_family_hello();
    }
}

static void send_family_result(const family_result_t *result)
{
    send_event(LL_EVT_APP_HELLO_RESULT, LL_OK, result->id, result->result, result->elapsed_s);
}

/* 结束待确认的问候，结果排队等 APP 确认 */
static void family_finish(ll_hello_result_t result)
{
    if (s_family.id == 0) return;
    if (s_family_result_count == FAMILY_RESULTS_MAX) {
        memmove(&s_family_results[0], &s_family_results[1],
                (FAMILY_RESULTS_MAX - 1) * sizeof(family_result_t));
        s_family_result_count--;
    }
    s_family_results[s_family_result_count++] = (family_result_t){
        .id = s_family.id, .result = result, .elapsed_s = s_family.pending_s,
    };
    set_message("Family hello #%lu %s", (unsigned long)s_family.id,
                result == LL_HELLO_CONFIRMED ? "confirmed" : "timed out");
    s_family = (family_hello_t){0};
    family_save();
    family_update_light();
    s_family_inflight = 0;      /* 让结果尽快发出 */
}

/* 收到新的家人问候：替换掉还没确认的旧问候，重新开始计时 */
static void family_start(uint32_t id)
{
    s_family = (family_hello_t){.id = id};
    s_family_tick_us = esp_timer_get_time();
    family_save();
    family_update_light();
    set_message("Family says hello (#%lu)", (unsigned long)id);
}

static void family_advance(uint32_t seconds)
{
    if (s_family.id == 0) return;
    s_family.pending_s += seconds;
    if (s_family.pending_s >= FAMILY_MAX_S) {
        family_finish(LL_HELLO_TIMEOUT);
        return;
    }
    if (s_family.pending_s - s_family_saved_s >= FAMILY_SAVE_PERIOD_S) family_save();
    family_update_light();
}

/* 每秒调用：累计等待时间 */
static void family_tick(void)
{
    const int64_t now = esp_timer_get_time();
    if (s_family.id == 0) {
        s_family_tick_us = now;
        return;
    }
    const int64_t elapsed = now - s_family_tick_us;
    if (elapsed < 1000000) return;
    s_family_tick_us += elapsed / 1000000 * 1000000;
    family_advance((uint32_t)(elapsed / 1000000));
}

/* 结果和上行 HELLO 一样可靠送达：一次处理最早的一条，每 5 秒重发，每轮 3 次，之后停 30 秒 */
static void family_result_service(void)
{
    if (!ready_now() || s_family_result_count == 0) {
        if (s_family_result_count == 0) s_family_inflight = 0;
        return;
    }
    const family_result_t *oldest = &s_family_results[0];
    const int64_t now = esp_timer_get_time();
    if (s_family_inflight != oldest->id) {
        s_family_inflight = oldest->id;
        s_family_tries = 0;
        s_family_next_us = now;
    }
    if (now < s_family_next_us) return;
    if (s_family_tries < HELLO_ROUND_TRIES) {
        send_family_result(oldest);
        s_family_tries++;
        s_family_next_us = now + HELLO_RETRY_US;
    } else {
        s_family_tries = 0;
        s_family_next_us = now + HELLO_ROUND_PAUSE_US;
    }
}

static void family_ack_result(uint32_t id)
{
    for (size_t i = 0; i < s_family_result_count; ++i) {
        if (s_family_results[i].id != id) continue;
        memmove(&s_family_results[i], &s_family_results[i + 1],
                (s_family_result_count - i - 1) * sizeof(family_result_t));
        s_family_result_count--;
        family_save();
        return;
    }
}

/* ---------------- 会话 ---------------- */

static void reset_session(void)
{
    s_session_ok = false;
    s_sequence = 0;
    s_tx_count = 0;
    s_tx_next = 0;
    s_outbox_head = 0;
    s_outbox_count = 0;
    s_hello_inflight = 0;
    s_list_sent_version = -1;
    s_list_sent_enabled = -1;
    if (audio_transfer_active()) audio_transfer_stop();
    if (s_state == LL_STATE_UPLOADING) set_state(LL_STATE_CLIP_PENDING);
    stop_receiving();   /* 接收中的留言保留，重连后用 MSG_BEGIN 续传 */
}

static void handle_link_changed(void)
{
    ble_link_state_t link;
    ble_service_get_state(&link);
    indicators_set_connected(link.connected);
    indicators_set_pairing(link.pairing_remaining_s > 0);
    /* 每个新连接都先经过“未授权”阶段，所以这里也覆盖了重连时的会话复位 */
    if (!link.authorized) reset_session();
}

/* 握手成功后：状态、未确认的 HELLO、待发片段的元数据、问候结果、播放列表 */
static void send_session_snapshot(void)
{
    send_status();
    hello_record_t record;
    for (size_t i = 0; event_store_get(i, &record); ++i) {
        send_hello(&record);
    }
    send_clip_meta();
    for (size_t i = 0; i < s_family_result_count; ++i) send_family_result(&s_family_results[i]);
    if (s_family_result_count) {
        s_family_inflight = s_family_results[0].id;
        s_family_tries = 1;
        s_family_next_us = esp_timer_get_time() + HELLO_RETRY_US;
    }
    send_playlist();
    if (event_store_get(0, &record)) {
        s_hello_inflight = record.id;
        s_hello_tries = 1;
        s_hello_next_us = esp_timer_get_time() + HELLO_RETRY_US;
    }
}

/* 未确认的 HELLO 一次只处理最早的一条：每 5 秒重发，每轮 3 次，之后停 30 秒 */
static void hello_service(void)
{
    if (!ready_now()) return;
    hello_record_t oldest;
    if (!event_store_get(0, &oldest)) {
        s_hello_inflight = 0;
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (s_hello_inflight != oldest.id) {
        s_hello_inflight = oldest.id;
        s_hello_tries = 0;
        s_hello_next_us = now;
    }
    if (now < s_hello_next_us) return;
    if (s_hello_tries < HELLO_ROUND_TRIES) {
        send_hello(&oldest);
        s_hello_tries++;
        s_hello_next_us = now + HELLO_RETRY_US;
    } else {
        s_hello_tries = 0;
        s_hello_next_us = now + HELLO_ROUND_PAUSE_US;
    }
}

/* ---------------- CONTROL 命令 ---------------- */

typedef enum {
    FOLLOW_NONE,
    FOLLOW_SESSION,
    FOLLOW_STATUS,
    FOLLOW_META,
    FOLLOW_PAUSED,
    FOLLOW_COMMITTED,
    FOLLOW_RX_START,
    FOLLOW_MSG_STORED,
    FOLLOW_PLAYLIST,
} follow_up_t;

static tx_entry_t *tx_cache_find(uint16_t tx_id)
{
    for (int i = 0; i < s_tx_count; ++i) {
        if (s_tx_cache[i].tx_id == tx_id) return &s_tx_cache[i];
    }
    return NULL;
}

static void tx_cache_store(uint16_t tx_id, const uint8_t *request, const ll_event_t *response)
{
    tx_entry_t *entry = &s_tx_cache[s_tx_next];
    entry->tx_id = tx_id;
    memcpy(entry->request, request, LL_FRAME_LEN);
    entry->response = *response;
    s_tx_next = (s_tx_next + 1) % TX_CACHE_LEN;
    if (s_tx_count < TX_CACHE_LEN) s_tx_count++;
}

/* COMMAND_RESULT 不要求握手完成（SESSION_HELLO 自己的应答就在握手之前） */
static void push_result(const ll_event_t *result)
{
    ll_event_t event = *result;
    outbox_push(&event);
}

/* 上行有片段待发、正在上传或正在录音时，下行留言要等 */
static bool uplink_busy(void)
{
    return s_state != LL_STATE_IDLE || clip_store_pending(NULL);
}

static void handle_control(const uint8_t *frame)
{
    ll_control_t control;
    if (!ll_control_decode(frame, LL_FRAME_LEN, &control)) return;

    ll_event_t result = {
        .type = LL_EVT_COMMAND_RESULT,
        .status = LL_OK,
        .object_id = control.tx_id,
        .arg0 = control.opcode,
    };

    /* 版本不对或 tx_id 非法：应答但不执行、不缓存 */
    if (control.version != LL_PROTOCOL_VERSION) {
        result.status = LL_BAD_VERSION;
        push_result(&result);
        return;
    }
    if (control.tx_id == 0) {
        result.status = LL_BAD_ARGUMENT;
        push_result(&result);
        return;
    }

    /* 同一连接内重复的 tx_id：报文完全相同则重发原应答、不重复副作用 */
    const tx_entry_t *cached = tx_cache_find(control.tx_id);
    if (cached) {
        if (memcmp(cached->request, frame, LL_FRAME_LEN) == 0) {
            push_result(&cached->response);
        } else {
            result.status = LL_BAD_ARGUMENT;
            push_result(&result);
        }
        return;
    }

    ble_link_state_t link;
    ble_service_get_state(&link);
    const bool subscribed = link.event_subscribed && link.audio_subscribed;
    follow_up_t follow_up = FOLLOW_NONE;
    clip_info_t clip = {0};
    const bool has_clip = clip_store_pending(&clip);
    uint32_t follow_arg0 = 0, follow_arg1 = 0, follow_arg2 = 0;

    if (control.opcode == LL_OP_PING) {
        result.arg1 = control.arg0;     /* nonce 原样返回 */
    } else if (control.opcode == LL_OP_SESSION_HELLO) {
        if (control.arg0 != LL_PROTOCOL_VERSION) {
            result.status = LL_BAD_VERSION;
        } else if (!subscribed) {
            result.status = LL_NOT_READY;
        } else {
            s_session_ok = true;
            follow_up = FOLLOW_SESSION;
        }
    } else if (!s_session_ok || !subscribed) {
        result.status = LL_NOT_READY;
    } else {
        switch (control.opcode) {
        case LL_OP_GET_STATUS:
            follow_up = FOLLOW_STATUS;
            break;

        /* ---- 上行 ---- */
        case LL_OP_ACK_HELLO:
            if (control.object_id == 0 || control.arg0 != 0) {
                result.status = LL_BAD_ARGUMENT;
            } else if (event_store_ack(control.object_id)) {
                /* 绿灯只表示 APP 已在本地持久化这条问候 */
                indicators_notify_success();
                set_message("HELLO #%lu acked by APP", (unsigned long)control.object_id);
            }
            /* 重复确认：事件已删除，照样回 OK，不重复业务 */
            break;

        case LL_OP_LIST_CLIP:
            follow_up = FOLLOW_META;
            break;

        case LL_OP_START_UPLOAD:
            if (!has_clip || clip.id != control.object_id) {
                result.status = LL_NOT_FOUND;
            } else {
                result.status = audio_transfer_start(&clip, control.arg0, control.arg1);
                if (result.status == LL_OK) {
                    set_state(LL_STATE_UPLOADING);
                    set_message("Uploading clip #%lu", (unsigned long)clip.id);
                }
            }
            break;

        case LL_OP_AUDIO_ACK:
            result.status = audio_transfer_ack(control.object_id, control.arg0);
            break;

        case LL_OP_COMMIT_CLIP:
            switch (clip_store_commit(control.object_id, control.arg0, control.arg1)) {
            case CLIP_COMMIT_OK:
                if (has_clip && clip.id == control.object_id) {
                    /* 待发片段刚被确认交付：回收存储 */
                    audio_transfer_stop();
                    set_state(LL_STATE_IDLE);
                    recorder_request_erase();
                    indicators_notify_success();    /* 录音已交付给 APP */
                    set_message("Clip #%lu delivered to APP", (unsigned long)clip.id);
                }
                follow_up = FOLLOW_COMMITTED;
                follow_arg0 = control.arg0;
                follow_arg1 = control.arg1;
                break;
            case CLIP_COMMIT_MISMATCH:
                result.status = LL_CRC_MISMATCH;    /* 设备原件保留，APP 应从 0 重传 */
                break;
            case CLIP_COMMIT_NOT_FOUND:
                result.status = LL_NOT_FOUND;
                break;
            default:
                result.status = LL_IO_ERROR;
                break;
            }
            break;

        case LL_OP_PAUSE_UPLOAD:
            if (!has_clip || clip.id != control.object_id) {
                result.status = LL_NOT_FOUND;
            } else {
                audio_transfer_stop();
                if (s_state == LL_STATE_UPLOADING) set_state(LL_STATE_CLIP_PENDING);
                follow_up = FOLLOW_PAUSED;
                follow_arg0 = audio_transfer_acked();
            }
            break;

        /* ---- 下行 ---- */
        case LL_OP_APP_HELLO:
            if (control.object_id == 0) {
                result.status = LL_BAD_ARGUMENT;
            } else {
                family_start(control.object_id);
            }
            break;

        case LL_OP_ACK_HELLO_RESULT:
            if (control.object_id == 0) {
                result.status = LL_BAD_ARGUMENT;
            } else {
                family_ack_result(control.object_id);   /* 重复确认照样回 OK */
            }
            break;

        case LL_OP_MSG_BEGIN: {
            if (control.arg2 < 1 || control.arg2 > LL_MAX_WINDOW) {
                result.status = LL_BAD_ARGUMENT;
                break;
            }
            if (uplink_busy()) {
                result.status = LL_BUSY;    /* 上行优先 */
                break;
            }
            if (rx_transfer_active() && rx_transfer_msg_id() != control.object_id) {
                stop_receiving();
            }
            const inbox_begin_result_t begin =
                inbox_store_begin(control.object_id, control.arg0, control.arg1);
            result.status = begin.status;
            if (begin.status != LL_OK) break;
            if (begin.already_stored) {
                follow_up = FOLLOW_MSG_STORED;
            } else {
                follow_up = FOLLOW_RX_START;
                follow_arg2 = begin.resume_offset;
            }
            follow_arg0 = control.arg0;
            follow_arg1 = control.arg1;
            break;
        }

        case LL_OP_MSG_COMMIT:
            result.status = inbox_store_commit(control.object_id, control.arg0, control.arg1);
            if (rx_transfer_active() && rx_transfer_msg_id() == control.object_id &&
                result.status != LL_BAD_OFFSET) {
                stop_receiving();   /* 已提交，或 CRC 错误后留言已删除 */
            }
            if (result.status == LL_OK) {
                follow_up = FOLLOW_MSG_STORED;
                follow_arg0 = control.arg0;
                follow_arg1 = control.arg1;
                set_message("Message #%lu stored", (unsigned long)control.object_id);
            }
            break;

        case LL_OP_MSG_ABORT:
            if (rx_transfer_active() && rx_transfer_msg_id() == control.object_id) {
                stop_receiving();
            }
            result.status = inbox_store_abort(control.object_id);
            break;

        case LL_OP_MSG_LIST:
            follow_up = FOLLOW_PLAYLIST;
            break;

        case LL_OP_MSG_MOVE:
            /* 播放中也允许调序，当前播放不受影响（播放器按 msg_id 读数据）。
             * 别的留言移到 0 时正在播放的那条顺延到 1：播完按 ID 删除后被移的成为第 1 条；
             * 中途被停止则留在位置 1，下次短按同样先播被移的那条 */
            result.status = inbox_store_move(control.object_id, control.arg0, control.arg1);
            if (result.status == LL_OK) {
                set_message("Message #%lu moved to %lu", (unsigned long)control.object_id,
                            (unsigned long)control.arg0 + 1);
            }
            /* 版本号对不上：把最新列表推给 APP，让它重新调整 */
            if (result.status == LL_STALE_LIST) follow_up = FOLLOW_PLAYLIST;
            break;

        case LL_OP_MSG_DELETE: {
            if (rx_transfer_active() && rx_transfer_msg_id() == control.object_id) {
                stop_receiving();
            }
            /* 正在播放的留言被删除：先停止播放 */
            if (s_play_token != 0 && (control.object_id == 0 || control.object_id == s_play_msg)) {
                stop_playback_with_reason(LL_PLAY_END_DELETED);
            }
            uint32_t deleted = 0;
            result.status = inbox_store_delete(control.object_id, &deleted);
            break;
        }

        case LL_OP_SET_PLAY_MODE:
            if (control.arg0 > 1) {
                result.status = LL_BAD_ARGUMENT;
            } else {
                s_play_enabled = control.arg0 == 1;
                save_play_enabled();
                follow_up = FOLLOW_PLAYLIST;
                set_message("Short-press play %s", s_play_enabled ? "ON" : "OFF");
            }
            break;

        /* ---- 诊断 ---- */
        case LL_OP_RGB_TEST:
            /* RGB 灯彩虹色循环，用于测试灯珠和颜色顺序；不影响业务状态，不保存 */
            if (control.object_id != 0 || control.arg0 > 1 || control.arg2 != 0 ||
                (control.arg1 != 0 && (control.arg1 < INDICATORS_RAINBOW_MIN_MS ||
                                       control.arg1 > INDICATORS_RAINBOW_MAX_MS))) {
                result.status = LL_BAD_ARGUMENT;
            } else {
                indicators_set_rainbow(control.arg0 == 1, control.arg1);
                set_message("RGB test %s", control.arg0 ? "rainbow ON" : "OFF");
            }
            break;

        default:
            result.status = LL_UNSUPPORTED;
            break;
        }
    }

    /* 高频的确认和状态查询不打印，其余命令记一条调试日志 */
    if (control.opcode != LL_OP_AUDIO_ACK && control.opcode != LL_OP_GET_STATUS) {
        ESP_LOGI(TAG, "cmd 0x%02x tx=%u obj=%lu arg0=%lu -> status %d", control.opcode,
                 control.tx_id, (unsigned long)control.object_id,
                 (unsigned long)control.arg0, result.status);
    }
    tx_cache_store(control.tx_id, frame, &result);
    push_result(&result);

    switch (follow_up) {
    case FOLLOW_SESSION:
        set_message("APP session ready");
        send_session_snapshot();
        break;
    case FOLLOW_STATUS:
        send_status();
        break;
    case FOLLOW_META:
        send_clip_meta();
        break;
    case FOLLOW_PAUSED:
        send_event(LL_EVT_UPLOAD_PAUSED, LL_OK, control.object_id, follow_arg0, 0);
        break;
    case FOLLOW_COMMITTED:
        send_event(LL_EVT_CLIP_COMMITTED, LL_OK, control.object_id, follow_arg0,
                   follow_arg1);
        break;
    case FOLLOW_RX_START:
        start_receiving(control.object_id, follow_arg0, follow_arg2, control.arg2);
        break;
    case FOLLOW_MSG_STORED:
        send_event(LL_EVT_MSG_STORED, LL_OK, control.object_id, follow_arg0, follow_arg1);
        break;
    case FOLLOW_PLAYLIST:
        send_playlist();
        break;
    default:
        break;
    }
}

/* ---------------- 按键 ---------------- */

static void handle_hello_press(void)
{
    battery_status_t battery;
    battery_get(&battery);
    hello_record_t record;
    esp_err_t ret = event_store_add(uptime_ms(), battery.mv, &record);
    if (ret != ESP_OK) {
        /* 队列满或 ID 用尽：拒绝新事件，不覆盖旧事件 */
        refuse(ret == ESP_ERR_NO_MEM || ret == ESP_ERR_INVALID_SIZE ? LL_NO_SPACE
                                                                     : LL_IO_ERROR,
               0, LL_MODULE_EVENT_STORE, "HELLO refused");
        return;
    }
    set_message("HELLO #%lu saved", (unsigned long)record.id);
    /* 已连接时由 hello_service() 在下一个节拍发出，未连接则留到重连后补发 */
}

/* 按键2按下：先停止播放，避免长按录音时录进喇叭声；结束原因等短按/长按判定后再发 */
static void handle_voice_down(void)
{
    s_voice_interrupted = stop_playback(&s_voice_interrupted_msg, &s_voice_interrupted_ms);
}

/* 按键2按下时被停止的播放：按判定结果补发结束事件 */
static bool finish_interrupted(ll_play_end_t reason)
{
    if (!s_voice_interrupted) return false;
    s_voice_interrupted = false;
    send_event(LL_EVT_PLAYBACK_FINISHED, LL_OK, s_voice_interrupted_msg,
               s_voice_interrupted_ms, reason);
    return true;
}

/* 按键2短按（开发规范 5.4）：播放中则停止（留言保留）；否则播放列表第 1 条 */
static void handle_voice_short(void)
{
    if (finish_interrupted(LL_PLAY_END_STOPPED)) {
        set_message("Playback stopped, message kept");
        return;
    }
    if (s_state == LL_STATE_RECORDING || s_state == LL_STATE_FINALIZING) return;
    if (!s_play_enabled) {
        if (s_audio_ok) player_ding();      /* 短按播放关闭：只响一声 */
        set_message("Short-press play is OFF");
        return;
    }
    if (!s_audio_ok) {
        refuse(LL_IO_ERROR, 0, LL_MODULE_PLAYER, "Play refused");
        return;
    }
    if (battery_critical()) {
        refuse(LL_LOW_BATTERY, 0, LL_MODULE_PLAYER, "Play refused");
        return;
    }
    inbox_msg_t message;
    if (inbox_store_head(&message)) {
        start_playback(&message);
    } else {
        player_ding();      /* 列表为空：只响“叮”一声，不亮灯 */
        set_message("No message to play");
    }
}

/* 按键2长按：开始录音 */
static void handle_voice_long(void)
{
    finish_interrupted(LL_PLAY_END_RECORDING);

    battery_status_t battery;
    battery_get(&battery);
    ll_status_t status = LL_OK;
    uint32_t clip_id = 0;
    if (!s_audio_ok) {
        status = LL_IO_ERROR;       /* 麦克风初始化失败 */
    } else if (s_state != LL_STATE_IDLE) {
        status = LL_BUSY;           /* 有待发片段、正在上传或正在录音：不覆盖旧片段 */
    } else if (battery.level == BATTERY_CRITICAL) {
        status = LL_LOW_BATTERY;
    } else if (!clip_store_ready()) {
        status = LL_BUSY;           /* 上一个片段的存储还在回收 */
    } else if (clip_store_alloc_id(&clip_id) != ESP_OK) {
        status = LL_NO_SPACE;
    } else if (recorder_start(clip_id) != ESP_OK) {
        status = LL_IO_ERROR;
    }
    if (status != LL_OK) {
        refuse(status, clip_id, LL_MODULE_CONTROLLER, "REC refused");
        return;
    }
    /* 录音期间不收下行数据：告诉 APP 停止发送，录音和上传完成后再续传 */
    if (rx_transfer_active()) {
        const uint32_t msg = rx_transfer_msg_id();
        stop_receiving();
        send_event(LL_EVT_ERROR, LL_BUSY, msg, LL_MODULE_RX_TRANSFER, 0);
    }
    s_record_clip = clip_id;
    s_record_started = false;
    set_state(LL_STATE_RECORDING);
}

static void handle_voice_release(int64_t time_us)
{
    if (s_state != LL_STATE_RECORDING) return;
    /* 立即停止接受新样本并熄灭录音灯；写尾部和索引由录音任务完成 */
    recorder_stop(time_us);
    indicators_set_recording(false);
    set_state(LL_STATE_FINALIZING);
}

static void do_factory_reset(void);

static void handle_button(button_event_t event, int64_t time_us)
{
    static const char *const names[] = {
        [BUTTON_EVT_HELLO_PRESS] = "HELLO key pressed",
        [BUTTON_EVT_VOICE_DOWN] = "VOICE key down",
        [BUTTON_EVT_VOICE_SHORT] = "VOICE short press",
        [BUTTON_EVT_VOICE_LONG] = "VOICE long press",
        [BUTTON_EVT_VOICE_RELEASE] = "VOICE key released",
        [BUTTON_EVT_FACTORY_RESET] = "Both keys held 8s",
    };
    ESP_LOGI(TAG, "%s", names[event]);

    /* 未绑定（配对广播态）时没有主人，问候和录音都没人收：按键只用于唤醒和恢复出厂 */
    ble_link_state_t link;
    ble_service_get_state(&link);
    if (!link.has_owner && event != BUTTON_EVT_FACTORY_RESET) {
        set_message("Not paired: open the app to pair");
        return;
    }

    switch (event) {
    case BUTTON_EVT_HELLO_PRESS:
        /* 黄灯呼吸时按 HELLO 键是“确认收到家人问候”，不再发 HELLO；
         * 暂停期灯是灭的，老人看不到提示，此时按键照常发 HELLO */
        if (family_lit()) {
            family_finish(LL_HELLO_CONFIRMED);
        } else {
            handle_hello_press();
        }
        break;
    case BUTTON_EVT_VOICE_DOWN:
        handle_voice_down();
        break;
    case BUTTON_EVT_VOICE_SHORT:
        handle_voice_short();
        break;
    case BUTTON_EVT_VOICE_LONG:
        handle_voice_long();
        break;
    case BUTTON_EVT_VOICE_RELEASE:
        handle_voice_release(time_us);
        break;
    case BUTTON_EVT_FACTORY_RESET:
        do_factory_reset();
        break;
    }
}

/* ---------------- 录音模块的事件 ---------------- */

static void handle_recorder(const recorder_event_t *event)
{
    switch (event->type) {
    case RECORDER_EVT_STARTED:
        /* 采集真正可用时才亮红灯；如果此时按键已经松开就不亮 */
        if (s_state == LL_STATE_RECORDING && event->clip_id == s_record_clip) {
            indicators_set_recording(true);
            s_record_started = true;
            send_event(LL_EVT_RECORD_STARTED, LL_OK, event->clip_id, LL_AUDIO_SAMPLE_RATE,
                       LL_AUDIO_MAX_MS);
            set_message("Recording clip #%lu", (unsigned long)event->clip_id);
        }
        break;

    case RECORDER_EVT_FINISHED:
        indicators_set_recording(false);
        if (s_record_started) {
            send_event(LL_EVT_RECORD_STOPPED, LL_OK, event->clip_id, event->duration_ms,
                       event->reason);
        }
        s_record_started = false;
        if (event->status == LL_OK) {
            set_state(LL_STATE_CLIP_PENDING);
            set_message("Clip #%lu saved %lu.%lus", (unsigned long)event->clip_id,
                        (unsigned long)(event->duration_ms / 1000),
                        (unsigned long)(event->duration_ms % 1000 / 100));
            send_clip_meta();
        } else {
            /* 太短或出错：片段已作废，不上传 */
            set_state(LL_STATE_IDLE);
            refuse(event->status, event->clip_id, LL_MODULE_RECORDER, "Clip dropped");
        }
        break;

    case RECORDER_EVT_SLOT_READY:
        break;
    }
}

/* ---------------- 上传 ---------------- */

static void upload_service(void)
{
    if (s_outbox_count > 0) return;     /* 控制类事件优先于音频数据 */
    switch (audio_transfer_poll()) {
    case AUDIO_TRANSFER_TIMEOUT: {
        clip_info_t clip = {0};
        clip_store_pending(&clip);
        set_state(LL_STATE_CLIP_PENDING);
        send_event(LL_EVT_UPLOAD_PAUSED, LL_OK, clip.id, audio_transfer_acked(), 0);
        refuse(LL_TIMEOUT, clip.id, LL_MODULE_TRANSFER, "Upload paused");
        break;
    }
    case AUDIO_TRANSFER_IO_ERROR: {
        clip_info_t clip = {0};
        clip_store_pending(&clip);
        set_state(LL_STATE_CLIP_PENDING);
        refuse(LL_IO_ERROR, clip.id, LL_MODULE_TRANSFER, "Upload failed");
        break;
    }
    default:
        break;
    }
}

/* ---------------- 调试 ---------------- */

/* 1 kHz 提示音：响 200 ms、停 100 ms，循环 */
static int16_t tone_sample(uint32_t index)
{
    static const int16_t sine16[16] = {
        0, 2296, 4243, 5543, 6000, 5543, 4243, 2296,
        0, -2296, -4243, -5543, -6000, -5543, -4243, -2296,
    };
    const uint32_t ms = index / (LL_AUDIO_SAMPLE_RATE / 1000);
    if (ms % 300 >= 200) return 0;
    return sine16[index % 16];
}

static void debug_add_tone(uint32_t duration_ms)
{
    if (duration_ms < LL_AUDIO_MIN_MS) duration_ms = LL_AUDIO_MIN_MS;
    if (duration_ms > LL_AUDIO_MAX_MS) duration_ms = LL_AUDIO_MAX_MS;
    const uint32_t size = duration_ms * (LL_AUDIO_BYTES_PER_SEC / 1000);
    static int16_t chunk[256];

    uint32_t crc = 0;
    for (uint32_t offset = 0; offset < size; offset += sizeof(chunk)) {
        const uint32_t len = size - offset < sizeof(chunk) ? size - offset : sizeof(chunk);
        for (uint32_t i = 0; i < len / 2; ++i) chunk[i] = tone_sample(offset / 2 + i);
        crc = ll_crc32(crc, chunk, len);
    }

    const uint32_t id = inbox_store_max_id() + 1;
    const inbox_begin_result_t begin = inbox_store_begin(id, size, crc);
    if (begin.status != LL_OK) {
        set_message("Tone refused: status %d", begin.status);
        return;
    }
    esp_err_t ret = ESP_OK;
    for (uint32_t offset = 0; offset < size && ret == ESP_OK; offset += sizeof(chunk)) {
        const uint32_t len = size - offset < sizeof(chunk) ? size - offset : sizeof(chunk);
        for (uint32_t i = 0; i < len / 2; ++i) chunk[i] = tone_sample(offset / 2 + i);
        ret = inbox_store_write(id, offset, chunk, len);
    }
    if (ret == ESP_OK) ret = inbox_store_set_received(id, size);
    const ll_status_t status = ret == ESP_OK ? inbox_store_commit(id, size, crc) : LL_IO_ERROR;
    if (status != LL_OK) {
        inbox_store_abort(id);
        set_message("Tone failed: status %d", status);
        return;
    }
    set_message("Test message #%lu added (%lu ms)", (unsigned long)id,
                (unsigned long)duration_ms);
}

static void debug_list_inbox(void)
{
    static const char *const states[] = {"receiving", "queued", "playing"};
    inbox_msg_t messages[INBOX_MAX_MSGS];
    const size_t count = inbox_store_list(messages, INBOX_MAX_MSGS);
    ESP_LOGI(TAG, "playlist v%lu: %u messages, play %s", (unsigned long)inbox_store_version(),
             (unsigned)count, s_play_enabled ? "ON" : "OFF");
    for (size_t i = 0; i < count; ++i) {
        const bool playing = s_play_token != 0 && messages[i].id == s_play_msg;
        ESP_LOGI(TAG, "  %u. #%lu %lu bytes %s (%lu received)", (unsigned)i + 1,
                 (unsigned long)messages[i].id,
                 (unsigned long)messages[i].size,
                 states[playing ? LL_MSG_PLAYING : messages[i].state],
                 (unsigned long)messages[i].received);
    }
}

/* ---------------- 其他 ---------------- */

/* 恢复出厂前告诉已连接的 APP（规范 7.2）：丢掉其余待发事件，只发 FACTORY_RESET，
 * 等它真正发出后再删除绑定、断开。未连接时 APP 在下次扫描时从广播里的“未绑定”标志得知 */
static void notify_factory_reset(void)
{
    ble_link_state_t link;
    ble_service_get_state(&link);
    if (!link.authorized || !link.event_subscribed) return;
    s_outbox_head = 0;
    s_outbox_count = 0;
    ll_event_t event = {.type = LL_EVT_FACTORY_RESET, .status = LL_OK};
    outbox_push(&event);
    for (int i = 0; i < 50 && s_outbox_count > 0; ++i) {
        outbox_pump();
        if (s_outbox_count > 0) vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_outbox_count == 0) {
        vTaskDelay(pdMS_TO_TICKS(300));     /* 留几个连接间隔让通知发到空中再断开 */
        ESP_LOGI(TAG, "factory reset reported to APP");
    } else {
        ESP_LOGW(TAG, "factory reset event not sent");
    }
}

static void do_factory_reset(void)
{
    /* 录音中也执行：正在录的片段直接作废，不上传 */
    if (s_state == LL_STATE_RECORDING || s_state == LL_STATE_FINALIZING) {
        if (!recorder_cancel(2000)) ESP_LOGW(TAG, "recorder did not stop in time");
        indicators_set_recording(false);
        s_record_started = false;
        ESP_LOGI(TAG, "clip #%lu being recorded discarded", (unsigned long)s_record_clip);
    }
    stop_playback_with_reason(LL_PLAY_END_DELETED);
    s_voice_interrupted = false;
    stop_receiving();
    audio_transfer_stop();
    event_store_clear();
    clip_store_reset();
    inbox_store_reset();
    recorder_request_erase();
    s_play_enabled = true;
    save_play_enabled();
    s_family = (family_hello_t){0};
    s_family_result_count = 0;
    indicators_set_rainbow(false, 0);
    family_save();
    family_update_light();
    notify_factory_reset();     /* 数据已清空，趁连接还在告诉 APP */
    ble_service_unbind();
    reset_session();
    set_state(LL_STATE_IDLE);
    set_message("Factory reset done");
    /* 恢复出厂后回到未绑定睡眠态，等按键唤醒后重新配对（规范 7.2） */
    indicators_notify_fault();
    vTaskDelay(pdMS_TO_TICKS(700));     /* 让红色闪烁和日志可见 */
#if BOARD_DEEP_SLEEP_ENABLED
    board_enter_deep_sleep("FACTORY RESET");
#else
    /* 屏蔽了睡眠：重启，重启后未绑定，直接开放配对 */
    ESP_LOGW(TAG, "deep sleep disabled: restarting instead of sleeping");
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
#endif
}

/* 未绑定且配对窗口已结束：回到未绑定睡眠态 */
static void pairing_timeout_service(void)
{
    ble_link_state_t link;
    ble_service_get_state(&link);
    if (link.has_owner || link.pairing_remaining_s > 0) return;
#if BOARD_DEEP_SLEEP_ENABLED
    ESP_LOGI(TAG, "pairing window over without a bond, going to sleep");
    board_enter_deep_sleep("NOT PAIRED");
#else
    /* 屏蔽了睡眠：配对窗口到期就重开，一直等配对 */
    ESP_LOGI(TAG, "pairing window over, reopened (deep sleep disabled)");
    ble_service_open_pairing_window(BOARD_PAIRING_WINDOW_S);
#endif
}

static void update_snapshot(void)
{
    app_snapshot_t snapshot = {0};
    snapshot.state = s_state;
    ble_service_get_state(&snapshot.link);
    snapshot.ready = is_ready(&snapshot.link);
    battery_get(&snapshot.battery);
    snapshot.hello_pending = (uint32_t)event_store_count();
    snapshot.has_clip = clip_store_pending(&snapshot.clip);
    snapshot.upload_acked = audio_transfer_acked();
    snapshot.record_ms = recorder_elapsed_ms();
    snapshot.play_enabled = s_play_enabled;
    inbox_msg_t messages[INBOX_MAX_MSGS];
    snapshot.inbox_count = (uint8_t)inbox_store_list(messages, INBOX_MAX_MSGS);
    snapshot.inbox_unplayed = inbox_store_queued_count();
    snapshot.playing_msg = s_play_token ? s_play_msg : 0;
    if (rx_transfer_active()) {
        snapshot.rx_msg = rx_transfer_msg_id();
        snapshot.rx_received = rx_transfer_received();
        snapshot.rx_size = rx_transfer_size();
    }
    snapshot.family_hello = s_family.id != 0;
    snapshot.family_hello_lit = family_lit();
    snapshot.family_hello_s = s_family.pending_s;
    memcpy(snapshot.message, s_message, sizeof(snapshot.message));

    xSemaphoreTake(s_snapshot_lock, portMAX_DELAY);
    s_snapshot = snapshot;
    xSemaphoreGive(s_snapshot_lock);
}

static void controller_task(void *arg)
{
    TickType_t last_second = xTaskGetTickCount();
    TickType_t last_snapshot = last_second;
    handle_link_changed();
    update_snapshot();

    for (;;) {
        app_event_t event;
        if (xQueueReceive(s_queue, &event, pdMS_TO_TICKS(TICK_MS)) == pdTRUE) {
            switch (event.type) {
            case APP_EVT_BUTTON:
                handle_button(event.button.event, event.button.time_us);
                break;
            case APP_EVT_LINK:
                handle_link_changed();
                break;
            case APP_EVT_CONTROL:
                handle_control(event.frame);
                break;
            case APP_EVT_RECORDER:
                handle_recorder(&event.recorder);
                break;
            case APP_EVT_PLAYER:
                handle_player_finished(&event.player);
                break;
            case APP_EVT_FACTORY_RESET:
                do_factory_reset();
                break;
            case APP_EVT_DEBUG_TONE:
                debug_add_tone(event.value);
                break;
            case APP_EVT_DEBUG_INBOX:
                debug_list_inbox();
                break;
            case APP_EVT_DEBUG_FAMILY:
                family_advance(event.value);
                set_message("Family hello timer +%lus", (unsigned long)event.value);
                break;
            case APP_EVT_RX_WAKE:
                break;      /* 下面的 rx_service() 会处理数据包 */
            }
        }

        rx_service();
        hello_service();
        family_result_service();
        playlist_service();
        outbox_pump();
        upload_service();

        const TickType_t now = xTaskGetTickCount();
        if (now - last_second >= pdMS_TO_TICKS(1000)) {
            last_second = now;
            ble_service_tick();
            pairing_timeout_service();
            family_tick();
            handle_link_changed();
        }
        if (now - last_snapshot >= pdMS_TO_TICKS(100)) {
            last_snapshot = now;
            update_snapshot();
        }
    }
}

/* ---------------- 其他任务投递事件的入口 ---------------- */

static void on_button(button_event_t event, int64_t time_us)
{
    const app_event_t app_event = {
        .type = APP_EVT_BUTTON,
        .button = {.event = event, .time_us = time_us},
    };
    if (xQueueSend(s_queue, &app_event, pdMS_TO_TICKS(50)) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, button event lost");
    }
}

static void on_link_changed(void)
{
    const app_event_t event = {.type = APP_EVT_LINK};
    xQueueSend(s_queue, &event, 0);     /* 丢了也没关系，控制器每秒会重新查询一次 */
}

static bool on_control(const uint8_t *frame)
{
    app_event_t event = {.type = APP_EVT_CONTROL};
    memcpy(event.frame, frame, LL_FRAME_LEN);
    return xQueueSend(s_queue, &event, 0) == pdTRUE;    /* 不在 BLE 回调里等待 */
}

static bool on_rx_audio(const uint8_t *data, size_t len)
{
    if (!rx_transfer_push(data, len)) return false;
    /* 队列里已经有事件时控制器马上会醒，不必再投递，避免占满事件队列 */
    if (uxQueueMessagesWaiting(s_queue) == 0) {
        const app_event_t event = {.type = APP_EVT_RX_WAKE};
        xQueueSend(s_queue, &event, 0);
    }
    return true;
}

static void on_recorder(const recorder_event_t *recorder_event)
{
    app_event_t event = {.type = APP_EVT_RECORDER};
    event.recorder = *recorder_event;
    if (xQueueSend(s_queue, &event, pdMS_TO_TICKS(200)) != pdTRUE) {
        ESP_LOGE(TAG, "queue full, recorder event lost");
    }
}

static void on_player(const player_finished_t *finished)
{
    app_event_t event = {.type = APP_EVT_PLAYER};
    event.player = *finished;
    if (xQueueSend(s_queue, &event, pdMS_TO_TICKS(200)) != pdTRUE) {
        ESP_LOGE(TAG, "queue full, player event lost");
    }
}

esp_err_t app_controller_start(void)
{
    s_queue = xQueueCreate(EVENT_QUEUE_LEN, sizeof(app_event_t));
    s_snapshot_lock = xSemaphoreCreateMutex();
    if (!s_queue || !s_snapshot_lock) return ESP_ERR_NO_MEM;

    if (!ll_protocol_selftest()) {
        ESP_LOGE(TAG, "protocol self-test FAILED");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "protocol v%d self-test passed", LL_PROTOCOL_VERSION);

    /* 绑定生命周期（规范 7.2）：未绑定时，只有按键唤醒才开放配对，
     * 上电、复位等其他启动方式直接回到睡眠 */
    const bool bound = ble_service_is_bound();
    if (!bound && !board_woken_by_button()) {
#if BOARD_DEEP_SLEEP_ENABLED
        ESP_LOGI(TAG, "not paired, sleeping until a key is pressed");
        board_enter_deep_sleep("NOT PAIRED");
#else
        ESP_LOGW(TAG, "not paired; deep sleep disabled, opening pairing now");
#endif
    }

    esp_err_t ret = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &s_nvs);
    if (ret != ESP_OK) return ret;
    uint8_t play = 1;
    if (nvs_get_u8(s_nvs, KEY_PLAY_ENABLED, &play) == ESP_OK) s_play_enabled = play != 0;
    family_load();
    s_family_tick_us = esp_timer_get_time();

    ret = event_store_init();
    if (ret == ESP_OK) ret = clip_store_init();
    if (ret == ESP_OK) ret = inbox_store_init();
    if (ret == ESP_OK) ret = rx_transfer_init();
    if (ret == ESP_OK) ret = indicators_init();
    if (ret != ESP_OK) return ret;
    family_update_light();      /* 重启前还没确认的家人问候继续提示 */

    /* 电池采样失败不影响其余功能，电量按“未知”上报 */
    if (battery_init() != ESP_OK) ESP_LOGW(TAG, "battery monitor unavailable");

    /* 麦克风和喇叭不可用时仍可打招呼和收留言，录音和播放请求会被拒绝 */
    ret = audio_hw_init();
    if (ret == ESP_OK) ret = recorder_init(on_recorder);
    if (ret == ESP_OK) ret = player_init(on_player);
    s_audio_ok = (ret == ESP_OK);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "audio unavailable: %s", esp_err_to_name(ret));
        indicators_notify_fault();
    }

    const ble_service_callbacks_t callbacks = {
        .on_link_changed = on_link_changed,
        .on_control = on_control,
        .on_rx_audio = on_rx_audio,
    };
    ret = ble_service_init(&callbacks, APP_FW_VERSION, inbox_store_capacity());
    if (ret != ESP_OK) return ret;
    if (!bound) {
        /* 按键唤醒：开放配对广播，单次 2 分钟 */
        ble_service_open_pairing_window(BOARD_PAIRING_WINDOW_S);
        set_message("Pairing open for %ds", BOARD_PAIRING_WINDOW_S);
    }

    /* 上电时留下的接收中留言保留，等 APP 重连后续传 */
    set_state(clip_store_pending(NULL) ? LL_STATE_CLIP_PENDING : LL_STATE_IDLE);
    if (bound) set_message("%s ready", ble_service_device_name());

    if (xTaskCreate(controller_task, "app_ctrl", 6144, NULL, 8, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return buttons_init(on_button);
}

void app_controller_get_snapshot(app_snapshot_t *out)
{
    xSemaphoreTake(s_snapshot_lock, portMAX_DELAY);
    *out = s_snapshot;
    xSemaphoreGive(s_snapshot_lock);
}

void app_controller_factory_reset(void)
{
    const app_event_t event = {.type = APP_EVT_FACTORY_RESET};
    xQueueSend(s_queue, &event, pdMS_TO_TICKS(100));
}

void app_controller_debug_add_tone(uint32_t duration_ms)
{
    const app_event_t event = {.type = APP_EVT_DEBUG_TONE, .value = duration_ms};
    xQueueSend(s_queue, &event, pdMS_TO_TICKS(100));
}

void app_controller_debug_advance_family_hello(uint32_t seconds)
{
    const app_event_t event = {.type = APP_EVT_DEBUG_FAMILY, .value = seconds};
    xQueueSend(s_queue, &event, pdMS_TO_TICKS(100));
}

void app_controller_debug_list_inbox(void)
{
    const app_event_t event = {.type = APP_EVT_DEBUG_INBOX};
    xQueueSend(s_queue, &event, pdMS_TO_TICKS(100));
}
