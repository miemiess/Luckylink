/*
 * 生产测试模式（Docs/生产测试.md）：TEST_MODE / TEST_RUN / TEST_STOP 命令和 TEST_REPORT / TEST_INPUT 事件。
 *
 * 测试模式下：
 *   - 按键不触发问候、录音、播放和恢复出厂，按键变化改为 TEST_INPUT 上报；
 *   - 指示灯由测试接管（业务灯效暂停）；
 *   - 会开始录音上传、下行接收、家人问候、OTA 的命令回 BUSY，查询类命令照常；
 *   - 断线、或 APP_TEST_IDLE_TIMEOUT_S 内没有测试命令，自动退出。
 * 只有已授权（绑定的所有者）且完成握手的连接能进入；生产线先配对，测完用 TEST_MODE 2 退出并恢复出厂。
 */
#include "app_priv.h"
#include "esp_log.h"

static const char *TAG = "app_test";

static bool s_test_mode;
static uint32_t s_last_cmd_s;

bool app_test_active(void)
{
    return s_test_mode;
}

static void touch(void)
{
    s_last_cmd_s = bsp_time_s();
}

static void leave(const char *why)
{
    if (!s_test_mode) return;
    hw_test_set_active(false);
    s_test_mode = false;
    app_set_message("Test mode OFF (%s)", why);
}

bool app_test_blocks(uint8_t opcode)
{
    switch (opcode) {
    case LL_OP_START_UPLOAD:
    case LL_OP_APP_HELLO:
    case LL_OP_MSG_BEGIN:
    case LL_OP_OTA_BEGIN:
    case LL_OP_OTA_COMMIT:
    case LL_OP_OTA_CONFIRM:
        return s_test_mode;
    default:
        return false;
    }
}

static ll_status_t enter(void)
{
    if (s_test_mode) {
        touch();
        return LL_OK;
    }
    /* 录音、上传、播放、下行接收、OTA 进行中都不能进入：测试要独占麦克风、喇叭和 Flash */
    const bool idle = g_app.state == LL_STATE_IDLE || g_app.state == LL_STATE_CLIP_PENDING;
    if (!idle || g_app.play_token != 0 || player_active() || rx_transfer_active()) return LL_BUSY;
    hw_test_set_active(true);
    s_test_mode = true;
    touch();
    app_set_message("Test mode ON");
    return LL_OK;
}

ll_status_t app_test_cmd_mode(const ll_control_t *c)
{
    switch (c->arg0) {
    case LL_TEST_MODE_ENTER:
        if (c->arg1 != 0 || c->arg2 != 0) return LL_BAD_ARGUMENT;
        return enter();
    case LL_TEST_MODE_EXIT:
    case LL_TEST_MODE_EXIT_RESET: {
        if (c->arg1 > 2) return LL_BAD_ARGUMENT;
        /* 远程恢复出厂只在测试模式里允许 */
        if (c->arg0 == LL_TEST_MODE_EXIT_RESET && !s_test_mode) return LL_NOT_READY;
        leave("APP");
        if (c->arg1 != 0 && hw_test_save_result(c->object_id, c->arg1, c->arg2) != ESP_OK) {
            return LL_IO_ERROR;
        }
        if (c->arg0 == LL_TEST_MODE_EXIT_RESET) {
            /* 生产测试结束、装箱：恢复出厂并睡眠，用户按任一键唤醒后配对 */
            ESP_LOGW(TAG, "production test finished, factory reset + sleep requested");
            app_controller_factory_reset_sleep();   /* 排在本条应答之后执行 */
        }
        return LL_OK;
    }
    default:
        return LL_BAD_ARGUMENT;
    }
}

ll_status_t app_test_cmd_run(const ll_control_t *c)
{
    if (!s_test_mode) return LL_NOT_READY;
    touch();
    if (c->object_id == 0 || c->object_id > LL_TEST_ITEM_MAX) return LL_BAD_ARGUMENT;
    return hw_test_run((uint8_t)c->object_id, c->arg0, c->arg1, c->arg2);
}

ll_status_t app_test_cmd_stop(void)
{
    if (!s_test_mode) return LL_NOT_READY;
    touch();
    hw_test_stop();
    return LL_OK;
}

void app_test_handle_report(const hw_test_report_t *report)
{
    if (!s_test_mode) return;
    if (report->count == 0) {
        app_send_event(LL_EVT_TEST_REPORT, (ll_status_t)report->status,
                       ll_test_report_obj(report->item, 0, true), 0, 0);
        return;
    }
    for (uint8_t i = 0; i < report->count; ++i) {
        app_send_event(LL_EVT_TEST_REPORT, (ll_status_t)report->status,
                       ll_test_report_obj(report->item, i, i + 1 == report->count),
                       report->field[i][0], report->field[i][1]);
    }
}

void app_test_handle_input(uint32_t pressed, uint32_t changed, uint32_t edges)
{
    if (!s_test_mode) return;
    app_send_event(LL_EVT_TEST_INPUT, LL_OK, pressed, changed, edges);
}

void app_test_link_lost(void)
{
    leave("link lost");
}

void app_test_tick(void)
{
    if (s_test_mode && bsp_time_s() - s_last_cmd_s >= APP_TEST_IDLE_TIMEOUT_S) leave("idle timeout");
}
