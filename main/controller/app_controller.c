/*
 * 业务控制器主体：控制器任务、事件分发、按键入口、链路变化、恢复出厂、启动顺序。
 *
 * 其他任务（按键、BLE、录音、播放、控制台）只通过 s_queue 投递事件；控制器任务串行处理，
 * 每 10 ms 还会跑一遍各项服务（下行接收、HELLO 重发、发件箱、上传）。
 * 控制器任务登记在任务看门狗里：卡住超过 CONFIG_ESP_TASK_WDT_TIMEOUT_S 秒芯片重启（sdkconfig.defaults）。
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "app_priv.h"
#include "bsp_board.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define EVENT_QUEUE_LEN         16
#define TICK_MS                 10
#define SNAPSHOT_PERIOD_MS      100
#define NVS_NAMESPACE           "ll_app"

typedef enum {
    APP_EVT_BUTTON,
    APP_EVT_LINK,
    APP_EVT_CONTROL,
    APP_EVT_RECORDER,
    APP_EVT_PLAYER,
    APP_EVT_OTA,
    APP_EVT_TEST_REPORT,
    APP_EVT_TEST_INPUT,
    APP_EVT_RX_WAKE,        /* 收到下行数据包：只为尽快唤醒控制器 */
    APP_EVT_FACTORY_RESET,
    APP_EVT_FACTORY_SLEEP,  /* 恢复出厂并深睡（出货指令） */
    APP_EVT_DEBUG_TONE,
    APP_EVT_DEBUG_INBOX,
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
        bsp_ota_status_t ota;
        hw_test_report_t test_report;
        struct {
            uint32_t pressed, changed, edges;
        } test_input;
        uint32_t value;
    };
} app_event_t;

static const char *TAG = "app";

app_ctx_t g_app = {.state = LL_STATE_BOOT, .play_enabled = true};

static QueueHandle_t s_queue;
static SemaphoreHandle_t s_snapshot_lock;
static app_snapshot_t s_snapshot;

/* ---------------- 公共小工具 ---------------- */

void app_set_message(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(g_app.message, sizeof(g_app.message), format, args);
    va_end(args);
    ESP_LOGI(TAG, "%s", g_app.message);
}

