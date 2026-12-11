/*
 * 业务控制器内部接口：只在 main/controller/ 内使用。
 *
 * 控制器按职责拆成几个文件，全部函数都只在控制器任务里调用（单线程，无需加锁）：
 *   app_controller.c  任务主循环、事件分发、按键入口、链路变化、恢复出厂、启动
 *   app_session.c     APP 会话：EVENT 发件箱、tx_id 幂等缓存、握手快照、HELLO 可靠重发
 *   app_command.c     CONTROL 命令处理
 *   app_media.c       录音、播放、下行接收、上行上传
 *   app_family.c      家人问候（APP_HELLO）的提示、计时和结果回报
 *   app_debug.c       调试命令（测试留言、打印收件箱）
 *   app_test.c        生产测试模式（TEST_MODE / TEST_RUN / TEST_STOP）
 *   app_show.c        展示版本：灯效、循环播放、内置语音、电脑代录（showcase 分支）
 */
#pragma once

#include "app_config.h"
#include "app_controller.h"
#include "audio_transfer.h"
#include "bsp_board.h"
#include "bsp_crc32.h"
#include "bsp_time.h"
#include "bsp_util.h"
#include "buttons.h"
#include "esp32s3_nvs.h"
#include "hw_test.h"
#include "event_store.h"
#include "inbox_store.h"
#include "indicators.h"
#include "player.h"
#include "recorder.h"
#include "rx_transfer.h"

#define APP_FAMILY_RESULTS_MAX  4

/* 可靠送达：一次处理最早的一条，每 5 秒重发，每轮 3 次，之后停 30 秒，直到 APP 确认 */
typedef struct {
    uint32_t inflight;      /* 正在等待确认的对象 ID，0 表示没有 */
    int tries;
    int64_t next_us;
} app_retry_t;

typedef struct {
    uint32_t id;            /* app_hello_id，0 表示没有待确认的问候 */
    uint32_t pending_s;     /* 已等待的秒数 */
} app_family_hello_t;

typedef struct {
    uint32_t id;
    uint32_t result;        /* ll_hello_result_t */
    uint32_t elapsed_s;
} app_family_result_t;

/* 控制器的业务状态，只由控制器任务读写 */
typedef struct {
    nvs_handle_t nvs;
    ll_main_state_t state;
    bool audio_ok;                  /* 麦克风和喇叭可用 */
    char message[sizeof(((app_snapshot_t *)0)->message)];

    /* 录音 */
    uint32_t record_clip;
    bool record_started;

    /* 播放 */
    bool play_enabled;              /* 按键2短按播放开关 */
    uint32_t play_token_next;
    uint32_t play_token;            /* 当前播放的标识，0 表示没有在播放 */
    uint32_t play_msg;
    uint32_t play_duration_ms;
    /* 按键2按下时被停止的播放：结束原因要等判定出短按/长按后才知道 */
    bool voice_interrupted;
    uint32_t voice_interrupted_msg;
    uint32_t voice_interrupted_ms;

    /* 家人问候：待确认的那一条，以及待发给 APP 的结果（确认 / 超时） */
    app_family_hello_t family;
    uint32_t family_saved_s;
    int64_t family_tick_us;
    app_family_result_t family_results[APP_FAMILY_RESULTS_MAX];
    size_t family_result_count;
    app_retry_t family_retry;

    /* BLE OTA 与重启调度 */
    bool ota_lock_held;
    bool ota_reboot_pending;
    bool ota_rollback_pending;
    uint32_t ota_reboot_at_ms;
} app_ctx_t;

extern app_ctx_t g_app;

/* ---------------- app_controller.c ---------------- */
void app_set_message(const char *format, ...) __attribute__((format(printf, 1, 2)));
bool app_battery_critical(void);

/* ---------------- app_session.c ---------------- */
bool app_link_ready(const ble_link_state_t *link);     /* 已授权 + 已订阅 + 已握手 */
bool app_ready(void);
void app_session_open(void);
void app_session_reset(void);
void app_session_snapshot(void);
/* 业务事件：只发给已完成握手的 APP，未就绪时丢弃（重连握手后由快照补齐） */
void app_send_event(ll_event_type_t type, ll_status_t status, uint32_t object_id, uint32_t arg0,
                    uint32_t arg1);
