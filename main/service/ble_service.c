#include "ble_service.h"

#include <stdio.h>
#include <string.h>
#include "bsp_board.h"
#include "esp32s3_nvs.h"
#include "bsp_time.h"
#include "esp_log.h"
#include "esp_random.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "ll_protocol.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

/* b7e1000N-6c75-4c6b-9a21-4c75636b794c，NimBLE 要求按小端字节序填写 */
#define LL_UUID128(n)                                                               \
    BLE_UUID128_INIT(0x4c, 0x79, 0x6b, 0x63, 0x75, 0x4c, 0x21, 0x9a, 0x6b, 0x4c, 0x75, \
                     0x6c, (n), 0x00, 0xe1, 0xb7)

#define NVS_NAMESPACE           "ll_ble"
#define KEY_DEVICE_ID           "device_id"
#define KEY_OWNER               "owner"

/* 连接后这么久还没有完成授权就断开，避免陌生设备占住唯一的连接 */
#define UNAUTHORIZED_TIMEOUT_S  30

static const char *TAG = "ble_service";

static const ble_uuid128_t s_service_uuid = LL_UUID128(0x00);
static const ble_uuid128_t s_control_uuid = LL_UUID128(0x01);
static const ble_uuid128_t s_event_uuid = LL_UUID128(0x02);
static const ble_uuid128_t s_audio_uuid = LL_UUID128(0x03);
static const ble_uuid128_t s_info_uuid = LL_UUID128(0x04);
static const ble_uuid128_t s_rx_audio_uuid = LL_UUID128(0x05);

static ble_service_callbacks_t s_callbacks;
static ble_service_info_t s_info;
static char s_name[20];
static uint8_t s_device_id[BLE_SERVICE_DEVICE_ID_LEN];
static nvs_handle_t s_nvs;

static uint8_t s_own_addr_type;
static volatile bool s_host_synced;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_authorized;
static volatile bool s_event_subscribed;
static volatile bool s_audio_subscribed;
static uint16_t s_event_handle;
static uint16_t s_audio_handle;

static ble_addr_t s_owner;
static volatile bool s_has_owner;
static volatile uint32_t s_pairing_deadline_s;  /* uptime 秒，0 表示窗口关闭 */
static volatile uint32_t s_connect_time_s;
static volatile bool s_quiet;                   /* 静默模式：不广播，也不接受连接 */

void ble_store_config_init(void);

static int gap_event(struct ble_gap_event *event, void *arg);

static bool pairing_window_open(void)
{
    const uint32_t deadline = s_pairing_deadline_s;
    return deadline != 0 && bsp_time_s() < deadline;
}

static void notify_link_changed(void)
{
    if (s_callbacks.on_link_changed) s_callbacks.on_link_changed();
}

/* ---------------- GATT ---------------- */