static bool post(const app_event_t *event, uint32_t wait_ms)
{
    return xQueueSend(s_queue, event, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
}

/* ---------------- 按键 ---------------- */

static void do_factory_reset(bool sleep_after);

/* 静默模式：不广播、不连接、灯灭，芯片照常运行（不依赖深度睡眠）。两键按住 5 秒后松开进入，
 * 未绑定时配对窗口到期也会进入；任一键唤醒。只在内存里，重启后恢复正常。
 * 目前屏蔽（APP_QUIET_MODE_ENABLED = 0），代码保留以便恢复 */
static bool s_quiet;
static bool s_swallow_voice;    /* 唤醒用的那一次按键2：它的长按/松开事件不再触发功能 */

static void set_quiet(bool on)
{
    s_quiet = on;
    indicators_set_quiet(on);
    ble_service_set_quiet(on);
    if (on) {
        indicators_set_rainbow(false, 0);   /* 彩虹测试优先级更高，静默时关掉 */
        app_set_message("Quiet mode: press any key to wake");
        return;
    }
    if (g_app.audio_ok) player_wake_chime();    /* 唤醒提示音：这一次按键只用来唤醒 */
    ble_link_state_t link;
    ble_service_get_state(&link);
    if (link.has_owner) {
        app_set_message("Awake");
    } else {
        ble_service_open_pairing_window(APP_PAIRING_WINDOW_S);
        app_set_message("Awake: pairing open for %ds", APP_PAIRING_WINDOW_S);
    }
}

static void handle_hello_press(void)
{
    /* 黄灯呼吸时按 HELLO 键是“确认收到家人问候”，不再发 HELLO；
     * 暂停期灯是灭的，老人看不到提示，此时按键照常发 HELLO */
    if (app_family_lit()) {
        app_family_finish(LL_HELLO_CONFIRMED);
        return;
    }
    battery_status_t battery;
    battery_get(&battery);
    hello_record_t record;
    const esp_err_t ret = event_store_add(bsp_time_ms(), battery.mv, &record);
    if (ret != ESP_OK) {
        /* 队列满或 ID 用尽：拒绝新事件，不覆盖旧事件 */
        app_refuse(ret == ESP_ERR_NO_MEM || ret == ESP_ERR_INVALID_SIZE ? LL_NO_SPACE
                                                                         : LL_IO_ERROR,
                   0, LL_MODULE_EVENT_STORE, "HELLO refused");
        return;
    }
    /* 已连接时由 app_hello_service() 在下一个节拍发出，未连接则留到重连后补发 */
    app_set_message("HELLO #%lu saved", (unsigned long)record.id);
}

static void handle_button(button_event_t event, int64_t time_us)
{
    static const char *const names[] = {
        [BUTTON_EVT_HELLO_PRESS] = "HELLO key pressed",
        [BUTTON_EVT_VOICE_DOWN] = "VOICE key down",
        [BUTTON_EVT_VOICE_SHORT] = "VOICE short press",
        [BUTTON_EVT_VOICE_LONG] = "VOICE long press",
        [BUTTON_EVT_VOICE_RELEASE] = "VOICE key released",
        [BUTTON_EVT_FACTORY_RESET] = "Both keys held 8s",
        [BUTTON_EVT_QUIET_ARMED] = "Both keys held 5s",
        [BUTTON_EVT_QUIET] = "Both keys released after 5s",
    };
    ESP_LOGI(TAG, "%s", names[event]);

    /* 生产测试模式：按键只由测试上报（TEST_INPUT），不触发任何业务 */
    if (app_test_active()) return;

    /* 静默模式屏蔽时：两键按住 5 秒既不亮红灯也不进入静默（按满 8 秒仍是恢复出厂） */
    if (!APP_QUIET_MODE_ENABLED &&
        (event == BUTTON_EVT_QUIET_ARMED || event == BUTTON_EVT_QUIET)) {
        return;
    }

    /* 正在录音时两键组合不进入静默：录音照常进行，按键2松开照常结束录音 */
    const bool recording = g_app.state == LL_STATE_RECORDING;

    /* 红灯提示只在“按满 5 秒、还没松开”期间亮；之后的任何按键事件都把它关掉 */
    indicators_set_quiet_armed(event == BUTTON_EVT_QUIET_ARMED && !recording);
    if (event == BUTTON_EVT_QUIET_ARMED) return;

    /* 按键2的一次按下如果只用来唤醒或进入静默，它后续的长按/松开事件不再触发功能 */
    if (event == BUTTON_EVT_VOICE_DOWN) {
        s_swallow_voice = s_quiet;
    } else if (s_swallow_voice && (event == BUTTON_EVT_VOICE_SHORT || event == BUTTON_EVT_VOICE_LONG ||
                                   event == BUTTON_EVT_VOICE_RELEASE)) {
        if (event != BUTTON_EVT_VOICE_LONG) s_swallow_voice = false;
        return;
    }
    /* 静默中：任何按键都只用来唤醒，这一次按键不再触发别的功能（恢复出厂除外） */
    if (s_quiet && event != BUTTON_EVT_FACTORY_RESET) {
        set_quiet(false);
        return;
    }
    if (event == BUTTON_EVT_QUIET) {
        if (recording) return;
        s_swallow_voice = true;     /* 按键2先按住再组合时，它的松开事件随后才到 */
        set_quiet(true);
        return;
    }

    /* 未绑定（配对广播态）时没有主人，问候和录音都没人收：按键只用于唤醒和恢复出厂 */
    ble_link_state_t link;
    ble_service_get_state(&link);
    if (!link.has_owner && event != BUTTON_EVT_FACTORY_RESET) {
        app_set_message("Not paired: open the app to pair");
        return;
    }

    switch (event) {
    case BUTTON_EVT_HELLO_PRESS:    handle_hello_press(); break;
    case BUTTON_EVT_VOICE_DOWN:     app_voice_down(); break;
    case BUTTON_EVT_VOICE_SHORT:    app_voice_short(); break;
    case BUTTON_EVT_VOICE_LONG:     app_voice_long(); break;
    case BUTTON_EVT_VOICE_RELEASE:  app_voice_release(time_us); break;
    case BUTTON_EVT_FACTORY_RESET:  do_factory_reset(false); break;
    case BUTTON_EVT_QUIET_ARMED:
    case BUTTON_EVT_QUIET:          break;      /* 上面已处理 */
    }
}

/* ---------------- 链路与生命周期 ---------------- */

static void handle_link_changed(void)
{
    ble_link_state_t link;
    ble_service_get_state(&link);
    indicators_set_connected(link.connected);
    indicators_set_pairing(link.pairing_remaining_s > 0);
    /* 每个新连接都先经过“未授权”阶段，所以这里也覆盖了重连时的会话复位 */
    if (!link.authorized) {
        app_test_link_lost();
        app_ota_abort_if_active();
        app_session_reset();
        app_media_link_lost();
    }
}

/* 恢复出厂。sleep_after = true（出货指令：串口 ship、BLE TEST_MODE arg0=2）：随后深睡，
 * 任一按键唤醒；false（两键 8 秒、调试命令 reset）：重启。两种情况重新启动后都是未绑定，直接开放配对。
 * 挂坠只在这里进入深睡 */
static void do_factory_reset(bool sleep_after)
{
    app_ota_abort_if_active();
    app_media_reset();
    event_store_clear();
    clip_store_reset();
    inbox_store_reset();
    recorder_request_erase();
    app_family_reset();
    indicators_set_rainbow(false, 0);
    indicators_set_quiet(false);    /* 静默中恢复出厂：让下面的红色闪烁可见 */
    app_notify_factory_reset();     /* 数据已清空，趁连接还在告诉 APP */
    ble_service_unbind();
    app_session_reset();
    app_media_link_lost();
    g_app.state = LL_STATE_IDLE;
    app_set_message("Factory reset done");
    indicators_notify_fault();
    bsp_delay_ms(700);              /* 让红色闪烁和日志可见 */
    if (sleep_after) {
        /* WS2812 会一直保持最后的颜色：先让灯效任务（50 ms 一拍）刷成全灭再睡 */
        indicators_set_quiet(true);
        bsp_delay_ms(120);
        esp_task_wdt_reset();       /* 睡前还要等按键松开（最长 5 秒） */
        ESP_LOGW(TAG, "factory reset done, deep sleep until a key press");
        bsp_board_deep_sleep("FACTORY RESET + SLEEP");
    }
    ESP_LOGW(TAG, "factory reset done, restarting");
    esp32s3_power_restart();
}

/* 未绑定且配对窗口已结束：静默模式开启时进入静默（任一键唤醒后重新开放配对），
 * 屏蔽时直接重开配对窗口。这里不睡眠：睡眠只由“恢复出厂并睡眠”指令进入 */
static void pairing_timeout_service(void)
{
    ble_link_state_t link;
    ble_service_get_state(&link);
    if (s_quiet || link.has_owner || link.pairing_remaining_s > 0) return;
    if (APP_QUIET_MODE_ENABLED) {
        ESP_LOGI(TAG, "pairing window over without a bond, going quiet");
        set_quiet(true);
        return;
    }
    ble_service_open_pairing_window(APP_PAIRING_WINDOW_S);
    app_set_message("Pairing reopened for %ds", APP_PAIRING_WINDOW_S);
}

/* ---------------- 状态快照 ---------------- */

static void update_snapshot(void)
{
    app_snapshot_t snapshot = {.state = g_app.state};
    ble_service_get_state(&snapshot.link);
    snapshot.ready = app_link_ready(&snapshot.link);
    battery_get(&snapshot.battery);
    snapshot.hello_pending = (uint32_t)event_store_count();
    snapshot.has_clip = clip_store_pending(&snapshot.clip);
    snapshot.upload_acked = audio_transfer_acked();
    snapshot.play_enabled = g_app.play_enabled;
    inbox_msg_t messages[INBOX_MAX_MSGS];
    snapshot.inbox_count = (uint8_t)inbox_store_list(messages, INBOX_MAX_MSGS);
    snapshot.inbox_unplayed = inbox_store_queued_count();
    snapshot.playing_msg = g_app.play_token ? g_app.play_msg : 0;
    if (rx_transfer_active()) {
        snapshot.rx_msg = rx_transfer_msg_id();
        snapshot.rx_received = rx_transfer_received();
        snapshot.rx_size = rx_transfer_size();
    }
    snapshot.family_hello = g_app.family.id != 0;
    snapshot.family_hello_lit = app_family_lit();
    snapshot.family_hello_s = g_app.family.pending_s;
    bsp_ota_status_t ota_st;
    bsp_ota_get_status(&ota_st);
    snapshot.ota_session = ota_st.session_id;
    snapshot.ota_written = ota_st.written_bytes;
    snapshot.ota_total = ota_st.total_bytes;
    snapshot.ota_percent = ota_st.percent;
    snapshot.ota_pending_verify = ota_st.pending_verify;
    memcpy(snapshot.message, g_app.message, sizeof(snapshot.message));

    xSemaphoreTake(s_snapshot_lock, portMAX_DELAY);
    s_snapshot = snapshot;
    xSemaphoreGive(s_snapshot_lock);
}

/* ---------------- 控制器任务 ---------------- */

static void dispatch(const app_event_t *event)
{
    switch (event->type) {
    case APP_EVT_BUTTON:        handle_button(event->button.event, event->button.time_us); break;
    case APP_EVT_LINK:          handle_link_changed(); break;
    case APP_EVT_CONTROL:       app_handle_control(event->frame); break;
    case APP_EVT_RECORDER:      app_handle_recorder(&event->recorder); break;
    case APP_EVT_PLAYER:        app_handle_player(&event->player); break;
    case APP_EVT_OTA:           app_ota_handle_bsp_event(&event->ota); break;
    case APP_EVT_TEST_REPORT:   app_test_handle_report(&event->test_report); break;
    case APP_EVT_TEST_INPUT:
        app_test_handle_input(event->test_input.pressed, event->test_input.changed,
                              event->test_input.edges);
        break;
    case APP_EVT_RX_WAKE:       break;      /* 下面的 app_rx_service() 会处理数据包 */
    case APP_EVT_FACTORY_RESET: do_factory_reset(false); break;
    case APP_EVT_FACTORY_SLEEP: do_factory_reset(true); break;
    case APP_EVT_DEBUG_TONE:    app_debug_add_tone(event->value); break;
    case APP_EVT_DEBUG_INBOX:   app_debug_list_inbox(); break;
    case APP_EVT_DEBUG_FAMILY:
        app_family_advance(event->value);
        app_set_message("Family hello timer +%lus", (unsigned long)event->value);
        break;
    }
}

static void controller_task(void *arg)
{
    /* 业务状态只由本任务修改，它卡死挂坠就失去响应：登记到任务看门狗，超时重启 */
    if (esp_task_wdt_add(NULL) != ESP_OK) ESP_LOGW(TAG, "controller not watched by task WDT");
    TickType_t last_second = xTaskGetTickCount();
    TickType_t last_snapshot = last_second;
    handle_link_changed();
    update_snapshot();

    for (;;) {
        esp_task_wdt_reset();
        app_event_t event;
        if (xQueueReceive(s_queue, &event, pdMS_TO_TICKS(TICK_MS)) == pdTRUE) dispatch(&event);

        /* 每个节拍：先收下行数据，再发事件，最后用剩余带宽上传音频 */
        app_rx_service();
        app_hello_service();
        app_family_result_service();
        app_playlist_service();
        app_outbox_pump();
        app_ota_service();
        app_upload_service();
        /* 录音、上传、播放、OTA 刷写期间的电池读数是带载电压，不参与分级，结束后补测（规范第 11 节） */
        battery_set_load(BATTERY_LOAD_AUDIO,
                         g_app.state == LL_STATE_RECORDING || g_app.state == LL_STATE_FINALIZING ||
                             g_app.state == LL_STATE_UPLOADING || g_app.state == LL_STATE_OTA ||
                             player_active());

        const TickType_t now = xTaskGetTickCount();
        if (now - last_second >= pdMS_TO_TICKS(1000)) {
            last_second = now;
            ble_service_tick();
            pairing_timeout_service();
            app_family_tick();
            app_ota_tick();
            app_test_tick();
            handle_link_changed();      /* 兜底：链路事件丢了也能在 1 秒内同步 */
        }
        if (now - last_snapshot >= pdMS_TO_TICKS(SNAPSHOT_PERIOD_MS)) {
            last_snapshot = now;
            update_snapshot();
        }
    }
}

/* ---------------- 其他任务投递事件的入口（运行在调用方任务里，只做入队）---------------- */

static void on_button(button_event_t event, int64_t time_us)
{
    const app_event_t app_event = {
        .type = APP_EVT_BUTTON,
        .button = {.event = event, .time_us = time_us},
    };
    if (!post(&app_event, 50)) ESP_LOGW(TAG, "queue full, button event lost");
}

static void on_link_changed(void)
{
    const app_event_t event = {.type = APP_EVT_LINK};
    post(&event, 0);        /* 丢了也没关系，控制器每秒会重新查询一次 */
}

static bool on_control(const uint8_t *frame)
{
    app_event_t event = {.type = APP_EVT_CONTROL};
    memcpy(event.frame, frame, LL_FRAME_LEN);
    return post(&event, 0);     /* 不在 BLE 回调里等待 */
}

static bool on_rx_audio(const uint8_t *data, size_t len)
{
    if (!rx_transfer_push(data, len)) return false;
    /* 队列里已经有事件时控制器马上会醒，不必再投递，避免占满事件队列 */
    if (uxQueueMessagesWaiting(s_queue) == 0) {
        const app_event_t event = {.type = APP_EVT_RX_WAKE};
        post(&event, 0);
    }
    return true;
}

static void on_recorder(const recorder_event_t *recorder_event)
{
    app_event_t event = {.type = APP_EVT_RECORDER, .recorder = *recorder_event};
    if (!post(&event, 200)) ESP_LOGE(TAG, "queue full, recorder event lost");
}

static void on_player(const player_finished_t *finished)
{
    app_event_t event = {.type = APP_EVT_PLAYER, .player = *finished};
    if (!post(&event, 200)) ESP_LOGE(TAG, "queue full, player event lost");
}

static void on_test_report(const hw_test_report_t *report)
{
    app_event_t event = {.type = APP_EVT_TEST_REPORT, .test_report = *report};
    if (!post(&event, 200)) ESP_LOGE(TAG, "queue full, test report lost");
}

static void on_test_input(uint32_t pressed, uint32_t changed, uint32_t edges)
{
    app_event_t event = {
        .type = APP_EVT_TEST_INPUT,
        .test_input = {.pressed = pressed, .changed = changed, .edges = edges},
    };
    if (!post(&event, 50)) ESP_LOGW(TAG, "queue full, test key event lost");
}

static void on_ota_event(const bsp_ota_status_t *ota_status)
{
    app_event_t event = {.type = APP_EVT_OTA, .ota = *ota_status};
    if (!post(&event, 50)) ESP_LOGW(TAG, "queue full, OTA progress event dropped");
}

/* ---------------- 启动 ---------------- */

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

    /* 绑定生命周期：未绑定时一律开放配对（上电、复位，或从睡眠被按键唤醒）。
     * 挂坠只在“恢复出厂并睡眠”指令后深睡，见 do_factory_reset() */
    const bool bound = ble_service_is_bound();
    const bool woken_by_key = bsp_board_woken_by_key();

    /* 1. 存储：控制器自己的设置、问候队列、录音槽、收件箱 */
    esp_err_t ret = esp32s3_nvs_open(NVS_NAMESPACE, &g_app.nvs);
    if (ret == ESP_OK) ret = event_store_init();
    if (ret == ESP_OK) ret = clip_store_init();
    if (ret == ESP_OK) ret = inbox_store_init();
    if (ret == ESP_OK) ret = rx_transfer_init();
    if (ret == ESP_OK) ret = indicators_init();
    if (ret != ESP_OK) return ret;
    app_load_play_enabled();
    app_family_load();

    /* 2. 电池：采样失败不影响其余功能，电量按“未知”上报 */
    if (battery_init() != ESP_OK) ESP_LOGW(TAG, "battery monitor unavailable");

    /* 3. 音频：麦克风和喇叭不可用时仍可打招呼和收留言，录音和播放请求会被拒绝 */
    ret = bsp_board_audio_init();
    if (ret == ESP_OK) ret = recorder_init(on_recorder);
    if (ret == ESP_OK) ret = player_init(on_player);
    g_app.audio_ok = (ret == ESP_OK);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "audio unavailable: %s", esp_err_to_name(ret));
        indicators_notify_fault();
    }
    /* 从睡眠被按键唤醒：响唤醒提示音。按键任务最后才启动、以当时的按键状态为起点，
     * 所以唤醒用的这一次按键不会再触发别的功能 */
    if (g_app.audio_ok && woken_by_key) {
        ESP_LOGI(TAG, "woken by key");
        player_wake_chime();
    }

    /* 生产测试层：平时阻塞，只在 TEST_MODE 后工作；失败不影响业务 */
    const hw_test_callbacks_t test_callbacks = {
        .on_report = on_test_report,
        .on_input = on_test_input,
    };
    if (hw_test_init(&test_callbacks) != ESP_OK) ESP_LOGW(TAG, "production test unavailable");

    /* 4. BLE 与官方 BLE OTA 服务（0x8018，复用同一加密鉴权连接） */
    const bsp_ota_config_t ota_cfg = {
        .writer_task_stack = APP_TASK_OTA_STACK,
        .writer_task_prio = APP_TASK_OTA_PRIO,
        .is_authorized = ble_service_is_conn_authorized,
        .on_event = on_ota_event,
    };
    ret = bsp_ota_init(&ota_cfg);
    if (ret != ESP_OK) return ret;

    const ble_service_callbacks_t callbacks = {
        .on_link_changed = on_link_changed,
        .on_control = on_control,
        .on_rx_audio = on_rx_audio,
    };
    const ble_service_info_t info = {
        .fw_version = APP_FW_VERSION,
        .hw_name = BOARD_HW_NAME,
        .inbox_capacity = inbox_store_capacity(),
        .inbox_max_msgs = INBOX_MAX_MSGS,
    };
    ret = ble_service_init(&callbacks, &info);
    if (ret != ESP_OK) return ret;
    if (!bound) {
        /* 按键唤醒：开放配对广播，单次 2 分钟 */
        ble_service_open_pairing_window(APP_PAIRING_WINDOW_S);
        app_set_message("Pairing open for %ds", APP_PAIRING_WINDOW_S);
    }

    /* 上电时留下的接收中留言保留，等 APP 重连后续传 */
    g_app.state = clip_store_pending(NULL) ? LL_STATE_CLIP_PENDING : LL_STATE_IDLE;
    if (bound) app_set_message("%s ready", ble_service_device_name());

    /* 5. 控制器任务，最后才接按键：按键事件需要控制器已就绪 */
    if (xTaskCreate(controller_task, "app_ctrl", APP_TASK_CONTROLLER_STACK, NULL,
                    APP_TASK_CONTROLLER_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return buttons_init(on_button);
}

/* ---------------- 对外接口 ---------------- */

void app_controller_get_snapshot(app_snapshot_t *out)
{
    xSemaphoreTake(s_snapshot_lock, portMAX_DELAY);
    *out = s_snapshot;
    xSemaphoreGive(s_snapshot_lock);
}

void app_controller_factory_reset(void)
{
    const app_event_t event = {.type = APP_EVT_FACTORY_RESET};
    post(&event, 100);
}

void app_controller_factory_reset_sleep(void)
{
    const app_event_t event = {.type = APP_EVT_FACTORY_SLEEP};
    post(&event, 100);
}

void app_controller_debug_add_tone(uint32_t duration_ms)
{
    const app_event_t event = {.type = APP_EVT_DEBUG_TONE, .value = duration_ms};
    post(&event, 100);
}

void app_controller_debug_advance_family_hello(uint32_t seconds)
{
    const app_event_t event = {.type = APP_EVT_DEBUG_FAMILY, .value = seconds};
    post(&event, 100);
}

void app_controller_debug_list_inbox(void)
{
    const app_event_t event = {.type = APP_EVT_DEBUG_INBOX};
    post(&event, 100);
}