/* COMMAND_RESULT 和 FACTORY_RESET：不要求握手完成 */
void app_send_raw(const ll_event_t *event);
void app_send_status(void);
void app_send_clip_meta(void);
void app_send_playlist(void);
void app_refuse(ll_status_t status, uint32_t object_id, ll_module_t module, const char *what);
bool app_outbox_empty(void);
void app_outbox_pump(void);
const ll_event_t *app_tx_lookup(uint16_t tx_id, const uint8_t *request, bool *same_request);
void app_tx_remember(uint16_t tx_id, const uint8_t *request, const ll_event_t *response);
bool app_retry_due(app_retry_t *retry, uint32_t id, int64_t now);   /* 到了该（重）发的时候 */
void app_retry_sent(app_retry_t *retry, uint32_t id, int64_t now);  /* 记下刚发过第一次 */
void app_hello_service(void);
void app_playlist_service(void);
void app_notify_factory_reset(void);

/* ---------------- app_command.c ---------------- */
void app_handle_control(const uint8_t *frame);

/* ---------------- app_media.c ---------------- */
void app_voice_down(void);
void app_voice_short(void);
void app_voice_long(void);
void app_voice_release(int64_t time_us);
void app_handle_recorder(const recorder_event_t *event);
void app_handle_player(const player_finished_t *finished);
void app_stop_playback(ll_play_end_t reason);
void app_set_play_enabled(bool enabled);
void app_load_play_enabled(void);
bool app_uplink_busy(void);
void app_start_receiving(uint32_t id, uint32_t size, uint32_t resume, uint32_t window);
void app_stop_receiving(void);
void app_stop_receiving_msg(uint32_t id);      /* 只在正在接收的就是这条留言时停止 */
void app_rx_service(void);
void app_upload_service(void);
void app_media_link_lost(void);
void app_media_reset(void);

/* ---------------- app_family.c ---------------- */
void app_family_load(void);
void app_family_reset(void);
void app_family_start(uint32_t id);
void app_family_finish(ll_hello_result_t result);
bool app_family_lit(void);
void app_family_advance(uint32_t seconds);
void app_family_tick(void);
void app_family_ack_result(uint32_t id);
void app_family_send_results(void);
void app_family_result_service(void);

/* ---------------- app_debug.c ---------------- */
void app_debug_add_tone(uint32_t duration_ms);
void app_debug_list_inbox(void);

/* ---------------- app_test.c ---------------- */
bool app_test_active(void);
bool app_test_blocks(uint8_t opcode);       /* 测试模式下该命令要回 BUSY */
ll_status_t app_test_cmd_mode(const ll_control_t *c);
ll_status_t app_test_cmd_run(const ll_control_t *c);
ll_status_t app_test_cmd_stop(void);
void app_test_handle_report(const hw_test_report_t *report);
void app_test_handle_input(uint32_t pressed, uint32_t changed, uint32_t edges);
void app_test_link_lost(void);
void app_test_tick(void);

/* ---------------- app_show.c ---------------- */
void app_show_load(void);
ll_status_t app_show_cmd_light(const ll_control_t *c, uint32_t *result_arg1);
ll_status_t app_show_cmd_mode(const ll_control_t *c, uint32_t *result_arg1);
bool app_show_loop(void);                       /* 循环播放模式 */
bool app_show_pick(inbox_msg_t *out);           /* 循环模式下短按要播的留言 */
ll_status_t app_show_cmd_voices(const ll_control_t *c, uint32_t *result_arg1);
bool app_show_pick_voice(inbox_msg_t *out);     /* 没有留言时短按要播的内置语音（轮流） */
void app_show_msg_committed(uint32_t id);       /* 新留言：下一次短按优先播放 */
void app_show_record_start(void);               /* 按键2长按：代录开始 */
void app_show_record_release(int64_t time_us);  /* 按键2松开：代录结束 */
void app_show_service(void);

/* ---------------- app_ota.c ---------------- */
ll_status_t app_ota_map_err(bsp_ota_err_t err);
void app_ota_send_progress(const bsp_ota_status_t *st);
void app_ota_handle_bsp_event(const bsp_ota_status_t *st);
ll_status_t app_ota_cmd_begin(const ll_control_t *c);
ll_status_t app_ota_cmd_commit(const ll_control_t *c);
ll_status_t app_ota_cmd_abort(const ll_control_t *c);
ll_status_t app_ota_cmd_confirm(const ll_control_t *c);
void app_ota_abort_if_active(void);
void app_ota_service(void);
void app_ota_tick(void);
