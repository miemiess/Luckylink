/*
 * CONTROL 命令处理（开发规范第 8、9、10 节）。
 *
 * 每条命令先回一个 COMMAND_RESULT，需要时再发后续事件（STATUS、CLIP_META、播放列表等）。
 * 同一连接内重复的 tx_id：报文完全相同则重发原应答、不重复副作用。
 */
#include "app_priv.h"
#include "esp_log.h"

static const char *TAG = "app";

/* 命令成功后要补发的事件 */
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
    FOLLOW_OTA_PROGRESS,
    FOLLOW_OTA_CONFIRMED,
} follow_up_t;

typedef struct {
    follow_up_t type;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t arg2;
} follow_t;

/* ---------------- 上行（录音片段）---------------- */

static ll_status_t cmd_ack_hello(const ll_control_t *c)
{
    if (c->object_id == 0 || c->arg0 != 0) return LL_BAD_ARGUMENT;
    if (event_store_ack(c->object_id)) {
        /* 绿灯只表示 APP 已在本地持久化这条问候 */
        indicators_notify_success();
        app_set_message("HELLO #%lu acked by APP", (unsigned long)c->object_id);
    }
    return LL_OK;   /* 重复确认：事件已删除，照样回 OK，不重复业务 */
}

static ll_status_t cmd_start_upload(const ll_control_t *c)
{
    clip_info_t clip;
    if (!clip_store_pending(&clip) || clip.id != c->object_id) return LL_NOT_FOUND;
    const ll_status_t status = audio_transfer_start(&clip, c->arg0, c->arg1);
    if (status == LL_OK) {
        g_app.state = LL_STATE_UPLOADING;
        app_set_message("Uploading clip #%lu", (unsigned long)clip.id);
    }
    return status;
}

static ll_status_t cmd_commit_clip(const ll_control_t *c, follow_t *follow)
{
    clip_info_t clip = {0};
    const bool has_clip = clip_store_pending(&clip);
    switch (clip_store_commit(c->object_id, c->arg0, c->arg1)) {
    case CLIP_COMMIT_OK:
        if (has_clip && clip.id == c->object_id) {
            /* 待发片段刚被确认交付：回收存储 */
            audio_transfer_stop();
            g_app.state = LL_STATE_IDLE;
            recorder_request_erase();
            indicators_notify_success();    /* 录音已交付给 APP */
            app_set_message("Clip #%lu delivered to APP", (unsigned long)clip.id);
        }
        *follow = (follow_t){.type = FOLLOW_COMMITTED, .arg0 = c->arg0, .arg1 = c->arg1};
        return LL_OK;
    case CLIP_COMMIT_MISMATCH:
        return LL_CRC_MISMATCH;     /* 设备原件保留，APP 应从 0 重传 */
    case CLIP_COMMIT_NOT_FOUND:
        return LL_NOT_FOUND;
    default:
        return LL_IO_ERROR;
    }
}

static ll_status_t cmd_pause_upload(const ll_control_t *c, follow_t *follow)
{
    clip_info_t clip;
    if (!clip_store_pending(&clip) || clip.id != c->object_id) return LL_NOT_FOUND;
    audio_transfer_stop();
    if (g_app.state == LL_STATE_UPLOADING) g_app.state = LL_STATE_CLIP_PENDING;
    *follow = (follow_t){.type = FOLLOW_PAUSED, .arg0 = audio_transfer_acked()};
    return LL_OK;
}

/* ---------------- 下行（留言）---------------- */

static ll_status_t cmd_msg_begin(const ll_control_t *c, follow_t *follow)
{
    if (c->arg2 < 1 || c->arg2 > LL_MAX_WINDOW) return LL_BAD_ARGUMENT;
    if (LL_SHOW_IS_VOICE(c->object_id)) return LL_BAD_ARGUMENT;     /* 内置语音的编号范围 */
    if (app_uplink_busy()) return LL_BUSY;      /* 上行优先 */
    if (rx_transfer_active() && rx_transfer_msg_id() != c->object_id) app_stop_receiving();

    const inbox_begin_result_t begin = inbox_store_begin(c->object_id, c->arg0, c->arg1);
    if (begin.status != LL_OK) return begin.status;
    *follow = (follow_t){
        .type = begin.already_stored ? FOLLOW_MSG_STORED : FOLLOW_RX_START,
        .arg0 = c->arg0,
        .arg1 = c->arg1,
        .arg2 = begin.resume_offset,    /* RX_START：续传起点 */
    };
    return LL_OK;
}

