/*
 * BLE OTA 业务编排（配合 components/bsp_ota 与官方 espressif/ble_ota 0x8018 服务）：
 *   - 管控前置条件（车主鉴权会话、电量正常、无未上传录音、分区隔离检查）；
 *   - 汇总后台写 Flash 进度并节流推送 LL_EVT_OTA_PROGRESS (0x91)；
 *   - 处理断线中止、30 秒停滞看门狗、全镜像校验提交与延时安全重启；
 *   - 启动 15 秒健康浸泡自动确认新固件有效，或响应 APP 的 OTA_CONFIRM 确认/手动回滚。
 */
#include "app_priv.h"
#include "bsp_board.h"
#include "esp_log.h"

static const char *TAG = "app_ota";

ll_status_t app_ota_map_err(bsp_ota_err_t err)
{
    switch (err) {
    case BSP_OTA_ERR_NONE:           return LL_OK;
    case BSP_OTA_ERR_INVALID_ARG:
    case BSP_OTA_ERR_BAD_HEADER:
    case BSP_OTA_ERR_SAME_VERSION:   return LL_BAD_ARGUMENT;
    case BSP_OTA_ERR_NO_SPACE:       return LL_NO_SPACE;
    case BSP_OTA_ERR_CRC_MISMATCH:   return LL_CRC_MISMATCH;
    case BSP_OTA_ERR_BAD_OFFSET:     return LL_BAD_OFFSET;
    case BSP_OTA_ERR_ROLLBACK_STATE: return LL_NOT_READY;
    case BSP_OTA_ERR_TIMEOUT:        return LL_TIMEOUT;
    case BSP_OTA_ERR_FLASH_IO:
    default:                         return LL_IO_ERROR;
    }
}

static void ota_lock_set(bool hold)
{
    if (hold == g_app.ota_lock_held) return;
    if (bsp_board()->ota_lock) {
        if (hold) {
            esp32s3_power_lock_acquire(bsp_board()->ota_lock);
        } else {
            esp32s3_power_lock_release(bsp_board()->ota_lock);
        }
    }
    g_app.ota_lock_held = hold;
}

static void exit_ota_mode(void)
{
    ota_lock_set(false);
    indicators_set_ota(false);
    if (g_app.state == LL_STATE_OTA) {
        g_app.state = clip_store_pending(NULL) ? LL_STATE_CLIP_PENDING : LL_STATE_IDLE;
    }
}

void app_ota_send_progress(const bsp_ota_status_t *st)
{
    const ll_status_t status =
        (st->phase == BSP_OTA_PHASE_ERROR) ? app_ota_map_err(st->err) : LL_OK;
    const uint32_t bits =
        ll_ota_progress_bits(st->percent, (ll_ota_phase_t)st->phase, st->next_sector);
    app_send_event(LL_EVT_OTA_PROGRESS, status, st->session_id, st->written_bytes, bits);
}

void app_ota_handle_bsp_event(const bsp_ota_status_t *st)
{
    app_ota_send_progress(st);
    if (st->phase == BSP_OTA_PHASE_ERROR) {
        exit_ota_mode();
        app_refuse(app_ota_map_err(st->err), st->session_id, LL_MODULE_OTA, "OTA failed");
    } else if (st->phase == BSP_OTA_PHASE_RECEIVING) {
        app_set_message("OTA #%lu %u%% (%lu/%lu)", (unsigned long)st->session_id, st->percent,
                        (unsigned long)st->written_bytes, (unsigned long)st->total_bytes);
    }
}

ll_status_t app_ota_cmd_begin(const ll_control_t *c)
{
    if (c->object_id == 0 || c->arg0 == 0 || (c->arg2 & ~LL_OTA_FLAG_STRICT_VER) != 0) {
        return LL_BAD_ARGUMENT;
    }
    if (g_app.ota_reboot_pending) return LL_BUSY;
    if (app_battery_critical()) return LL_LOW_BATTERY;
    /* 保护老人尚未上传的录音片段或正在进行的采集，且不允许嵌套 OTA */
    if (g_app.state != LL_STATE_IDLE || clip_store_pending(NULL)) return LL_BUSY;

    /* 暂停正在进行的留言播放或下行接收，腾出全部带宽与 Flash 通道 */
    if (g_app.play_token != 0) app_stop_playback(LL_PLAY_END_STOPPED);
    app_stop_receiving();

    /* 若当前是刚升级后首次启动，且已成功建立加密车主会话，先确认当前固件有效再允许下一轮升级 */
    if (bsp_ota_is_pending_verify()) {
        if (bsp_ota_confirm_app() != ESP_OK) return LL_IO_ERROR;
    }

    bsp_ota_err_t ota_err = BSP_OTA_ERR_NONE;
    const esp_err_t ret = bsp_ota_begin_session(
        c->object_id, c->arg0, c->arg1, (c->arg2 & LL_OTA_FLAG_STRICT_VER) != 0, &ota_err);
    if (ret != ESP_OK) return app_ota_map_err(ota_err);

    g_app.state = LL_STATE_OTA;
    ota_lock_set(true);
    indicators_set_ota(true);
    app_set_message("OTA #%lu ready (%lu B)", (unsigned long)c->object_id,
                    (unsigned long)c->arg0);
    return LL_OK;
}

