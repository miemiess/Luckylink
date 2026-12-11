/*
 * 音频业务：按键2的播放 / 录音（规范 5.4、第 6 节）、下行留言接收（10.1、10.2）、
 * 上行片段上传（第 9 节）。
 */
#include "app_priv.h"
#include "esp_log.h"

#define KEY_PLAY_ENABLED        "play"

static const char *TAG = "app";

bool app_battery_critical(void)
{
    battery_status_t battery;
    battery_get(&battery);
    return battery.level == BATTERY_CRITICAL;
}

/* ---------------- 播放 ---------------- */

void app_set_play_enabled(bool enabled)
{
    g_app.play_enabled = enabled;
    esp32s3_nvs_set_u8(g_app.nvs, KEY_PLAY_ENABLED, enabled);
}

void app_load_play_enabled(void)
{
    g_app.play_enabled = esp32s3_nvs_get_u8(g_app.nvs, KEY_PLAY_ENABLED, 1) != 0;
}

/* 短按：播放列表第 1 条。播完才从列表删除（防误触） */
static void start_playback(const inbox_msg_t *message)
{
    if (player_active() && g_app.play_token == 0) player_stop(NULL);    /* “叮”还没响完 */
    uint32_t token = ++g_app.play_token_next;
    if (token == 0) token = ++g_app.play_token_next;                    /* 0 表示没有在播放 */
    const esp_err_t ret = player_play(message->id, message->size, token);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "play message %lu failed: %s", (unsigned long)message->id,
                 esp_err_to_name(ret));
        app_refuse(LL_IO_ERROR, message->id, LL_MODULE_PLAYER, "Play failed");
        return;
    }
    g_app.play_token = token;
    g_app.play_msg = message->id;
    g_app.play_duration_ms = message->size / (LL_AUDIO_BYTES_PER_SEC / 1000);
    indicators_set_playing(true);
    app_send_event(LL_EVT_PLAYBACK_STARTED, LL_OK, message->id, g_app.play_duration_ms,
                   inbox_store_queued_count());
    if (LL_SHOW_IS_VOICE(message->id)) {
        app_set_message("Playing built-in voice #%lu %lu.%lus",
                        (unsigned long)(message->id - LL_SHOW_VOICE_ID_BASE + 1),
                        (unsigned long)(g_app.play_duration_ms / 1000),
                        (unsigned long)(g_app.play_duration_ms % 1000 / 100));
        return;
    }
    app_send_playlist();    /* 这条的状态变为“正在播放” */
    app_set_message("Playing message #%lu %lu.%lus", (unsigned long)message->id,
                    (unsigned long)(g_app.play_duration_ms / 1000),
                    (unsigned long)(g_app.play_duration_ms % 1000 / 100));
}

/* 完整播完：从列表删除（连同音频），列表变化会推送给 APP。
 * 展示版本循环播放模式：播完保留，推送列表让这条从“正在播放”回到“排队中” */
static void complete_playback(uint32_t id, uint32_t played_ms)
{
    app_send_event(LL_EVT_PLAYBACK_FINISHED, LL_OK, id, played_ms, LL_PLAY_END_COMPLETE);
    if (LL_SHOW_IS_VOICE(id)) {
        app_set_message("Built-in voice #%lu played", (unsigned long)(id - LL_SHOW_VOICE_ID_BASE + 1));
        return;     /* 内置语音不在列表里 */
    }
    if (app_show_loop()) {
        app_send_playlist();
        app_set_message("Message #%lu played, kept (loop)", (unsigned long)id);
        return;
    }
    inbox_store_delete(id, NULL);
    app_set_message("Message #%lu played, removed", (unsigned long)id);
}

static void clear_playing(void)
{
    g_app.play_token = 0;       /* 之后到达的旧结束回调会被忽略 */
    g_app.play_msg = 0;
    indicators_set_playing(false);
}