static int control_access(uint16_t conn_handle, uint16_t attr_handle,
                          struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    /* 长度不对直接回 ATT 错误，不去读越界的数据 */
    if (OS_MBUF_PKTLEN(ctxt->om) != LL_FRAME_LEN) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (conn_handle != s_conn || !s_authorized) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;

    uint8_t frame[LL_FRAME_LEN];
    if (ble_hs_mbuf_to_flat(ctxt->om, frame, sizeof(frame), NULL) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (!s_callbacks.on_control || !s_callbacks.on_control(frame)) {
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return 0;
}

/* 下行留言数据：Write Without Response，可靠性由 RX_ACK 保证 */
static int rx_audio_access(uint16_t conn_handle, uint16_t attr_handle,
                           struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len < LL_AUDIO_HEADER_LEN + 2 || len > LL_NOTIFY_MAX_LEN) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    if (conn_handle != s_conn || !s_authorized) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;

    uint8_t packet[LL_NOTIFY_MAX_LEN];
    if (ble_hs_mbuf_to_flat(ctxt->om, packet, sizeof(packet), NULL) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (!s_callbacks.on_rx_audio || !s_callbacks.on_rx_audio(packet, len)) {
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return 0;
}

static int info_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_UNLIKELY;

    char id_hex[BLE_SERVICE_DEVICE_ID_HEX_SIZE];
    ble_service_get_device_id_hex(id_hex);
    bsp_ota_diag_t ota_diag;
    bsp_ota_get_diag(&ota_diag);
    char json[512];
    const int len = snprintf(
        json, sizeof(json),
        "{\"protocol\":%d,\"device_id\":\"%s\",\"fw\":\"%s\",\"hw\":\"%s\","
        "\"audio\":{\"codec\":%d,\"rate\":%d,\"channels\":1,\"bits\":16,\"max_ms\":%d},"
        "\"charging\":\"unknown\",\"rx_audio\":true,"
        "\"inbox\":{\"capacity_bytes\":%lu,\"max_msgs\":%d,\"max_ms\":%d},"
        "\"ota\":{\"service\":\"0x8018\",\"max_bytes\":%lu,\"sector_bytes\":%u,"
        "\"running\":\"%s\",\"pending_verify\":%s,\"can_rollback\":%s}}",
        LL_PROTOCOL_VERSION, id_hex, s_info.fw_version, s_info.hw_name, LL_AUDIO_CODEC_PCM16,
        LL_AUDIO_SAMPLE_RATE, LL_AUDIO_MAX_MS, (unsigned long)s_info.inbox_capacity,
        (int)s_info.inbox_max_msgs, LL_AUDIO_MAX_MS, (unsigned long)ota_diag.target_size,
        (unsigned)BSP_OTA_SECTOR_SIZE, ota_diag.running_label,
        ota_diag.pending_verify ? "true" : "false",
        ota_diag.rollback_possible ? "true" : "false");
    if (len <= 0 || len >= (int)sizeof(json)) return BLE_ATT_ERR_UNLIKELY;
    return os_mbuf_append(ctxt->om, json, (uint16_t)len) == 0 ? 0
                                                              : BLE_ATT_ERR_INSUFFICIENT_RES;
}

/* EVENT / AUDIO 只有通知，没有可读写的值 */
static int notify_only_access(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

static const struct ble_gatt_svc_def s_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_service_uuid.u,
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {
                    .uuid = &s_control_uuid.u,
                    .access_cb = control_access,
                    .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
                },
                {
                    .uuid = &s_event_uuid.u,
                    .access_cb = notify_only_access,
                    .flags = BLE_GATT_CHR_F_NOTIFY,
                    .val_handle = &s_event_handle,
                },
                {
                    .uuid = &s_audio_uuid.u,
                    .access_cb = notify_only_access,
                    .flags = BLE_GATT_CHR_F_NOTIFY,
                    .val_handle = &s_audio_handle,
                },
                {
                    .uuid = &s_info_uuid.u,
                    .access_cb = info_access,
                    .flags = BLE_GATT_CHR_F_READ,
                },
                {
                    .uuid = &s_rx_audio_uuid.u,
                    .access_cb = rx_audio_access,
                    .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE |
                             BLE_GATT_CHR_F_WRITE_ENC,
                },
                {0},
            },
    },
    {0},
};

/* ---------------- GAP ---------------- */

static void start_advertising(void)
{
    /* 只支持一个连接：已连接时不广播，断开后再恢复；静默模式下不广播 */
    if (s_quiet || s_conn != BLE_HS_CONN_HANDLE_NONE || ble_gap_adv_active()) return;

    /* 广播包：flags + 128 位服务 UUID；名称放扫描响应，避免超过 31 字节 */
    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &s_service_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "set adv fields failed: %d", rc);
        return;
    }

    /* 厂商数据：APP 扫描时不连接就能区分“已绑定”和“配对广播态”（恢复出厂后），
     * 并用 device_id 前 8 字节认出自己以前绑定过的挂坠 */
    uint8_t mfg[4 + LL_ADV_DEVICE_ID_LEN];
    mfg[0] = LL_ADV_COMPANY_ID & 0xFF;
    mfg[1] = LL_ADV_COMPANY_ID >> 8;
    mfg[2] = LL_ADV_FORMAT;
    mfg[3] = s_has_owner ? LL_ADV_FLAG_PAIRED : 0;
    memcpy(&mfg[4], s_device_id, LL_ADV_DEVICE_ID_LEN);

    struct ble_hs_adv_fields response = {0};
    response.name = (const uint8_t *)s_name;
    response.name_len = (uint8_t)strlen(s_name);
    response.name_is_complete = 1;
    response.mfg_data = mfg;
    response.mfg_data_len = sizeof(mfg);
    rc = ble_gap_adv_rsp_set_fields(&response);
    if (rc != 0) {
        ESP_LOGE(TAG, "set scan response failed: %d", rc);
        return;
    }

    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = BLE_GAP_ADV_ITVL_MS(100);
    params.itvl_max = BLE_GAP_ADV_ITVL_MS(150);
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "start advertising failed: %d", rc);
    }
}

