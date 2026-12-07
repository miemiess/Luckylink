/*
 * APP 会话：EVENT 发件箱、tx_id 幂等缓存、握手后的状态快照、HELLO 可靠重发、播放列表推送。
 */
#include <string.h>
#include "app_priv.h"
#include "esp_log.h"

#define OUTBOX_LEN              48      /* 待发 EVENT 帧：握手时最多 结果+状态+32 条问候+元数据+模式 */
/* 最近处理过的 tx_id，用于重复请求的幂等应答。APP 的 tx_id 到 65535 后回绕到 1，
 * 同一个值要再过 65535 条命令才重现，早已被挤出这 32 条缓存，不会误判为重复请求 */
#define TX_CACHE_LEN            32

#define RETRY_INTERVAL_US       (5 * 1000 * 1000)
#define RETRY_ROUND_TRIES       3
#define RETRY_ROUND_PAUSE_US    (30 * 1000 * 1000)

typedef struct {
    uint16_t tx_id;
    uint8_t request[LL_FRAME_LEN];
    ll_event_t response;
} tx_entry_t;

static const char *TAG = "app";

static bool s_session_ok;
static uint32_t s_sequence;

static tx_entry_t s_tx_cache[TX_CACHE_LEN];
static int s_tx_count;
static int s_tx_next;

static uint8_t s_outbox[OUTBOX_LEN][LL_FRAME_LEN];
static int s_outbox_head;
static int s_outbox_count;

static app_retry_t s_hello_retry;

/* 最近一次推送给 APP 的播放列表版本和开关，-1 表示本次会话还没推送过 */
static int64_t s_list_sent_version = -1;
static int s_list_sent_enabled = -1;

/* ---------------- 就绪判断 ---------------- */

bool app_link_ready(const ble_link_state_t *link)
{
    return link->authorized && link->event_subscribed && link->audio_subscribed && s_session_ok;
}

bool app_ready(void)
{
    ble_link_state_t link;
    ble_service_get_state(&link);
    return app_link_ready(&link);
}

void app_session_open(void)
{
    s_session_ok = true;
}

void app_session_reset(void)
{
    s_session_ok = false;
    s_sequence = 0;
    s_tx_count = 0;
    s_tx_next = 0;
    s_outbox_head = 0;
    s_outbox_count = 0;
    s_hello_retry.inflight = 0;
    s_list_sent_version = -1;
    s_list_sent_enabled = -1;
}

/* ---------------- 发件箱 ---------------- */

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

void app_outbox_pump(void)
{
    while (s_outbox_count > 0) {
        if (!ble_service_notify_event(s_outbox[s_outbox_head], LL_FRAME_LEN)) break;
        s_outbox_head = (s_outbox_head + 1) % OUTBOX_LEN;
        s_outbox_count--;
    }
}

bool app_outbox_empty(void)
{
    return s_outbox_count == 0;
}

void app_send_raw(const ll_event_t *event)
{
    ll_event_t copy = *event;
    outbox_push(&copy);
}

void app_send_event(ll_event_type_t type, ll_status_t status, uint32_t object_id, uint32_t arg0,
                    uint32_t arg1)
{
    if (!app_ready()) return;
    ll_event_t event = {
        .type = type, .status = status, .object_id = object_id, .arg0 = arg0, .arg1 = arg1,
    };
    outbox_push(&event);
}

/* ---------------- 常用事件 ---------------- */

void app_send_status(void)
{
    battery_status_t battery;
    battery_get(&battery);
    clip_info_t clip = {0};
    const bool has_clip = clip_store_pending(&clip);
    const ll_status_fields_t fields = {
        .state = g_app.state,
        .percent = battery.percent,
        .battery_level = (uint8_t)battery.level,
        .has_clip = has_clip,
        .has_unacked_hello = event_store_count() > 0,
        .receiving = rx_transfer_active(),
        .play_enabled = g_app.play_enabled,
        .playing = g_app.play_token != 0,
        .family_hello = g_app.family.id != 0,
        .queued = inbox_store_queued_count(),
    };
    app_send_event(LL_EVT_STATUS, LL_OK, has_clip ? clip.id : 0, battery.mv,
                   ll_status_bits(&fields));
}

static void send_hello(const hello_record_t *record)
{
    app_send_event(LL_EVT_HELLO, LL_OK, record->id, record->uptime_ms, record->battery_mv);
}

void app_send_clip_meta(void)
{
    clip_info_t clip;
    if (clip_store_pending(&clip)) {
        app_send_event(LL_EVT_CLIP_META, LL_OK, clip.id, clip.size, clip.crc32);
    }
}

/* 推送完整的播放列表：按播放顺序每条一个 INBOX_ITEM，最后 PLAYLIST 作为结束标记 */
void app_send_playlist(void)
{
    if (!app_ready()) return;
    inbox_msg_t messages[INBOX_MAX_MSGS];
    const size_t count = inbox_store_list(messages, INBOX_MAX_MSGS);
    uint8_t queued = 0;
    for (size_t i = 0; i < count; ++i) {
        ll_msg_state_t state = messages[i].state;
        if (state == LL_MSG_QUEUED) {
            queued++;
            if (g_app.play_token != 0 && messages[i].id == g_app.play_msg) state = LL_MSG_PLAYING;
        }
        app_send_event(LL_EVT_INBOX_ITEM, LL_OK, messages[i].id, messages[i].size,
                       (uint32_t)state | ((uint32_t)messages[i].position << 8));
    }
    const uint32_t version = inbox_store_version();
    app_send_event(LL_EVT_PLAYLIST, LL_OK, version, g_app.play_enabled, queued);
    s_list_sent_version = version;
    s_list_sent_enabled = g_app.play_enabled;
}