/* 由控制器主动停止播放。返回 true 表示打断了一次正在进行的播放，
 * *msg / *played_ms 给出被打断的留言和已播放时长，结束事件由调用者发送。
 * 如果播放恰好已经自然结束，这里直接按“播完”发送结束事件并返回 false */
static bool interrupt_playback(uint32_t *msg, uint32_t *played_ms)
{
    if (g_app.play_token == 0) return false;
    uint32_t ms = 0;
    const bool stopped = player_stop(&ms);
    const uint32_t id = g_app.play_msg;
    clear_playing();
    if (!stopped) {
        complete_playback(id, g_app.play_duration_ms);
        return false;
    }
    *msg = id;
    *played_ms = ms;
    return true;
}

void app_stop_playback(ll_play_end_t reason)
{
    uint32_t id = 0, ms = 0;
    if (interrupt_playback(&id, &ms)) {
        app_send_event(LL_EVT_PLAYBACK_FINISHED, LL_OK, id, ms, reason);
    }
}

void app_handle_player(const player_finished_t *finished)
{
    if (finished->token != g_app.play_token) return;    /* 已被主动停止的旧播放 */
    clear_playing();
    if (finished->error) {
        /* 播放出错：留言保留在列表里 */
        app_send_event(LL_EVT_PLAYBACK_FINISHED, LL_OK, finished->msg_id, finished->played_ms,
                       LL_PLAY_END_ERROR);
        app_refuse(LL_IO_ERROR, finished->msg_id, LL_MODULE_PLAYER, "Playback error");
        return;
    }
    complete_playback(finished->msg_id, finished->played_ms);
}

/* ---------------- 按键2 ---------------- */

/* 按下：先停止播放，避免长按录音时录进喇叭声；结束原因等短按/长按判定后再发 */
void app_voice_down(void)
{
    g_app.voice_interrupted =
        interrupt_playback(&g_app.voice_interrupted_msg, &g_app.voice_interrupted_ms);
}

/* 按下时被停止的播放：按判定结果补发结束事件 */
static bool finish_interrupted(ll_play_end_t reason)
{
    if (!g_app.voice_interrupted) return false;
    g_app.voice_interrupted = false;
    app_send_event(LL_EVT_PLAYBACK_FINISHED, LL_OK, g_app.voice_interrupted_msg,
                   g_app.voice_interrupted_ms, reason);
    return true;
}

/* 短按（开发规范 5.4）：播放中则停止（留言保留）；否则播放列表第 1 条。
 * 展示版本：
 *  - 循环播放模式：轮流播放（新收到的优先），播放中短按切到下一条；
 *  - 内置语音：列表里没有可播的留言时轮流播放固件里的内置语音，播内置语音时短按切到下一条 */
void app_voice_short(void)
{
    const bool was_voice = g_app.voice_interrupted && LL_SHOW_IS_VOICE(g_app.voice_interrupted_msg);
    if (finish_interrupted(LL_PLAY_END_STOPPED) && !app_show_loop() && !was_voice) {
        app_set_message("Playback stopped, message kept");
        return;
    }
    if (g_app.state == LL_STATE_RECORDING || g_app.state == LL_STATE_FINALIZING) return;
    if (g_app.state == LL_STATE_OTA) {
        app_refuse(LL_BUSY, 0, LL_MODULE_OTA, "Play refused (OTA)");
        return;
    }
    if (!g_app.play_enabled) {
        if (g_app.audio_ok) player_ding();      /* 短按播放关闭：只响一声 */
        app_set_message("Short-press play is OFF");
        return;
    }
    if (!g_app.audio_ok) {
        app_refuse(LL_IO_ERROR, 0, LL_MODULE_PLAYER, "Play refused");
        return;
    }
    if (app_battery_critical()) {
        app_refuse(LL_LOW_BATTERY, 0, LL_MODULE_PLAYER, "Play refused");
        return;
    }
    inbox_msg_t message;
    const bool has_message = app_show_loop() ? app_show_pick(&message) : inbox_store_head(&message);
    if (has_message || app_show_pick_voice(&message)) {
        start_playback(&message);
    } else {
        player_ding();      /* 列表为空：只响“叮”一声，不亮灯 */
        app_set_message("No message to play");
    }
}