static void save_owner(void)
{
    esp32s3_nvs_save(s_nvs, KEY_OWNER, &s_owner, sizeof(s_owner));
}

/* 链路加密完成后判断对端是否有权使用业务功能 */
static void check_authorization(uint16_t conn_handle)
{
    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find(conn_handle, &desc) != 0 || !desc.sec_state.encrypted) return;

    const bool is_owner = s_has_owner && ble_addr_cmp(&desc.peer_id_addr, &s_owner) == 0;
    if (desc.sec_state.bonded && is_owner) {
        ESP_LOGI(TAG, "owner reconnected");
    } else if (desc.sec_state.bonded && !s_has_owner && pairing_window_open()) {
        /* 未绑定时的配对窗口内，第一个完成绑定的手机成为所有者。
         * 已有所有者时不接受新绑定，换手机只能先恢复出厂（规范 7.2） */
        s_owner = desc.peer_id_addr;
        s_has_owner = true;
        save_owner();
        s_pairing_deadline_s = 0;
        ESP_LOGI(TAG, "new owner bonded");
    } else {
        ESP_LOGW(TAG, "unauthorized peer, disconnecting");
        if (!is_owner) ble_store_util_delete_peer(&desc.peer_id_addr);
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    s_authorized = true;
    ESP_LOGI(TAG, "link encrypted, peer authorized");

    /* 请求较短的连接间隔以加快上传；手机可以拒绝，协议不依赖它 */
    struct ble_gap_upd_params params = {
        .itvl_min = 12,             /* 15 ms */
        .itvl_max = 24,             /* 30 ms */
        .latency = 0,
        .supervision_timeout = 400, /* 4 s */
    };
    ble_gap_update_params(conn_handle, &params);
    notify_link_changed();
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_authorized = false;
            s_event_subscribed = false;
            s_audio_subscribed = false;
            s_connect_time_s = bsp_time_s();
            s_conn = event->connect.conn_handle;
            ESP_LOGI(TAG, "connected");
            if (s_quiet) {
                /* 停止广播的同时刚好连上：静默模式下不保留连接 */
                ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                break;
            }
            /* 建议 MTU 247；实际以协商结果为准，兼容 MTU 23 */
            ble_gattc_exchange_mtu(event->connect.conn_handle, NULL, NULL);
        } else {
            ESP_LOGW(TAG, "connect failed, status %d", event->connect.status);
            start_advertising();
        }
        notify_link_changed();
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected, reason %d", event->disconnect.reason);
        bsp_ota_on_gap_disconnect(event->disconnect.conn.conn_handle);
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_authorized = false;
        s_event_subscribed = false;
        s_audio_subscribed = false;
        start_advertising();
        notify_link_changed();
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        ESP_LOGI(TAG, "advertising stopped, reason %d", event->adv_complete.reason);
        start_advertising();
        break;

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (event->enc_change.status == 0) {
            check_authorization(event->enc_change.conn_handle);
        } else {
            ESP_LOGW(TAG, "encryption failed, status %d", event->enc_change.status);
        }
        break;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* 对端丢了绑定信息想重新配对：只有配对窗口打开时才允许 */
        if (!pairing_window_open()) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (bsp_ota_on_gap_subscribe(event->subscribe.conn_handle, event->subscribe.attr_handle,
                                     event->subscribe.cur_notify ||
                                         event->subscribe.cur_indicate)) {
            ESP_LOGI(TAG, "OTA GATT subscription attr=%u en=%d", event->subscribe.attr_handle,
                     event->subscribe.cur_notify || event->subscribe.cur_indicate);
            break;
        }
        if (event->subscribe.attr_handle == s_event_handle) {
            s_event_subscribed = event->subscribe.cur_notify;
        } else if (event->subscribe.attr_handle == s_audio_handle) {
            s_audio_subscribed = event->subscribe.cur_notify;
        }
        ESP_LOGI(TAG, "notify subscriptions: event=%d audio=%d", s_event_subscribed,
                 s_audio_subscribed);
        notify_link_changed();
        break;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU %d", event->mtu.value);
        notify_link_changed();
        break;

    default:
        break;
    }
    return 0;
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE reset, reason %d", reason);
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "no usable address: %d", rc);
        return;
    }
    s_host_synced = true;
    start_advertising();
    ESP_LOGI(TAG, "advertising as %s", s_name);
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ---------------- 对外接口 ---------------- */