static ll_status_t cmd_msg_commit(const ll_control_t *c, follow_t *follow)
{
    const ll_status_t status = inbox_store_commit(c->object_id, c->arg0, c->arg1);
    /* 已提交，或 CRC 错误后留言已删除：停止接收；还没收齐则继续 */
    if (status != LL_BAD_OFFSET) app_stop_receiving_msg(c->object_id);
    if (status == LL_OK) {
        *follow = (follow_t){.type = FOLLOW_MSG_STORED, .arg0 = c->arg0, .arg1 = c->arg1};
        app_set_message("Message #%lu stored", (unsigned long)c->object_id);
        app_show_msg_committed(c->object_id);   /* 循环播放模式：新留言下一次短按优先 */
    }
    return status;
}

static ll_status_t cmd_msg_move(const ll_control_t *c, follow_t *follow)
{
    /* 播放中也允许调序，当前播放不受影响（播放器按 msg_id 读数据）。
     * 别的留言移到 0 时正在播放的那条顺延到 1：播完按 ID 删除后被移的成为第 1 条；
     * 中途被停止则留在位置 1，下次短按同样先播被移的那条 */
    const ll_status_t status = inbox_store_move(c->object_id, c->arg0, c->arg1);
    if (status == LL_OK) {
        app_set_message("Message #%lu moved to %lu", (unsigned long)c->object_id,
                        (unsigned long)c->arg0 + 1);
    }
    /* 版本号对不上：把最新列表推给 APP，让它重新调整 */
    if (status == LL_STALE_LIST) follow->type = FOLLOW_PLAYLIST;
    return status;
}

static ll_status_t cmd_msg_delete(const ll_control_t *c)
{
    app_stop_receiving_msg(c->object_id);
    /* 正在播放的留言被删除：先停止播放（内置语音不在列表里，不受影响） */
    if (g_app.play_token != 0 && !LL_SHOW_IS_VOICE(g_app.play_msg) &&
        (c->object_id == 0 || c->object_id == g_app.play_msg)) {
        app_stop_playback(LL_PLAY_END_DELETED);
    }
    return inbox_store_delete(c->object_id, NULL);
}

static ll_status_t cmd_rgb_test(const ll_control_t *c)
{
    /* RGB 灯彩虹色循环，用于测试灯珠和颜色顺序；不影响业务状态，不保存 */
    if (c->object_id != 0 || c->arg0 > 1 || c->arg2 != 0 ||
        (c->arg1 != 0 &&
         (c->arg1 < INDICATORS_RAINBOW_MIN_MS || c->arg1 > INDICATORS_RAINBOW_MAX_MS))) {
        return LL_BAD_ARGUMENT;
    }
    indicators_set_rainbow(c->arg0 == 1, c->arg1);
    app_set_message("RGB test %s", c->arg0 ? "rainbow ON" : "OFF");
    return LL_OK;
}

/* 即时读一次电池电压，结果放在 COMMAND_RESULT.arg1。
 * 只读：不更新电量状态和分级，不动灯，不影响任何业务 */
static ll_status_t cmd_read_battery(uint32_t *mv)
{
    battery_reading_t r;
    const esp_err_t ret = battery_measure(&r);
    if (ret == ESP_ERR_NOT_SUPPORTED) return LL_UNSUPPORTED;
    ESP_LOGI(TAG, "battery read: %u mV (raw %u mV)%s%s -> %s", r.mv, r.raw_mv,
             r.calibrated ? "" : " uncalibrated", r.loaded ? " under load" : "",
             esp_err_to_name(ret));
    if (ret == ESP_OK) {
        *mv = r.mv;
        return LL_OK;
    }
    /* 读数超出合理范围（ESP_ERR_INVALID_RESPONSE）时仍带回读数，便于排查 */
    if (ret == ESP_ERR_INVALID_RESPONSE) *mv = r.mv;
    return LL_IO_ERROR;
}