/* 拒绝一次操作：红色短闪并把原因告诉 APP */
void app_refuse(ll_status_t status, uint32_t object_id, ll_module_t module, const char *what)
{
    static const char *const names[] = {
        [LL_BAD_ARGUMENT] = "BAD_ARGUMENT", [LL_BUSY] = "BUSY", [LL_NO_SPACE] = "NO_SPACE",
        [LL_CRC_MISMATCH] = "CRC_MISMATCH", [LL_IO_ERROR] = "IO_ERROR",
        [LL_TOO_SHORT] = "TOO_SHORT", [LL_LOW_BATTERY] = "LOW_BATTERY",
        [LL_NOT_READY] = "NOT_READY", [LL_TIMEOUT] = "TIMEOUT",
    };
    const char *name =
        (status < BSP_ARRAY_SIZE(names) && names[status]) ? names[status] : "ERROR";
    indicators_notify_fault();
    app_send_event(LL_EVT_ERROR, status, object_id, module, 0);
    app_set_message("%s: %s", what, name);
}

/* ---------------- tx_id 幂等缓存 ---------------- */

const ll_event_t *app_tx_lookup(uint16_t tx_id, const uint8_t *request, bool *same_request)
{
    for (int i = 0; i < s_tx_count; ++i) {
        if (s_tx_cache[i].tx_id != tx_id) continue;
        *same_request = memcmp(s_tx_cache[i].request, request, LL_FRAME_LEN) == 0;
        return &s_tx_cache[i].response;
    }
    return NULL;
}

void app_tx_remember(uint16_t tx_id, const uint8_t *request, const ll_event_t *response)
{
    tx_entry_t *entry = &s_tx_cache[s_tx_next];
    entry->tx_id = tx_id;
    memcpy(entry->request, request, LL_FRAME_LEN);
    entry->response = *response;
    s_tx_next = (s_tx_next + 1) % TX_CACHE_LEN;
    if (s_tx_count < TX_CACHE_LEN) s_tx_count++;
}

/* ---------------- 可靠重发 ---------------- */

bool app_retry_due(app_retry_t *retry, uint32_t id, int64_t now)
{
    if (retry->inflight != id) {
        retry->inflight = id;
        retry->tries = 0;
        retry->next_us = now;
    }
    if (now < retry->next_us) return false;
    if (retry->tries < RETRY_ROUND_TRIES) {
        retry->tries++;
        retry->next_us = now + RETRY_INTERVAL_US;
        return true;
    }
    retry->tries = 0;
    retry->next_us = now + RETRY_ROUND_PAUSE_US;
    return false;
}

void app_retry_sent(app_retry_t *retry, uint32_t id, int64_t now)
{
    retry->inflight = id;
    retry->tries = 1;
    retry->next_us = now + RETRY_INTERVAL_US;
}

/* 未确认的 HELLO 一次只处理最早的一条 */
void app_hello_service(void)
{
    if (!app_ready()) return;
    hello_record_t oldest;
    if (!event_store_get(0, &oldest)) {
        s_hello_retry.inflight = 0;
        return;
    }
    if (app_retry_due(&s_hello_retry, oldest.id, bsp_time_us())) send_hello(&oldest);
}

/* ---------------- 握手与列表 ---------------- */

/* 握手成功后：状态、未确认的 HELLO、待发片段的元数据、问候结果、播放列表 */
void app_session_snapshot(void)
{
    app_send_status();
    hello_record_t record;
    for (size_t i = 0; event_store_get(i, &record); ++i) send_hello(&record);
    app_send_clip_meta();
    app_family_send_results();
    app_send_playlist();
    if (event_store_get(0, &record)) app_retry_sent(&s_hello_retry, record.id, bsp_time_us());
}

/* 播放列表或开关有变化时推送给 APP，并更新黄色闪烁和低电量提示 */
void app_playlist_service(void)
{
    indicators_set_unplayed(g_app.play_enabled && inbox_store_queued_count() > 0);
    battery_status_t battery;
    battery_get(&battery);
    indicators_set_low_battery(battery.level == BATTERY_LOW || battery.level == BATTERY_CRITICAL);
    if (!app_ready() || s_list_sent_version < 0) return;
    if (s_list_sent_version != (int64_t)inbox_store_version() ||
        s_list_sent_enabled != (int)g_app.play_enabled) {
        app_send_playlist();
    }
}

/* 恢复出厂前告诉已连接的 APP（规范 7.2）：丢掉其余待发事件，只发 FACTORY_RESET，
 * 等它真正发出后再删除绑定、断开。未连接时 APP 在下次扫描时从广播里的“未绑定”标志得知 */
void app_notify_factory_reset(void)
{
    ble_link_state_t link;
    ble_service_get_state(&link);
    if (!link.authorized || !link.event_subscribed) return;
    s_outbox_head = 0;
    s_outbox_count = 0;
    const ll_event_t event = {.type = LL_EVT_FACTORY_RESET, .status = LL_OK};
    app_send_raw(&event);
    for (int i = 0; i < 50 && s_outbox_count > 0; ++i) {
        app_outbox_pump();
        if (s_outbox_count > 0) bsp_delay_ms(10);
    }
    if (s_outbox_count == 0) {
        bsp_delay_ms(300);      /* 留几个连接间隔让通知发到空中再断开 */
        ESP_LOGI(TAG, "factory reset reported to APP");
    } else {
        ESP_LOGW(TAG, "factory reset event not sent");
    }
}