static esp_err_t load_identity(void)
{
    esp_err_t ret = esp32s3_nvs_open(NVS_NAMESPACE, &s_nvs);
    if (ret != ESP_OK) return ret;

    /* 128 位设备标识：首次上电随机生成并持久化，之后不变 */
    if (esp32s3_nvs_load_exact(s_nvs, KEY_DEVICE_ID, s_device_id, sizeof(s_device_id)) != ESP_OK) {
        esp_fill_random(s_device_id, sizeof(s_device_id));
        ret = esp32s3_nvs_save(s_nvs, KEY_DEVICE_ID, s_device_id, sizeof(s_device_id));
        if (ret != ESP_OK) return ret;
    }
    snprintf(s_name, sizeof(s_name), "LuckyLink-%02X%02X",
             s_device_id[BLE_SERVICE_DEVICE_ID_LEN - 2],
             s_device_id[BLE_SERVICE_DEVICE_ID_LEN - 1]);

    s_has_owner = esp32s3_nvs_load_exact(s_nvs, KEY_OWNER, &s_owner, sizeof(s_owner)) == ESP_OK;
    return ESP_OK;
}

bool ble_service_is_bound(void)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return false;
    ble_addr_t owner;
    size_t size = sizeof(owner);
    const bool bound = nvs_get_blob(nvs, KEY_OWNER, &owner, &size) == ESP_OK &&
                       size == sizeof(owner);
    nvs_close(nvs);
    return bound;
}

esp_err_t ble_service_init(const ble_service_callbacks_t *callbacks,
                           const ble_service_info_t *info)
{
    if (!callbacks || !info || !info->fw_version || !info->hw_name) return ESP_ERR_INVALID_ARG;
    s_callbacks = *callbacks;
    s_info = *info;

    esp_err_t ret = load_identity();
    if (ret != ESP_OK) return ret;

    ret = nimble_port_init();
    if (ret != ESP_OK) return ret;

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    /* LE Secure Connections，Just Works，绑定。没有 MITM 认证 */
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(s_services);
    if (rc == 0) rc = ble_gatts_add_svcs(s_services);
    if (rc == 0 && bsp_ota_register_gatt() != ESP_OK) rc = -1;
    if (rc == 0) rc = ble_svc_gap_device_name_set(s_name);
    if (rc != 0) {
        ESP_LOGE(TAG, "GATT setup failed: %d", rc);
        return ESP_FAIL;
    }
    ble_store_config_init();

    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

void ble_service_get_state(ble_link_state_t *out)
{
    const uint16_t conn = s_conn;
    out->connected = conn != BLE_HS_CONN_HANDLE_NONE;
    out->authorized = out->connected && s_authorized;
    out->event_subscribed = out->connected && s_event_subscribed;
    out->audio_subscribed = out->connected && s_audio_subscribed;
    out->has_owner = s_has_owner;
    out->mtu = out->connected ? ble_att_mtu(conn) : 0;
    if (out->mtu == 0) out->mtu = 23;
    const uint32_t deadline = s_pairing_deadline_s;
    const uint32_t now = bsp_time_s();
    out->pairing_remaining_s = (deadline != 0 && now < deadline) ? (uint16_t)(deadline - now) : 0;
}

const char *ble_service_device_name(void)
{
    return s_name;
}

void ble_service_get_device_id_hex(char out[BLE_SERVICE_DEVICE_ID_HEX_SIZE])
{
    for (int i = 0; i < BLE_SERVICE_DEVICE_ID_LEN; ++i) {
        snprintf(&out[i * 2], 3, "%02x", s_device_id[i]);
    }
}

static bool notify(uint16_t attr_handle, bool subscribed, const uint8_t *data, size_t len)
{
    const uint16_t conn = s_conn;
    if (conn == BLE_HS_CONN_HANDLE_NONE || !s_authorized || !subscribed) return false;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, (uint16_t)len);
    if (!om) return false;      /* 发送缓冲已满，调用者稍后重试 */
    return ble_gatts_notify_custom(conn, attr_handle, om) == 0;
}