/* 长按：开始录音。展会无麦克风版（APP_SHOW_NO_MIC）：不采集，改由上位机用电脑麦克风代录（app_show.c） */
void app_voice_long(void)
{
    finish_interrupted(LL_PLAY_END_RECORDING);
#if APP_SHOW_NO_MIC
    app_show_record_start();
#else
    ll_status_t status = LL_OK;
    uint32_t clip_id = 0;
    if (!g_app.audio_ok) {
        status = LL_IO_ERROR;       /* 麦克风初始化失败 */
    } else if (g_app.state != LL_STATE_IDLE) {
        status = LL_BUSY;           /* 有待发片段、正在上传或正在录音：不覆盖旧片段 */
    } else if (app_battery_critical()) {
        status = LL_LOW_BATTERY;
    } else if (!clip_store_ready()) {
        status = LL_BUSY;           /* 上一个片段的存储还在回收 */
    } else if (clip_store_alloc_id(&clip_id) != ESP_OK) {
        status = LL_NO_SPACE;
    } else if (recorder_start(clip_id) != ESP_OK) {
        status = LL_IO_ERROR;
    }
    if (status != LL_OK) {
        app_refuse(status, clip_id, LL_MODULE_CONTROLLER, "REC refused");
        return;
    }
    /* 录音期间不收下行数据：告诉 APP 停止发送，录音和上传完成后再续传 */
    if (rx_transfer_active()) {
        const uint32_t msg = rx_transfer_msg_id();
        app_stop_receiving();
        app_send_event(LL_EVT_ERROR, LL_BUSY, msg, LL_MODULE_RX_TRANSFER, 0);
    }
    g_app.record_clip = clip_id;
    g_app.record_started = false;
    g_app.state = LL_STATE_RECORDING;
#endif
}

void app_voice_release(int64_t time_us)
{
    app_show_record_release(time_us);   /* 展示版本代录 */
    if (g_app.state != LL_STATE_RECORDING) return;
    /* 立即停止接受新样本并熄灭录音灯；写尾部和索引由录音任务完成 */
    recorder_stop(time_us);
    indicators_set_recording(false);
    g_app.state = LL_STATE_FINALIZING;
}

/* ---------------- 录音模块的事件 ---------------- */

void app_handle_recorder(const recorder_event_t *event)
{
    switch (event->type) {
    case RECORDER_EVT_STARTED:
        /* 采集真正可用时才亮红灯；如果此时按键已经松开就不亮 */
        if (g_app.state == LL_STATE_RECORDING && event->clip_id == g_app.record_clip) {
            indicators_set_recording(true);
            g_app.record_started = true;
            app_send_event(LL_EVT_RECORD_STARTED, LL_OK, event->clip_id, LL_AUDIO_SAMPLE_RATE,
                           LL_AUDIO_MAX_MS);
            app_set_message("Recording clip #%lu", (unsigned long)event->clip_id);
        }
        break;

    case RECORDER_EVT_FINISHED:
        indicators_set_recording(false);
        if (g_app.record_started) {
            app_send_event(LL_EVT_RECORD_STOPPED, LL_OK, event->clip_id, event->duration_ms,
                           event->reason);
        }
        g_app.record_started = false;
        if (event->status == LL_OK) {
            g_app.state = LL_STATE_CLIP_PENDING;
            app_set_message("Clip #%lu saved %lu.%lus", (unsigned long)event->clip_id,
                            (unsigned long)(event->duration_ms / 1000),
                            (unsigned long)(event->duration_ms % 1000 / 100));
            app_send_clip_meta();
        } else {
            /* 太短或出错：片段已作废，不上传 */
            g_app.state = LL_STATE_IDLE;
            app_refuse(event->status, event->clip_id, LL_MODULE_RECORDER, "Clip dropped");
        }
        break;

    case RECORDER_EVT_SLOT_READY:
        break;
    }
}

