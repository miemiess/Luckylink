/*
 * 展示版本（showcase 分支，展品用；Docs/展示版本.md）：
 *  - SHOW_LIGHT：上位机指定 RGB 灯效（常亮 / 呼吸 / 闪烁 / 彩虹 / 全灭），盖过业务灯效，录音灯不受影响；
 *  - SHOW_MODE：循环播放模式。按键2短按按顺序轮流播放播放列表里的留言，播完不删除；
 *    播放中短按切到下一条；新收到的留言下一次短按优先播放，之后加入轮流；
 *  - 代录：展品麦克风坏了。长按按键2不采集，只亮录音灯并发 SHOW_RECORD 事件，
 *    由上位机用电脑麦克风录音、当作挂坠的录音保存；
 * 灯效和循环模式存 NVS，重启后保持。
 */
#include "app_priv.h"
#include "esp_log.h"

#define KEY_SHOW                "show"
#define SHOW_PERIOD_MIN_MS      200
#define SHOW_PERIOD_MAX_MS      60000
#define SHOW_QUERY              0xFF    /* arg0 = 0xFF：只查询，不修改 */

static const char *TAG = "show";

typedef struct {
    uint8_t light;          /* ll_show_light_t */
    uint8_t loop;           /* 循环播放模式 */
    uint16_t reserved;
    uint32_t color;         /* 0xRRGGBB */
    uint32_t period_ms;     /* 0 = 该效果的默认周期 */
} show_settings_t;

_Static_assert((int)LL_SHOW_LIGHT_RAINBOW == (int)INDICATORS_SHOW_RAINBOW, "light ids must match");

static show_settings_t s_cfg;
static uint32_t s_priority_msg;     /* 新收到的留言：下一次短按先播 */
static uint32_t s_last_played;      /* 轮流位置：上一次播放的留言 */

static bool s_rec_active;           /* 代录进行中（按键2长按未松开） */
static uint32_t s_rec_seq;
static int64_t s_rec_start_us;

static void apply_light(void)
{
    indicators_set_show((indicators_show_t)s_cfg.light, s_cfg.color, s_cfg.period_ms);
}

static void save(void)
{
    esp32s3_nvs_save(g_app.nvs, KEY_SHOW, &s_cfg, sizeof(s_cfg));
}

void app_show_load(void)
{
    if (esp32s3_nvs_load_exact(g_app.nvs, KEY_SHOW, &s_cfg, sizeof(s_cfg)) != ESP_OK ||
        s_cfg.light > LL_SHOW_LIGHT_MAX || s_cfg.loop > 1) {
        s_cfg = (show_settings_t){0};
    }
    apply_light();
    ESP_LOGI(TAG, "showcase firmware: light %u color %06lx, loop play %s", s_cfg.light,
             (unsigned long)s_cfg.color, s_cfg.loop ? "ON" : "OFF");
}

/* ---------------- 命令 ---------------- */

/* SHOW_LIGHT：arg0 = ll_show_light_t（0xFF 只查询），arg1 = 0xRRGGBB，arg2 = 周期 ms（0 默认）。
 * COMMAND_RESULT.arg1 = 当前灯效 << 24 | 颜色 */
ll_status_t app_show_cmd_light(const ll_control_t *c, uint32_t *result_arg1)
{
    if (c->object_id != 0) return LL_BAD_ARGUMENT;
    if (c->arg0 != SHOW_QUERY) {
        if (c->arg0 > LL_SHOW_LIGHT_MAX || c->arg1 > 0xFFFFFFu ||
            (c->arg2 != 0 && (c->arg2 < SHOW_PERIOD_MIN_MS || c->arg2 > SHOW_PERIOD_MAX_MS))) {
            return LL_BAD_ARGUMENT;
        }
        s_cfg.light = (uint8_t)c->arg0;
        s_cfg.color = c->arg1;
        s_cfg.period_ms = c->arg2;
        apply_light();
        save();
        app_set_message("Show light %lu #%06lx", (unsigned long)c->arg0, (unsigned long)c->arg1);
    }
    *result_arg1 = (uint32_t)s_cfg.light << 24 | s_cfg.color;
    return LL_OK;
}