/* 握手完成后的业务命令。result_arg1 为 COMMAND_RESULT.arg1，命令需要时填写 */
static ll_status_t dispatch(const ll_control_t *c, follow_t *follow, uint32_t *result_arg1)
{
    if (app_test_blocks(c->opcode)) return LL_BUSY;     /* 生产测试独占硬件 */
    switch (c->opcode) {
    case LL_OP_GET_STATUS:
        follow->type = FOLLOW_STATUS;
        return LL_OK;
    case LL_OP_ACK_HELLO:
        return cmd_ack_hello(c);
    case LL_OP_LIST_CLIP:
        follow->type = FOLLOW_META;
        return LL_OK;
    case LL_OP_START_UPLOAD:
        return cmd_start_upload(c);
    case LL_OP_AUDIO_ACK:
        return audio_transfer_ack(c->object_id, c->arg0);
    case LL_OP_COMMIT_CLIP:
        return cmd_commit_clip(c, follow);
    case LL_OP_PAUSE_UPLOAD:
        return cmd_pause_upload(c, follow);

    case LL_OP_APP_HELLO:
        if (c->object_id == 0) return LL_BAD_ARGUMENT;
        app_family_start(c->object_id);
        return LL_OK;
    case LL_OP_ACK_HELLO_RESULT:
        if (c->object_id == 0) return LL_BAD_ARGUMENT;
        app_family_ack_result(c->object_id);    /* 重复确认照样回 OK */
        return LL_OK;
    case LL_OP_MSG_BEGIN:
        return cmd_msg_begin(c, follow);
    case LL_OP_MSG_COMMIT:
        return cmd_msg_commit(c, follow);
    case LL_OP_MSG_ABORT:
        app_stop_receiving_msg(c->object_id);
        return inbox_store_abort(c->object_id);
    case LL_OP_MSG_LIST:
        follow->type = FOLLOW_PLAYLIST;
        return LL_OK;
    case LL_OP_MSG_MOVE:
        return cmd_msg_move(c, follow);
    case LL_OP_MSG_DELETE:
        return cmd_msg_delete(c);
    case LL_OP_SET_PLAY_MODE:
        if (c->arg0 > 1) return LL_BAD_ARGUMENT;
        app_set_play_enabled(c->arg0 == 1);
        follow->type = FOLLOW_PLAYLIST;
        app_set_message("Short-press play %s", g_app.play_enabled ? "ON" : "OFF");
        return LL_OK;

    case LL_OP_RGB_TEST:
        return cmd_rgb_test(c);
    case LL_OP_TEST_MODE:
        return app_test_cmd_mode(c);
    case LL_OP_TEST_RUN:
        return app_test_cmd_run(c);
    case LL_OP_TEST_STOP:
        return app_test_cmd_stop();
    case LL_OP_READ_BATTERY:
        return cmd_read_battery(result_arg1);
    case LL_OP_SHOW_LIGHT:
        return app_show_cmd_light(c, result_arg1);
    case LL_OP_SHOW_MODE:
        return app_show_cmd_mode(c, result_arg1);
    case LL_OP_SHOW_VOICES:
        return app_show_cmd_voices(c, result_arg1);

    case LL_OP_OTA_BEGIN: {
        const ll_status_t st = app_ota_cmd_begin(c);
        if (st == LL_OK) follow->type = FOLLOW_OTA_PROGRESS;
        return st;
    }
    case LL_OP_OTA_COMMIT: {
        const ll_status_t st = app_ota_cmd_commit(c);
        if (st == LL_OK) follow->type = FOLLOW_OTA_PROGRESS;
        return st;
    }
    case LL_OP_OTA_ABORT: {
        const ll_status_t st = app_ota_cmd_abort(c);
        if (st == LL_OK) follow->type = FOLLOW_OTA_PROGRESS;
        return st;
    }
    case LL_OP_OTA_CONFIRM: {
        const ll_status_t st = app_ota_cmd_confirm(c);
        if (st == LL_OK && c->arg0 == 1) follow->type = FOLLOW_OTA_CONFIRMED;
        return st;
    }
    default:
        return LL_UNSUPPORTED;
    }
}