bool ble_service_notify_event(const uint8_t *data, size_t len)
{
    return notify(s_event_handle, s_event_subscribed, data, len);
}

bool ble_service_notify_audio(const uint8_t *data, size_t len)
{
    return notify(s_audio_handle, s_audio_subscribed, data, len);
}

void ble_service_open_pairing_window(uint16_t seconds)
{
    s_pairing_deadline_s = bsp_time_s() + seconds;
    ESP_LOGI(TAG, "pairing window open for %u s", seconds);
    notify_link_changed();
}

void ble_service_set_quiet(bool quiet)
{
    s_quiet = quiet;
    if (quiet) {
        s_pairing_deadline_s = 0;
        ble_gap_adv_stop();
        const uint16_t conn = s_conn;
        if (conn != BLE_HS_CONN_HANDLE_NONE) {
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
        }
    } else if (s_host_synced) {
        start_advertising();
    }
    ESP_LOGI(TAG, "quiet mode %s", quiet ? "on" : "off");
    notify_link_changed();
}

void ble_service_tick(void)
{
    const uint32_t now = bsp_time_s();
    const uint32_t deadline = s_pairing_deadline_s;
    if (deadline != 0 && now >= deadline) {
        s_pairing_deadline_s = 0;
        ESP_LOGI(TAG, "pairing window closed");
        notify_link_changed();
    }
    if (s_quiet) {
        /* 兜底：进入静默的瞬间与连接/断开事件交错时，可能留下广播或连接 */
        if (ble_gap_adv_active()) ble_gap_adv_stop();
        const uint16_t open = s_conn;
        if (open != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(open, BLE_ERR_REM_USER_CONN_TERM);
    }
    const uint16_t conn = s_conn;
    if (conn != BLE_HS_CONN_HANDLE_NONE && !s_authorized &&
        now - s_connect_time_s >= UNAUTHORIZED_TIMEOUT_S) {
        ESP_LOGW(TAG, "peer not authorized in time, disconnecting");
        s_connect_time_s = now;     /* 避免在断开完成前重复发起 */
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}

void ble_service_unbind(void)
{
    s_has_owner = false;
    esp32s3_nvs_erase(s_nvs, KEY_OWNER);
    ble_store_clear();
    const uint16_t conn = s_conn;
    if (conn != BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    ESP_LOGI(TAG, "owner and bonds removed");
}

esp_err_t ble_service_conn_rssi(int8_t *rssi)
{
    const uint16_t conn = s_conn;
    if (conn == BLE_HS_CONN_HANDLE_NONE) return ESP_ERR_INVALID_STATE;
    return ble_gap_conn_rssi(conn, rssi) == 0 ? ESP_OK : ESP_FAIL;
}

bool ble_service_is_conn_authorized(uint16_t conn_handle)
{
    return conn_handle != BLE_HS_CONN_HANDLE_NONE && conn_handle == s_conn && s_authorized;
}

bool ble_service_host_synced(void)
{
    return s_host_synced;
}