/* ---------------- 下行接收 ---------------- */

/* 上行有片段待发、正在上传或正在录音时，下行留言要等 */
bool app_uplink_busy(void)
{
    return g_app.state != LL_STATE_IDLE || clip_store_pending(NULL);
}

void app_stop_receiving(void)
{
    if (rx_transfer_active()) rx_transfer_stop();
}

void app_stop_receiving_msg(uint32_t id)
{
    if (rx_transfer_active() && rx_transfer_msg_id() == id) rx_transfer_stop();
}

/* MSG_BEGIN 通过后：确保续传点所在的块已擦除，然后发第一个 RX_ACK */
void app_start_receiving(uint32_t id, uint32_t size, uint32_t resume, uint32_t window)
{
    if (inbox_store_prepare(id, resume) != ESP_OK) {
        inbox_store_abort(id);
        app_refuse(LL_IO_ERROR, id, LL_MODULE_INBOX, "Receive failed");
        return;
    }
    rx_transfer_start(id, size, resume, window);
    app_send_event(LL_EVT_RX_ACK, LL_OK, id, resume, 0);
    app_set_message("Receiving message #%lu", (unsigned long)id);
}

void app_rx_service(void)
{
    uint32_t ack = 0;
    switch (rx_transfer_poll(&ack)) {
    case RX_POLL_ACK:
        app_send_event(LL_EVT_RX_ACK, LL_OK, rx_transfer_msg_id(), ack, 0);
        break;
    case RX_POLL_IO_ERROR:
        app_refuse(LL_IO_ERROR, rx_transfer_msg_id(), LL_MODULE_RX_TRANSFER, "Receive failed");
        break;
    default:
        break;
    }
}

/* ---------------- 上传 ---------------- */

void app_upload_service(void)
{
    if (!app_outbox_empty()) return;    /* 控制类事件优先于音频数据 */
    const audio_transfer_result_t result = audio_transfer_poll();
    if (result != AUDIO_TRANSFER_TIMEOUT && result != AUDIO_TRANSFER_IO_ERROR) return;

    clip_info_t clip = {0};
    clip_store_pending(&clip);
    g_app.state = LL_STATE_CLIP_PENDING;
    if (result == AUDIO_TRANSFER_TIMEOUT) {
        app_send_event(LL_EVT_UPLOAD_PAUSED, LL_OK, clip.id, audio_transfer_acked(), 0);
        app_refuse(LL_TIMEOUT, clip.id, LL_MODULE_TRANSFER, "Upload paused");
    } else {
        app_refuse(LL_IO_ERROR, clip.id, LL_MODULE_TRANSFER, "Upload failed");
    }
}

/* ---------------- 断线与恢复出厂 ---------------- */

/* 链路失去授权：上传停在已确认处；接收中的留言保留，重连后用 MSG_BEGIN 续传 */
void app_media_link_lost(void)
{
    if (audio_transfer_active()) audio_transfer_stop();
    if (g_app.state == LL_STATE_UPLOADING) g_app.state = LL_STATE_CLIP_PENDING;
    app_stop_receiving();
}

/* 恢复出厂：正在录的片段直接作废，停止播放、接收和上传，短按播放恢复为开 */
void app_media_reset(void)
{
    if (g_app.state == LL_STATE_RECORDING || g_app.state == LL_STATE_FINALIZING) {
        if (!recorder_cancel(2000)) ESP_LOGW(TAG, "recorder did not stop in time");
        indicators_set_recording(false);
        g_app.record_started = false;
        ESP_LOGI(TAG, "clip #%lu being recorded discarded", (unsigned long)g_app.record_clip);
    }
    app_stop_playback(LL_PLAY_END_DELETED);
    g_app.voice_interrupted = false;
    app_stop_receiving();
    audio_transfer_stop();
    app_set_play_enabled(true);
}