static void send_follow_up(const ll_control_t *c, const follow_t *follow)
{
    switch (follow->type) {
    case FOLLOW_SESSION:
        app_set_message("APP session ready");
        app_session_snapshot();
        break;
    case FOLLOW_STATUS:
        app_send_status();
        break;
    case FOLLOW_META:
        app_send_clip_meta();
        break;
    case FOLLOW_PAUSED:
        app_send_event(LL_EVT_UPLOAD_PAUSED, LL_OK, c->object_id, follow->arg0, 0);
        break;
    case FOLLOW_COMMITTED:
        app_send_event(LL_EVT_CLIP_COMMITTED, LL_OK, c->object_id, follow->arg0, follow->arg1);
        break;
    case FOLLOW_RX_START:
        app_start_receiving(c->object_id, follow->arg0, follow->arg2, c->arg2);
        break;
    case FOLLOW_MSG_STORED:
        app_send_event(LL_EVT_MSG_STORED, LL_OK, c->object_id, follow->arg0, follow->arg1);
        break;
    case FOLLOW_PLAYLIST:
        app_send_playlist();
        break;
    case FOLLOW_OTA_PROGRESS: {
        bsp_ota_status_t st;
        bsp_ota_get_status(&st);
        app_ota_send_progress(&st);
        break;
    }
    case FOLLOW_OTA_CONFIRMED:
        app_send_event(LL_EVT_OTA_PROGRESS, LL_OK, 0, 0,
                       ll_ota_progress_bits(100, LL_OTA_PHASE_CONFIRMED, 0));
        break;
    default:
        break;
    }
}

void app_handle_control(const uint8_t *frame)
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
    if (control.version != LL_PROTOCOL_VERSION || control.tx_id == 0) {
        result.status = control.version != LL_PROTOCOL_VERSION ? LL_BAD_VERSION : LL_BAD_ARGUMENT;
        app_send_raw(&result);
        return;
    }

    /* 同一连接内重复的 tx_id：报文完全相同则重发原应答，否则报参数错误 */
    bool same = false;
    const ll_event_t *cached = app_tx_lookup(control.tx_id, frame, &same);
    if (cached) {
        if (same) {
            app_send_raw(cached);
        } else {
            result.status = LL_BAD_ARGUMENT;
            app_send_raw(&result);
        }
        return;
    }

    ble_link_state_t link;
    ble_service_get_state(&link);
    const bool subscribed = link.event_subscribed && link.audio_subscribed;
    follow_t follow = {.type = FOLLOW_NONE};

    if (control.opcode == LL_OP_PING) {
        result.arg1 = control.arg0;     /* nonce 原样返回 */
    } else if (control.opcode == LL_OP_SESSION_HELLO) {
        if (control.arg0 != LL_PROTOCOL_VERSION) {
            result.status = LL_BAD_VERSION;
        } else if (!subscribed) {
            result.status = LL_NOT_READY;
        } else {
            app_session_open();
            follow.type = FOLLOW_SESSION;
        }
    } else if (!app_link_ready(&link)) {
        result.status = LL_NOT_READY;
    } else {
        result.status = dispatch(&control, &follow, &result.arg1);
    }

    /* 高频的确认和状态查询不打印，其余命令记一条调试日志 */
    if (control.opcode != LL_OP_AUDIO_ACK && control.opcode != LL_OP_GET_STATUS) {
        ESP_LOGI(TAG, "cmd 0x%02x tx=%u obj=%lu arg0=%lu -> status %d", control.opcode,
                 control.tx_id, (unsigned long)control.object_id,
                 (unsigned long)control.arg0, result.status);
    }
    app_tx_remember(control.tx_id, frame, &result);
    app_send_raw(&result);
    send_follow_up(&control, &follow);
}