ll_status_t app_ota_cmd_commit(const ll_control_t *c)
{
    if (c->object_id == 0) return LL_BAD_ARGUMENT;
    if (g_app.state != LL_STATE_OTA || g_app.ota_reboot_pending) return LL_NOT_FOUND;

    uint32_t delay_ms = c->arg2 ? c->arg2 : APP_OTA_REBOOT_DEFAULT_MS;
    if (delay_ms < APP_OTA_REBOOT_MIN_MS || delay_ms > APP_OTA_REBOOT_MAX_MS) {
        return LL_BAD_ARGUMENT;
    }

    bsp_ota_err_t ota_err = BSP_OTA_ERR_NONE;
    const esp_err_t ret = bsp_ota_commit_session(c->object_id, c->arg0, c->arg1, &ota_err);
    if (ret != ESP_OK) {
        const ll_status_t st = app_ota_map_err(ota_err);
        if (st != LL_BAD_OFFSET) {
            /* CRC32 或镜像校验失败时，无效槽位已被中止，退出 OTA 模式以允许重新发起 */
            exit_ota_mode();
            indicators_notify_fault();
            app_set_message("OTA #%lu verify failed (%d)", (unsigned long)c->object_id, st);
        }
        return st;
    }

    indicators_set_ota(false);
    indicators_notify_success();
    g_app.ota_reboot_pending = true;
    g_app.ota_rollback_pending = false;
    g_app.ota_reboot_at_ms = bsp_time_ms() + delay_ms;
    app_set_message("OTA #%lu committed, reboot in %lums", (unsigned long)c->object_id,
                    (unsigned long)delay_ms);
    return LL_OK;
}

ll_status_t app_ota_cmd_abort(const ll_control_t *c)
{
    if (g_app.ota_reboot_pending) return LL_BUSY;
    bsp_ota_status_t cur;
    bsp_ota_get_status(&cur);
    if (g_app.state != LL_STATE_OTA) return LL_NOT_FOUND;
    if (c->object_id != 0 && c->object_id != cur.session_id) return LL_NOT_FOUND;

    bsp_ota_abort_session(BSP_OTA_ERR_NONE);
    exit_ota_mode();
    app_set_message("OTA #%lu aborted", (unsigned long)cur.session_id);
    return LL_OK;
}

ll_status_t app_ota_cmd_confirm(const ll_control_t *c)
{
    if (c->object_id != 0 || c->arg0 > 1 || c->arg1 != 0 || c->arg2 != 0) {
        return LL_BAD_ARGUMENT;
    }
    if (g_app.state == LL_STATE_OTA || g_app.ota_reboot_pending) return LL_BUSY;

    if (c->arg0 == 1) {
        if (bsp_ota_confirm_app() != ESP_OK) return LL_IO_ERROR;
        app_set_message("Firmware confirmed valid by APP");
        return LL_OK;
    }

    /* arg0 == 0：APP 请求回退到上一有效槽位 */
    if (!bsp_ota_can_rollback()) return LL_NOT_FOUND;
    g_app.ota_reboot_pending = true;
    g_app.ota_rollback_pending = true;
    g_app.ota_reboot_at_ms = bsp_time_ms() + APP_OTA_REBOOT_DEFAULT_MS;
    app_set_message("Rolling back firmware...");
    return LL_OK;
}

void app_ota_abort_if_active(void)
{
    if (g_app.state != LL_STATE_OTA) return;
    bsp_ota_abort_session(BSP_OTA_ERR_NONE);
    exit_ota_mode();
    app_set_message("OTA aborted (link lost / reset)");
}

void app_ota_service(void)
{
    if (!g_app.ota_reboot_pending) return;
    if ((int32_t)(bsp_time_ms() - g_app.ota_reboot_at_ms) < 0) return;

    ota_lock_set(false);
    if (g_app.ota_rollback_pending) {
        g_app.ota_reboot_pending = false;
        g_app.ota_rollback_pending = false;
        if (bsp_ota_rollback_now() != ESP_OK) {
            ESP_LOGE(TAG, "rollback execution failed");
        }
        return;
    }
    ESP_LOGI(TAG, "restarting into newly committed OTA firmware");
    esp32s3_power_restart();
}

void app_ota_tick(void)
{
    /* 1. 升级后首次启动健康浸泡自检：各模块与 NimBLE 稳定运行满 15 秒自动确认有效，防止手机不在身边时误回滚 */
    if (bsp_ota_is_pending_verify() && g_app.state != LL_STATE_FAULT &&
        ble_service_host_synced() && bsp_time_s() >= APP_OTA_CONFIRM_SOAK_S) {
        if (bsp_ota_confirm_app() == ESP_OK) {
            app_set_message("Post-OTA self-test passed, fw valid");
        }
    }

    /* 2. 传输停滞保护：超过 30 秒没有任何扇区进展则自动中止，恢复挂坠正常按键与语音功能 */
    if (g_app.state == LL_STATE_OTA && !g_app.ota_reboot_pending) {
        const uint32_t idle_ms = bsp_time_ms() - bsp_ota_last_active_ms();
        if (idle_ms >= APP_OTA_IDLE_TIMEOUT_S * 1000u) {
            bsp_ota_status_t st;
            bsp_ota_abort_session(BSP_OTA_ERR_TIMEOUT);
            bsp_ota_get_status(&st);
            exit_ota_mode();
            app_ota_send_progress(&st);
            app_refuse(LL_TIMEOUT, st.session_id, LL_MODULE_OTA, "OTA timeout");
        }
    }
}