/* SHOW_MODE：arg0 = 1 循环播放 / 0 普通（0xFF 只查询）。COMMAND_RESULT.arg1 = 当前模式 */
ll_status_t app_show_cmd_mode(const ll_control_t *c, uint32_t *result_arg1)
{
    if (c->object_id != 0 || c->arg1 != 0 || c->arg2 != 0) return LL_BAD_ARGUMENT;
    if (c->arg0 != SHOW_QUERY) {
        if (c->arg0 > 1) return LL_BAD_ARGUMENT;
        s_cfg.loop = (uint8_t)c->arg0;
        s_priority_msg = 0;
        s_last_played = 0;
        save();
        app_set_message("Loop play %s", s_cfg.loop ? "ON" : "OFF");
    }
    *result_arg1 = s_cfg.loop;
    return LL_OK;
}

/* ---------------- 循环播放 ---------------- */

bool app_show_loop(void)
{
    return s_cfg.loop != 0;
}

void app_show_msg_committed(uint32_t id)
{
    s_priority_msg = id;
}

/* 循环模式下短按要播的留言：新收到的优先，否则上一次播放那条的下一条（到末尾回到第 1 条） */
bool app_show_pick(inbox_msg_t *out)
{
    inbox_msg_t list[INBOX_MAX_MSGS + 1];
    const size_t n = inbox_store_list(list, sizeof(list) / sizeof(list[0]));
    size_t queued = 0;
    int last = -1;
    for (size_t i = 0; i < n; i++) {
        if (list[i].state != LL_MSG_QUEUED) continue;
        if (s_priority_msg != 0 && list[i].id == s_priority_msg) {
            *out = list[i];
            s_priority_msg = 0;
            s_last_played = out->id;
            return true;
        }
        if (list[i].id == s_last_played) last = (int)queued;
        list[queued++] = list[i];   /* 只留下播放列表里的，按播放顺序 */
    }
    s_priority_msg = 0;             /* 优先的那条已被删除 */
    if (queued == 0) return false;
    *out = list[(size_t)(last + 1) % queued];
    s_last_played = out->id;
    return true;
}

/* ---------------- 代录 ---------------- */

static void record_stop(int64_t time_us, uint32_t phase)
{
    s_rec_active = false;
    indicators_set_recording(false);
    int64_t ms = (time_us - s_rec_start_us) / 1000;
    if (ms < 0) ms = 0;
    if (ms > LL_AUDIO_MAX_MS) ms = LL_AUDIO_MAX_MS;
    app_send_event(LL_EVT_SHOW_RECORD, LL_OK, s_rec_seq, phase, (uint32_t)ms);
    app_set_message("Show REC #%lu stopped %lu ms", (unsigned long)s_rec_seq, (unsigned long)ms);
}

/* 按键2长按：不采集，只亮录音灯并通知上位机开始用电脑麦克风录音 */
void app_show_record_start(void)
{
    if (s_rec_active) return;
    if (g_app.state == LL_STATE_OTA) {
        app_refuse(LL_BUSY, 0, LL_MODULE_OTA, "REC refused (OTA)");
        return;
    }
    s_rec_active = true;
    s_rec_seq++;
    s_rec_start_us = bsp_time_us();
    indicators_set_recording(true);
    app_send_event(LL_EVT_SHOW_RECORD, LL_OK, s_rec_seq, LL_SHOW_REC_START, 0);
    app_set_message("Show REC #%lu: recording on the PC", (unsigned long)s_rec_seq);
}

void app_show_record_release(int64_t time_us)
{
    if (s_rec_active) record_stop(time_us, LL_SHOW_REC_STOP);
}

/* 每个节拍：代录满 30 秒自动结束（与真实录音的上限一致） */
void app_show_service(void)
{
    if (!s_rec_active) return;
    const int64_t now = bsp_time_us();
    if (now - s_rec_start_us >= (int64_t)LL_AUDIO_MAX_MS * 1000) record_stop(now, LL_SHOW_REC_LIMIT);
}
