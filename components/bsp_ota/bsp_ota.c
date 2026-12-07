#include "bsp_ota.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "ble_ota.h"
#include "bsp_crc32.h"
#include "bsp_time.h"
#include "bsp_util.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_flash.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "os/os_mbuf.h"

/* espressif/ble_ota^0.1.18 (src/nimble_ota.c) 引用的外部同步信号量与全局通知状态 */
SemaphoreHandle_t notify_sem = NULL;
extern esp_ble_ota_callback_funs_t ota_cb_fun_t;
extern esp_ble_ota_notification_check_t ota_notification;
extern void esp_ble_ota_set_fw_length(uint32_t length);

#define PARTITION_MIN_OFFSET        0x9000u     /* 0x0000..0x8FFF 为 Bootloader 与分区表保留区 */
#define APP_PARTITION_ALIGN         0x10000u    /* 应用分区必须 64KiB 对齐 */
#define DATA_PARTITION_ALIGN        0x1000u     /* 数据分区必须 4KiB 扇区对齐 */
#define OTADATA_EXACT_SIZE          0x2000u     /* otadata 固定双扇区 8KiB */
#define NVS_MIN_SIZE                0x4000u     /* NVS 至少 16KiB */
#define MAX_AUDIT_PARTITIONS        24

#define BLE_OTA_CMD_START           0x0001u
#define BLE_OTA_CMD_STOP            0x0002u
#define BLE_OTA_CMD_ACK             0x0003u

#define BLE_OTA_CMD_STATUS_OK       0x0000u
#define BLE_OTA_CMD_STATUS_REJECT   0x0001u

#define BLE_OTA_FW_STATUS_OK        0x0000u
#define BLE_OTA_FW_STATUS_CRC_ERR   0x0001u
#define BLE_OTA_FW_STATUS_IND_ERR   0x0002u
#define BLE_OTA_FW_STATUS_LEN_ERR   0x0003u
#define BLE_OTA_FW_STATUS_WRITE_ERR 0x0004u

#define SECTOR_TRAILER_CRC_LEN      2u
#define RX_BUF_CAPACITY             (BSP_OTA_SECTOR_SIZE + SECTOR_TRAILER_CRC_LEN)
#define PROGRESS_STEP_SECTORS       4u          /* 每 4 个扇区（16KiB）或进度跳变 >=5% 通知一次业务层 */
#define PROGRESS_STEP_PERCENT       5u

typedef struct {
    uint32_t session_id;
    uint16_t conn_handle;
    uint16_t sector_idx;
    uint16_t len;
} sector_job_t;

static const char *TAG = "bsp_ota";

static bsp_ota_config_t s_cfg;
static SemaphoreHandle_t s_state_lock;  /* 保护 RAM 状态，仅持锁微秒级，绝不跨 Flash I/O */
static SemaphoreHandle_t s_flash_lock;  /* 串行化 esp_ota_begin / write / end / abort */
static QueueHandle_t s_job_queue;

static bsp_ota_diag_t s_diag;
static const esp_partition_t *s_running_part;
static const esp_partition_t *s_target_part;

/* 当前会话与分包重组状态 */
static bsp_ota_status_t s_status;
static bool s_strict_newer;
static bool s_cmd_started;              /* 已收到 0x8022 START_CMD */
static bool s_writer_busy;              /* s_write_buf 正在被后台写入 Flash */
static bool s_seq_error;                /* 当前扇区内出现过包序号跳变，等待扇区重传 */
static bool s_ota_opened;               /* s_ota_handle 有效 */
static esp_ota_handle_t s_ota_handle;
static uint16_t s_active_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_cur_packet;
static uint32_t s_rx_offset;
static volatile uint32_t s_last_active_ms;
static uint8_t s_last_notified_percent;
static uint16_t s_last_notified_sector;

static uint8_t s_rx_buf[RX_BUF_CAPACITY];
static uint8_t s_write_buf[BSP_OTA_SECTOR_SIZE];

/* 0x8018 GATT 特征值句柄 */
static uint16_t s_recv_fw_handle;
static uint16_t s_bar_handle;
static uint16_t s_cmd_handle;
static uint16_t s_custom_handle;

/* ---------------- 工具函数 ---------------- */

uint16_t bsp_ota_crc16_ccitt(const uint8_t *data, size_t len)
{
    uint16_t crc = 0;
    for (size_t idx = 0; idx < len; ++idx) {
        crc ^= (uint16_t)data[idx] << 8;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static void put_u16_le(uint8_t *dst, uint16_t val)
{
    dst[0] = (uint8_t)(val & 0xFFu);
    dst[1] = (uint8_t)((val >> 8) & 0xFFu);
}

static void put_u32_le(uint8_t *dst, uint32_t val)
{
    dst[0] = (uint8_t)(val & 0xFFu);
    dst[1] = (uint8_t)((val >> 8) & 0xFFu);
    dst[2] = (uint8_t)((val >> 16) & 0xFFu);
    dst[3] = (uint8_t)((val >> 24) & 0xFFu);
}

static uint16_t get_u16_le(const uint8_t *src)
{
    return (uint16_t)src[0] | ((uint16_t)src[1] << 8);
}

static uint32_t get_u32_le(const uint8_t *src)
{
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static void lock_state(void)
{
    if (s_state_lock) xSemaphoreTake(s_state_lock, portMAX_DELAY);
}

static void unlock_state(void)
{
    if (s_state_lock) xSemaphoreGive(s_state_lock);
}

static void refresh_pending_verify(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    const bool pending = running &&
                         esp_ota_get_state_partition(running, &ota_state) == ESP_OK &&
                         ota_state == ESP_OTA_IMG_PENDING_VERIFY;
    s_diag.pending_verify = pending;
    s_diag.rollback_possible = esp_ota_check_rollback_is_possible();
    s_status.pending_verify = pending;
}

static void emit_event(const bsp_ota_status_t *snapshot)
{
    if (s_cfg.on_event) s_cfg.on_event(snapshot);
}

/* 组装 20 字节 0x8021 PROGRESS_BAR 帧 */
static void encode_bar_frame(const bsp_ota_status_t *st, uint8_t out[BSP_OTA_ACK_LEN])
{
    memset(out, 0, BSP_OTA_ACK_LEN);
    out[0] = st->percent;
    out[1] = (uint8_t)st->phase;
    put_u16_le(out + 2, (uint16_t)st->err);
    put_u32_le(out + 4, st->written_bytes);
    put_u32_le(out + 8, st->total_bytes);
    put_u16_le(out + 12, st->next_sector);
    put_u16_le(out + 14, st->total_sectors);
    const uint16_t crc = bsp_ota_crc16_ccitt(out, 18);
    put_u16_le(out + 18, crc);
}

static void send_gatt_frame(uint16_t conn_handle, uint16_t attr_handle, bool enabled,
                            const uint8_t frame[BSP_OTA_ACK_LEN])
{
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE || attr_handle == 0 || !enabled) return;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(frame, BSP_OTA_ACK_LEN);
    if (!om) {
        ESP_LOGW(TAG, "mbuf exhausted on handle %u", attr_handle);
        return;
    }
    const int rc = ble_gatts_notify_custom(conn_handle, attr_handle, om);
    if (rc != 0) {
        ESP_LOGW(TAG, "notify handle %u failed: %d", attr_handle, rc);
    }
}

static void send_cmd_ack(uint16_t conn_handle, uint16_t cmd_id, uint16_t ack_status)
{
    uint8_t ack[BSP_OTA_ACK_LEN] = {0};
    put_u16_le(ack + 0, BLE_OTA_CMD_ACK);
    put_u16_le(ack + 2, cmd_id);
    put_u16_le(ack + 4, ack_status);
    put_u16_le(ack + 18, bsp_ota_crc16_ccitt(ack, 18));
    send_gatt_frame(conn_handle, s_cmd_handle, ota_notification.command_ntf_enable, ack);
}

static void send_fw_ack(uint16_t conn_handle, uint16_t acked_sector, uint16_t ack_status,
                        uint16_t expected_sector)
{
    uint8_t ack[BSP_OTA_ACK_LEN] = {0};
    put_u16_le(ack + 0, acked_sector);
    put_u16_le(ack + 2, ack_status);
    put_u16_le(ack + 4, expected_sector);
    put_u16_le(ack + 18, bsp_ota_crc16_ccitt(ack, 18));
    send_gatt_frame(conn_handle, s_recv_fw_handle, ota_notification.recv_fw_ntf_enable, ack);
}

static void send_bar_notify(uint16_t conn_handle, const bsp_ota_status_t *st)
{
    uint8_t bar[BSP_OTA_ACK_LEN];
    encode_bar_frame(st, bar);
    send_gatt_frame(conn_handle, s_bar_handle, ota_notification.process_bar_ntf_enable, bar);
}

/* ---------------- 1. 分区表保护程序 ---------------- */

static bool ranges_overlap(uint32_t a_addr, uint32_t a_size, uint32_t b_addr, uint32_t b_size)
{
    const uint64_t a_end = (uint64_t)a_addr + a_size;
    const uint64_t b_end = (uint64_t)b_addr + b_size;
    return !((uint64_t)a_end <= b_addr || (uint64_t)b_end <= a_addr);
}

esp_err_t bsp_ota_verify_partitions(const bsp_ota_partition_rules_t *rules, bsp_ota_diag_t *out)
{
    if (!rules) return ESP_ERR_INVALID_ARG;

    uint32_t flash_bytes = 0;
    esp_err_t ret = esp_flash_get_size(NULL, &flash_bytes);
    if (ret != ESP_OK || flash_bytes == 0) {
        ESP_LOGE(TAG, "flash size query failed: %s", esp_err_to_name(ret));
        return ret == ESP_OK ? ESP_FAIL : ret;
    }
    if (flash_bytes < rules->min_flash_bytes) {
        ESP_LOGE(TAG, "flash %lu B < required %lu B", (unsigned long)flash_bytes,
                 (unsigned long)rules->min_flash_bytes);
        return ESP_ERR_INVALID_SIZE;
    }

    /* 枚举全部分区：检查保留区保护、对齐、越界及两两无重叠 */
    const esp_partition_t *parts[MAX_AUDIT_PARTITIONS];
    size_t count = 0;
    const esp_partition_t *nvs_part = NULL;
    const esp_partition_t *otadata_part = NULL;
    const esp_partition_t *ota0_part = NULL;
    const esp_partition_t *ota1_part = NULL;

    esp_partition_iterator_t it =
        esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    while (it != NULL) {
        const esp_partition_t *p = esp_partition_get(it);
        if (count >= MAX_AUDIT_PARTITIONS) {
            esp_partition_iterator_release(it);
            ESP_LOGE(TAG, "too many partitions (> %d)", MAX_AUDIT_PARTITIONS);
            return ESP_ERR_NO_MEM;
        }
        if (p->address < PARTITION_MIN_OFFSET) {
            esp_partition_iterator_release(it);
            ESP_LOGE(TAG, "partition '%s' @ 0x%lx intrudes bootloader/table region (< 0x%x)",
                     p->label, (unsigned long)p->address, PARTITION_MIN_OFFSET);
            return ESP_ERR_INVALID_STATE;
        }
        if (p->size == 0 || (uint64_t)p->address + p->size > flash_bytes) {
            esp_partition_iterator_release(it);
            ESP_LOGE(TAG, "partition '%s' (0x%lx + 0x%lx) exceeds flash (0x%lx)", p->label,
                     (unsigned long)p->address, (unsigned long)p->size, (unsigned long)flash_bytes);
            return ESP_ERR_INVALID_SIZE;
        }
        const uint32_t align =
            (p->type == ESP_PARTITION_TYPE_APP) ? APP_PARTITION_ALIGN : DATA_PARTITION_ALIGN;
        if ((p->address % align) != 0 || (p->size % DATA_PARTITION_ALIGN) != 0) {
            esp_partition_iterator_release(it);
            ESP_LOGE(TAG, "partition '%s' misaligned (addr=0x%lx size=0x%lx)", p->label,
                     (unsigned long)p->address, (unsigned long)p->size);
            return ESP_ERR_INVALID_STATE;
        }

        for (size_t i = 0; i < count; ++i) {
            if (ranges_overlap(parts[i]->address, parts[i]->size, p->address, p->size)) {
                esp_partition_iterator_release(it);
                ESP_LOGE(TAG, "partition overlap detected: '%s' and '%s'", parts[i]->label,
                         p->label);
                return ESP_ERR_INVALID_STATE;
            }
        }

        if (p->type == ESP_PARTITION_TYPE_DATA && p->subtype == ESP_PARTITION_SUBTYPE_DATA_NVS) {
            nvs_part = p;
        } else if (p->type == ESP_PARTITION_TYPE_DATA &&
                   p->subtype == ESP_PARTITION_SUBTYPE_DATA_OTA) {
            otadata_part = p;
        } else if (p->type == ESP_PARTITION_TYPE_APP &&
                   p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) {
            ota0_part = p;
        } else if (p->type == ESP_PARTITION_TYPE_APP &&
                   p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) {
            ota1_part = p;
        }
        parts[count++] = p;
        it = esp_partition_next(it);
    }

    if (!nvs_part || nvs_part->size < NVS_MIN_SIZE) {
        ESP_LOGE(TAG, "missing or undersized NVS partition");
        return ESP_ERR_NOT_FOUND;
    }
    if (!otadata_part || otadata_part->size != OTADATA_EXACT_SIZE) {
        ESP_LOGE(TAG, "missing or invalid otadata partition (must be 0x%x B)", OTADATA_EXACT_SIZE);
        return ESP_ERR_NOT_FOUND;
    }
    if (!ota0_part || !ota1_part || ota0_part->size < rules->min_app_bytes ||
        ota1_part->size < rules->min_app_bytes) {
        ESP_LOGE(TAG, "dual OTA slots missing or smaller than %lu B",
                 (unsigned long)rules->min_app_bytes);
        return ESP_ERR_INVALID_SIZE;
    }

    /* 核对受保护的业务数据分区（clips / inbox）存在、容量达标且与双 OTA 槽无交集 */
    for (size_t i = 0; i < rules->data_partition_count; ++i) {
        const bsp_ota_protected_data_t *rule = &rules->data_partitions[i];
        const esp_partition_t *dp =
            esp_partition_find_first(ESP_PARTITION_TYPE_DATA, rule->subtype, rule->label);
        if (!dp) {
            ESP_LOGE(TAG, "protected data partition '%s' (0x%02x) missing", rule->label,
                     rule->subtype);
            return ESP_ERR_NOT_FOUND;
        }
        if (dp->size < rule->min_bytes) {
            ESP_LOGE(TAG, "protected data partition '%s' size %lu < min %lu", dp->label,
                     (unsigned long)dp->size, (unsigned long)rule->min_bytes);
            return ESP_ERR_INVALID_SIZE;
        }
        if (ranges_overlap(dp->address, dp->size, ota0_part->address, ota0_part->size) ||
            ranges_overlap(dp->address, dp->size, ota1_part->address, ota1_part->size)) {
            ESP_LOGE(TAG, "protected data partition '%s' overlaps OTA slots", dp->label);
            return ESP_ERR_INVALID_STATE;
        }
    }

    /* 核对当前运行槽位与下次升级目标槽位严格分离 */
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (!running || !target || running == target ||
        running->type != ESP_PARTITION_TYPE_APP || target->type != ESP_PARTITION_TYPE_APP ||
        ranges_overlap(running->address, running->size, target->address, target->size)) {
        ESP_LOGE(TAG, "running/target OTA partition isolation check failed");
        return ESP_ERR_OTA_PARTITION_CONFLICT;
    }

    s_running_part = running;
    s_target_part = target;

    memset(&s_diag, 0, sizeof(s_diag));
    s_diag.flash_bytes = flash_bytes;
    snprintf(s_diag.running_label, sizeof(s_diag.running_label), "%s", running->label);
    s_diag.running_addr = running->address;
    s_diag.running_size = running->size;
    snprintf(s_diag.target_label, sizeof(s_diag.target_label), "%s", target->label);
    s_diag.target_addr = target->address;
    s_diag.target_size = target->size;

    const esp_partition_t *last_invalid = esp_ota_get_last_invalid_partition();
    if (last_invalid) {
        snprintf(s_diag.last_invalid_label, sizeof(s_diag.last_invalid_label), "%s",
                 last_invalid->label);
        ESP_LOGW(TAG, "detected previously rolled-back invalid slot '%s' @ 0x%lx",
                 last_invalid->label, (unsigned long)last_invalid->address);
    }
    refresh_pending_verify();

    ESP_LOGI(TAG,
             "partition guard OK: running='%s'(0x%lx, %luKB) target='%s'(0x%lx, %luKB) "
             "pending_verify=%d rollback_possible=%d",
             s_diag.running_label, (unsigned long)s_diag.running_addr,
             (unsigned long)(s_diag.running_size >> 10), s_diag.target_label,
             (unsigned long)s_diag.target_addr, (unsigned long)(s_diag.target_size >> 10),
             s_diag.pending_verify, s_diag.rollback_possible);

    if (out) *out = s_diag;
    return ESP_OK;
}

bool bsp_ota_is_pending_verify(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    return running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

bool bsp_ota_can_rollback(void)
{
    return esp_ota_check_rollback_is_possible();
}

void bsp_ota_boot_guard_fail(const char *reason)
{
    ESP_LOGE(TAG, "boot self-test failed (%s)", reason ? reason : "unknown");
    if (bsp_ota_is_pending_verify() && esp_ota_check_rollback_is_possible()) {
        ESP_LOGE(TAG, "new OTA firmware failed self-test, rolling back immediately");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}

esp_err_t bsp_ota_confirm_app(void)
{
    const bool was_pending = bsp_ota_is_pending_verify();
    esp_err_t ret = esp_ota_mark_app_valid_cancel_rollback();
    lock_state();
    refresh_pending_verify();
    if (ret == ESP_OK && was_pending) {
        ESP_LOGI(TAG, "running firmware '%s' confirmed VALID (rollback cancelled)",
                 s_diag.running_label);
    }
    unlock_state();
    return ret;
}

esp_err_t bsp_ota_rollback_now(void)
{
    if (!esp_ota_check_rollback_is_possible()) {
        ESP_LOGW(TAG, "rollback rejected: no valid fallback image in passive slot");
        return ESP_ERR_OTA_ROLLBACK_FAILED;
    }
    ESP_LOGW(TAG, "rolling back to previous valid firmware and rebooting");
    return esp_ota_mark_app_invalid_rollback_and_reboot();
}

void bsp_ota_get_diag(bsp_ota_diag_t *out)
{
    if (!out) return;
    lock_state();
    refresh_pending_verify();
    *out = s_diag;
    unlock_state();
}

/* ---------------- 2. 首扇区镜像头校验与后台异步写 Flash ---------------- */

static bsp_ota_err_t validate_first_sector(const uint8_t *data, size_t len)
{
    const size_t min_hdr =
        sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    if (len < min_hdr) {
        ESP_LOGE(TAG, "first sector too short (%u < %u)", (unsigned)len, (unsigned)min_hdr);
        return BSP_OTA_ERR_BAD_HEADER;
    }

    esp_image_header_t img_hdr;
    memcpy(&img_hdr, data, sizeof(img_hdr));
    if (img_hdr.magic != ESP_IMAGE_HEADER_MAGIC || img_hdr.chip_id != ESP_CHIP_ID_ESP32S3) {
        ESP_LOGE(TAG, "bad image magic 0x%02x or chip_id 0x%04x (expected ESP32-S3)",
                 img_hdr.magic, img_hdr.chip_id);
        return BSP_OTA_ERR_BAD_HEADER;
    }

    esp_app_desc_t incoming;
    memcpy(&incoming, data + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t),
           sizeof(incoming));
    if (incoming.magic_word != ESP_APP_DESC_MAGIC_WORD) {
        ESP_LOGE(TAG, "bad app_desc magic 0x%08lx", (unsigned long)incoming.magic_word);
        return BSP_OTA_ERR_BAD_HEADER;
    }

    const esp_app_desc_t *running = esp_app_get_description();
    if (strncmp(incoming.project_name, running->project_name, sizeof(incoming.project_name)) != 0) {
        ESP_LOGE(TAG, "project mismatch: incoming='%.*s' running='%s'",
                 (int)sizeof(incoming.project_name), incoming.project_name, running->project_name);
        return BSP_OTA_ERR_BAD_HEADER;
    }

    if (s_strict_newer &&
        strncmp(incoming.version, running->version, sizeof(incoming.version)) == 0) {
        ESP_LOGW(TAG, "incoming version '%s' equals running version (strict mode)",
                 incoming.version);
        return BSP_OTA_ERR_SAME_VERSION;
    }

    ESP_LOGI(TAG, "image header verified: project='%s' version '%s' -> '%s' (IDF %s)",
             running->project_name, running->version, incoming.version, incoming.idf_ver);
    return BSP_OTA_ERR_NONE;
}

static void fail_session_locked(bsp_ota_err_t err, bsp_ota_status_t *snapshot_out)
{
    s_status.phase = BSP_OTA_PHASE_ERROR;
    s_status.err = err;
    s_cmd_started = false;
    s_writer_busy = false;
    s_seq_error = false;
    s_cur_packet = 0;
    s_rx_offset = 0;
    esp_ble_ota_set_fw_length(0);
    refresh_pending_verify();
    *snapshot_out = s_status;
}

static void ota_writer_task(void *arg)
{
    sector_job_t job;
    for (;;) {
        if (xQueueReceive(s_job_queue, &job, portMAX_DELAY) != pdTRUE) continue;

        xSemaphoreTake(s_flash_lock, portMAX_DELAY);

        lock_state();
        const bool valid_session =
            (job.session_id == s_status.session_id) &&
            (s_status.phase == BSP_OTA_PHASE_READY || s_status.phase == BSP_OTA_PHASE_RECEIVING) &&
            (job.sector_idx == s_status.next_sector);
        const uint32_t current_written = s_status.written_bytes;
        const uint32_t total_bytes = s_status.total_bytes;
        unlock_state();

        if (!valid_session) {
            lock_state();
            s_writer_busy = false;
            unlock_state();
            xSemaphoreGive(s_flash_lock);
            continue;
        }

        bsp_ota_err_t step_err = BSP_OTA_ERR_NONE;

        /* 再次校验写边界不越出目标 OTA 槽位，且绝不触碰当前运行槽 */
        if (!s_target_part || s_target_part == s_running_part ||
            s_target_part->type != ESP_PARTITION_TYPE_APP ||
            current_written + job.len > s_target_part->size ||
            current_written + job.len > total_bytes) {
            step_err = BSP_OTA_ERR_NO_SPACE;
        }

        if (step_err == BSP_OTA_ERR_NONE && job.sector_idx == 0) {
            step_err = validate_first_sector(s_write_buf, job.len);
            if (step_err == BSP_OTA_ERR_NONE) {
                if (s_ota_opened) {
                    esp_ota_abort(s_ota_handle);
                    s_ota_opened = false;
                }
                /* 按顺序增量擦写，避免一次性整槽擦除阻塞数秒 */
                const esp_err_t bret =
                    esp_ota_begin(s_target_part, OTA_WITH_SEQUENTIAL_WRITES, &s_ota_handle);
                if (bret != ESP_OK) {
                    ESP_LOGE(TAG, "esp_ota_begin('%s') failed: %s", s_target_part->label,
                             esp_err_to_name(bret));
                    step_err = (bret == ESP_ERR_OTA_ROLLBACK_INVALID_STATE)
                                   ? BSP_OTA_ERR_ROLLBACK_STATE
                                   : BSP_OTA_ERR_FLASH_IO;
                } else {
                    s_ota_opened = true;
                }
            }
        }

        if (step_err == BSP_OTA_ERR_NONE) {
            if (!s_ota_opened) {
                step_err = BSP_OTA_ERR_FLASH_IO;
            } else {
                const esp_err_t wret = esp_ota_write(s_ota_handle, s_write_buf, job.len);
                if (wret != ESP_OK) {
                    ESP_LOGE(TAG, "esp_ota_write sector %u failed: %s", job.sector_idx,
                             esp_err_to_name(wret));
                    step_err = BSP_OTA_ERR_FLASH_IO;
                }
            }
        }

        if (step_err != BSP_OTA_ERR_NONE) {
            if (s_ota_opened) {
                esp_ota_abort(s_ota_handle);
                s_ota_opened = false;
            }
            bsp_ota_status_t snap;
            lock_state();
            fail_session_locked(step_err, &snap);
            unlock_state();
            xSemaphoreGive(s_flash_lock);

            send_fw_ack(job.conn_handle, job.sector_idx, BLE_OTA_FW_STATUS_WRITE_ERR,
                        job.sector_idx);
            send_bar_notify(job.conn_handle, &snap);
            emit_event(&snap);
            continue;
        }

        const uint32_t new_crc = bsp_crc32(s_status.actual_crc32, s_write_buf, job.len);
        bsp_ota_status_t snap;
        bool should_notify_app = false;

        lock_state();
        if (job.session_id == s_status.session_id &&
            (s_status.phase == BSP_OTA_PHASE_READY || s_status.phase == BSP_OTA_PHASE_RECEIVING)) {
            s_status.phase = BSP_OTA_PHASE_RECEIVING;
            s_status.actual_crc32 = new_crc;
            s_status.written_bytes += job.len;
            s_status.next_sector = job.sector_idx + 1;
            s_status.percent =
                (uint8_t)((uint64_t)s_status.written_bytes * 100u / s_status.total_bytes);
            s_writer_busy = false;
            s_last_active_ms = bsp_time_ms();

            if (s_status.written_bytes == s_status.total_bytes ||
                (s_status.next_sector - s_last_notified_sector) >= PROGRESS_STEP_SECTORS ||
                (s_status.percent - s_last_notified_percent) >= PROGRESS_STEP_PERCENT) {
                s_last_notified_sector = s_status.next_sector;
                s_last_notified_percent = s_status.percent;
                should_notify_app = true;
            }
        } else {
            s_writer_busy = false;
        }
        snap = s_status;
        unlock_state();

        xSemaphoreGive(s_flash_lock);

        send_fw_ack(job.conn_handle, job.sector_idx, BLE_OTA_FW_STATUS_OK, snap.next_sector);
        send_bar_notify(job.conn_handle, &snap);
        if (should_notify_app) emit_event(&snap);
    }
}

/* 通过 esp_ble_ota_recv_fw_data_callback 注册的扇区收齐回调（在 NimBLE 回调内触发，只入队不写 Flash） */
static void on_ble_ota_sector_ready(uint8_t *buf, uint32_t length)
{
    (void)buf;
    sector_job_t job;
    lock_state();
    job = (sector_job_t){
        .session_id = s_status.session_id,
        .conn_handle = s_active_conn,
        .sector_idx = s_status.next_sector,
        .len = (uint16_t)length,
    };
    unlock_state();

    if (xQueueSend(s_job_queue, &job, 0) != pdTRUE) {
        lock_state();
        s_writer_busy = false;
        unlock_state();
        send_fw_ack(job.conn_handle, job.sector_idx, BLE_OTA_FW_STATUS_IND_ERR, job.sector_idx);
    }
}

/* ---------------- 3. NimBLE 0x8018 GATT 服务实现 ---------------- */

static bool check_peer_authorized(uint16_t conn_handle)
{
    return s_cfg.is_authorized && s_cfg.is_authorized(conn_handle);
}

static int handle_command_write(uint16_t conn_handle, const struct os_mbuf *om)
{
    const uint16_t len = OS_MBUF_PKTLEN(om);
    if (len != BSP_OTA_ACK_LEN) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

    uint8_t pkt[BSP_OTA_ACK_LEN];
    if (ble_hs_mbuf_to_flat(om, pkt, sizeof(pkt), NULL) != 0) return BLE_ATT_ERR_UNLIKELY;

    const uint16_t rx_crc = get_u16_le(pkt + 18);
    if (rx_crc != bsp_ota_crc16_ccitt(pkt, 18)) {
        ESP_LOGW(TAG, "0x8022 command CRC16 mismatch");
        send_cmd_ack(conn_handle, get_u16_le(pkt), BLE_OTA_CMD_STATUS_REJECT);
        return 0;
    }

    const uint16_t cmd_id = get_u16_le(pkt);
    if (cmd_id == BLE_OTA_CMD_START) {
        const uint32_t fw_len = get_u32_le(pkt + 2);
        bool accepted = false;
        lock_state();
        if ((s_status.phase == BSP_OTA_PHASE_READY ||
             (s_status.phase == BSP_OTA_PHASE_RECEIVING && s_status.written_bytes == 0)) &&
            !s_writer_busy && fw_len == s_status.total_bytes) {
            s_cmd_started = true;
            s_active_conn = conn_handle;
            s_cur_packet = 0;
            s_rx_offset = 0;
            s_seq_error = false;
            s_last_active_ms = bsp_time_ms();
            esp_ble_ota_set_fw_length(fw_len);
            accepted = true;
        }
        unlock_state();

        ESP_LOGI(TAG, "0x8022 START_CMD len=%lu -> %s", (unsigned long)fw_len,
                 accepted ? "ACK" : "REJECT");
        send_cmd_ack(conn_handle, BLE_OTA_CMD_START,
                     accepted ? BLE_OTA_CMD_STATUS_OK : BLE_OTA_CMD_STATUS_REJECT);
        return 0;
    }

    if (cmd_id == BLE_OTA_CMD_STOP) {
        bool complete = false;
        lock_state();
        if (s_cmd_started && !s_writer_busy && s_status.written_bytes == s_status.total_bytes &&
            s_status.total_bytes > 0) {
            s_cmd_started = false;
            s_last_active_ms = bsp_time_ms();
            complete = true;
        }
        unlock_state();

        ESP_LOGI(TAG, "0x8022 STOP_CMD -> %s", complete ? "ACK" : "REJECT");
        send_cmd_ack(conn_handle, BLE_OTA_CMD_STOP,
                     complete ? BLE_OTA_CMD_STATUS_OK : BLE_OTA_CMD_STATUS_REJECT);
        return 0;
    }

    send_cmd_ack(conn_handle, cmd_id, BLE_OTA_CMD_STATUS_REJECT);
    return 0;
}

static int handle_recv_fw_write(uint16_t conn_handle, const struct os_mbuf *om)
{
    const uint16_t mbuf_len = OS_MBUF_PKTLEN(om);
    if (mbuf_len < 4) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

    uint8_t hdr[3];
    if (os_mbuf_copydata(om, 0, sizeof(hdr), hdr) != 0) return BLE_ATT_ERR_UNLIKELY;

    const uint16_t raw_sector = get_u16_le(hdr);
    const uint8_t recv_pkt = hdr[2];
    const size_t chunk_len = (size_t)mbuf_len - 3u;

    lock_state();
    if (!s_cmd_started ||
        (s_status.phase != BSP_OTA_PHASE_READY && s_status.phase != BSP_OTA_PHASE_RECEIVING)) {
        const uint16_t exp = s_status.next_sector;
        unlock_state();
        send_fw_ack(conn_handle, raw_sector, BLE_OTA_FW_STATUS_IND_ERR, exp);
        return 0;
    }
    if (s_writer_busy) {
        const uint16_t exp = s_status.next_sector;
        unlock_state();
        send_fw_ack(conn_handle, raw_sector, BLE_OTA_FW_STATUS_IND_ERR, exp);
        return 0;
    }

    const uint16_t exp_sector = s_status.next_sector;
    const uint16_t last_sector_idx = s_status.total_sectors > 0 ? s_status.total_sectors - 1 : 0;
    const uint16_t recv_sector =
        (raw_sector == 0xFFFFu && exp_sector == last_sector_idx) ? last_sector_idx : raw_sector;

    if (recv_sector != exp_sector) {
        s_cur_packet = 0;
        s_rx_offset = 0;
        s_seq_error = false;
        unlock_state();
        ESP_LOGW(TAG, "sector index mismatch: recv=%u expected=%u", recv_sector, exp_sector);
        send_fw_ack(conn_handle, raw_sector, BLE_OTA_FW_STATUS_IND_ERR, exp_sector);
        return 0;
    }

    if (recv_pkt != 0xFFu && recv_pkt != (uint8_t)s_cur_packet) {
        ESP_LOGW(TAG, "packet seq mismatch in sector %u: recv=%u expected=%u", exp_sector,
                 recv_pkt, s_cur_packet);
        s_seq_error = true;
        s_cur_packet = 0;
        s_rx_offset = 0;
        unlock_state();
        return 0;
    }

    if (recv_pkt == 0xFFu && s_seq_error) {
        s_seq_error = false;
        s_cur_packet = 0;
        s_rx_offset = 0;
        unlock_state();
        send_fw_ack(conn_handle, raw_sector, BLE_OTA_FW_STATUS_IND_ERR, exp_sector);
        return 0;
    }

    if (s_rx_offset + chunk_len > RX_BUF_CAPACITY) {
        s_seq_error = false;
        s_cur_packet = 0;
        s_rx_offset = 0;
        unlock_state();
        send_fw_ack(conn_handle, raw_sector, BLE_OTA_FW_STATUS_LEN_ERR, exp_sector);
        return 0;
    }

    if (os_mbuf_copydata(om, 3, chunk_len, s_rx_buf + s_rx_offset) != 0) {
        s_cur_packet = 0;
        s_rx_offset = 0;
        unlock_state();
        return BLE_ATT_ERR_UNLIKELY;
    }
    s_rx_offset += (uint32_t)chunk_len;
    s_last_active_ms = bsp_time_ms();

    if (recv_pkt != 0xFFu) {
        s_cur_packet++;
        unlock_state();
        return 0;
    }

    /* 扇区尾包（0xFF）：校验预期扇区长度与末尾 2 字节 CRC16-CCITT */
    const uint32_t remaining = s_status.total_bytes - s_status.written_bytes;
    const uint32_t exp_fw_bytes = BSP_MIN(remaining, BSP_OTA_SECTOR_SIZE);
    const uint32_t got_total = s_rx_offset;
    s_cur_packet = 0;
    s_rx_offset = 0;
    s_seq_error = false;

    if (got_total != exp_fw_bytes + SECTOR_TRAILER_CRC_LEN) {
        unlock_state();
        ESP_LOGW(TAG, "sector %u length mismatch: got=%lu expected=%lu+2", exp_sector,
                 (unsigned long)got_total, (unsigned long)exp_fw_bytes);
        send_fw_ack(conn_handle, raw_sector, BLE_OTA_FW_STATUS_LEN_ERR, exp_sector);
        return 0;
    }

    const uint16_t rx_crc16 = get_u16_le(s_rx_buf + exp_fw_bytes);
    const uint16_t calc_crc16 = bsp_ota_crc16_ccitt(s_rx_buf, exp_fw_bytes);
    if (rx_crc16 != calc_crc16) {
        unlock_state();
        ESP_LOGW(TAG, "sector %u CRC16 mismatch: rx=0x%04x calc=0x%04x", exp_sector, rx_crc16,
                 calc_crc16);
        send_fw_ack(conn_handle, raw_sector, BLE_OTA_FW_STATUS_CRC_ERR, exp_sector);
        return 0;
    }

    memcpy(s_write_buf, s_rx_buf, exp_fw_bytes);
    s_writer_busy = true;
    s_active_conn = conn_handle;
    unlock_state();

    /* 通过官方 ble_ota 注册回调把已通过 CRC16 校验的扇区投递给后台写任务 */
    if (ota_cb_fun_t.recv_fw_cb) {
        ota_cb_fun_t.recv_fw_cb(s_write_buf, exp_fw_bytes);
    }
    return 0;
}

static int ota_gatt_access(uint16_t conn_handle, uint16_t attr_handle,
                           struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)arg;
    if (!check_peer_authorized(conn_handle)) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        if (attr_handle == s_bar_handle) {
            bsp_ota_status_t st;
            bsp_ota_get_status(&st);
            uint8_t bar[BSP_OTA_ACK_LEN];
            encode_bar_frame(&st, bar);
            return os_mbuf_append(ctxt->om, bar, sizeof(bar)) == 0 ? 0
                                                                   : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }

    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if (attr_handle == s_cmd_handle) return handle_command_write(conn_handle, ctxt->om);
        if (attr_handle == s_recv_fw_handle) return handle_recv_fw_write(conn_handle, ctxt->om);
        if (attr_handle == s_custom_handle) return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def s_ota_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(BSP_OTA_BLE_SVC_UUID16),
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {
                    .uuid = BLE_UUID16_DECLARE(BSP_OTA_BLE_CHR_RECV_FW_UUID16),
                    .access_cb = ota_gatt_access,
                    .val_handle = &s_recv_fw_handle,
                    .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP |
                             BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_NOTIFY |
                             BLE_GATT_CHR_F_INDICATE,
                },
                {
                    .uuid = BLE_UUID16_DECLARE(BSP_OTA_BLE_CHR_BAR_UUID16),
                    .access_cb = ota_gatt_access,
                    .val_handle = &s_bar_handle,
                    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                             BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_INDICATE,
                },
                {
                    .uuid = BLE_UUID16_DECLARE(BSP_OTA_BLE_CHR_COMMAND_UUID16),
                    .access_cb = ota_gatt_access,
                    .val_handle = &s_cmd_handle,
                    .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC |
                             BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_INDICATE,
                },
                {
                    .uuid = BLE_UUID16_DECLARE(BSP_OTA_BLE_CHR_CUSTOM_UUID16),
                    .access_cb = ota_gatt_access,
                    .val_handle = &s_custom_handle,
                    .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC |
                             BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_INDICATE,
                },
                {0},
            },
    },
    {0},
};

/* ---------------- 4. 公开生命周期接口 ---------------- */

esp_err_t bsp_ota_init(const bsp_ota_config_t *config)
{
    if (!config || !config->is_authorized) return ESP_ERR_INVALID_ARG;
    if (s_state_lock) return ESP_ERR_INVALID_STATE;

    s_cfg = *config;
    s_state_lock = xSemaphoreCreateMutex();
    s_flash_lock = xSemaphoreCreateMutex();
    notify_sem = xSemaphoreCreateMutex();
    s_job_queue = xQueueCreate(1, sizeof(sector_job_t));
    if (!s_state_lock || !s_flash_lock || !notify_sem || !s_job_queue) return ESP_ERR_NO_MEM;

    esp_err_t ret = esp_ble_ota_recv_fw_data_callback(on_ble_ota_sector_ready);
    if (ret != ESP_OK) return ret;

    const uint32_t stack = config->writer_task_stack ? config->writer_task_stack : 4096;
    const uint32_t prio = config->writer_task_prio ? config->writer_task_prio : 4;
    if (xTaskCreate(ota_writer_task, "ota_writer", stack, NULL, prio, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    refresh_pending_verify();
    return ESP_OK;
}

esp_err_t bsp_ota_register_gatt(void)
{
    int rc = ble_gatts_count_cfg(s_ota_gatt_svcs);
    if (rc == 0) rc = ble_gatts_add_svcs(s_ota_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "register 0x8018 GATT service failed: %d", rc);
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool bsp_ota_on_gap_subscribe(uint16_t conn_handle, uint16_t attr_handle, bool notify_or_indicate)
{
    (void)conn_handle;
    if (attr_handle == 0) return false;
    if (attr_handle == s_recv_fw_handle) {
        ota_notification.recv_fw_ntf_enable = notify_or_indicate;
        return true;
    }
    if (attr_handle == s_bar_handle) {
        ota_notification.process_bar_ntf_enable = notify_or_indicate;
        return true;
    }
    if (attr_handle == s_cmd_handle) {
        ota_notification.command_ntf_enable = notify_or_indicate;
        return true;
    }
    if (attr_handle == s_custom_handle) {
        ota_notification.customer_ntf_enable = notify_or_indicate;
        return true;
    }
    return false;
}

void bsp_ota_on_gap_disconnect(uint16_t conn_handle)
{
    (void)conn_handle;
    ota_notification.recv_fw_ntf_enable = false;
    ota_notification.process_bar_ntf_enable = false;
    ota_notification.command_ntf_enable = false;
    ota_notification.customer_ntf_enable = false;
    lock_state();
    s_active_conn = BLE_HS_CONN_HANDLE_NONE;
    s_cmd_started = false;
    unlock_state();
}

esp_err_t bsp_ota_begin_session(uint32_t session_id, uint32_t total_bytes, uint32_t expected_crc32,
                                bool strict_newer_version, bsp_ota_err_t *err_out)
{
    bsp_ota_err_t ota_err = BSP_OTA_ERR_NONE;
    const size_t min_img_bytes =
        sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);

    if (session_id == 0 || total_bytes < min_img_bytes) {
        if (err_out) *err_out = BSP_OTA_ERR_INVALID_ARG;
        return ESP_ERR_INVALID_ARG;
    }
    if (bsp_ota_is_pending_verify()) {
        /* 当前运行的新固件尚未确认有效，ESP-IDF 回滚机制禁止此时再次覆盖被动槽位 */
        if (err_out) *err_out = BSP_OTA_ERR_ROLLBACK_STATE;
        return ESP_ERR_OTA_ROLLBACK_INVALID_STATE;
    }

    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (!running || !target || running == target ||
        ranges_overlap(running->address, running->size, target->address, target->size)) {
        if (err_out) *err_out = BSP_OTA_ERR_FLASH_IO;
        return ESP_ERR_OTA_PARTITION_CONFLICT;
    }
    if (total_bytes > target->size) {
        if (err_out) *err_out = BSP_OTA_ERR_NO_SPACE;
        return ESP_ERR_INVALID_SIZE;
    }

    xSemaphoreTake(s_flash_lock, portMAX_DELAY);
    if (s_ota_opened) {
        esp_ota_abort(s_ota_handle);
        s_ota_opened = false;
    }
    xQueueReset(s_job_queue);

    bsp_ota_status_t snap;
    lock_state();
    s_running_part = running;
    s_target_part = target;
    s_strict_newer = strict_newer_version;
    s_cmd_started = false;
    s_writer_busy = false;
    s_seq_error = false;
    s_cur_packet = 0;
    s_rx_offset = 0;
    s_last_notified_percent = 0;
    s_last_notified_sector = 0;
    s_last_active_ms = bsp_time_ms();
    esp_ble_ota_set_fw_length(total_bytes);

    s_status = (bsp_ota_status_t){
        .phase = BSP_OTA_PHASE_READY,
        .err = BSP_OTA_ERR_NONE,
        .session_id = session_id,
        .total_bytes = total_bytes,
        .written_bytes = 0,
        .expected_crc32 = expected_crc32,
        .actual_crc32 = 0,
        .next_sector = 0,
        .total_sectors = (uint16_t)BSP_DIV_ROUND_UP(total_bytes, BSP_OTA_SECTOR_SIZE),
        .percent = 0,
        .pending_verify = false,
    };
    snap = s_status;
    unlock_state();
    xSemaphoreGive(s_flash_lock);

    ESP_LOGI(TAG, "OTA session #%lu armed: %lu B (%u sectors), CRC32=0x%08lx -> slot '%s'",
             (unsigned long)session_id, (unsigned long)total_bytes, snap.total_sectors,
             (unsigned long)expected_crc32, target->label);
    if (err_out) *err_out = ota_err;
    return ESP_OK;
}

esp_err_t bsp_ota_commit_session(uint32_t session_id, uint32_t total_bytes, uint32_t expected_crc32,
                                 bsp_ota_err_t *err_out)
{
    xSemaphoreTake(s_flash_lock, portMAX_DELAY);

    lock_state();
    if (session_id == 0 || session_id != s_status.session_id ||
        (s_status.phase != BSP_OTA_PHASE_RECEIVING && s_status.phase != BSP_OTA_PHASE_READY)) {
        unlock_state();
        xSemaphoreGive(s_flash_lock);
        if (err_out) *err_out = BSP_OTA_ERR_INVALID_ARG;
        return ESP_ERR_INVALID_STATE;
    }
    if (s_status.written_bytes != s_status.total_bytes || !s_ota_opened) {
        unlock_state();
        xSemaphoreGive(s_flash_lock);
        if (err_out) *err_out = BSP_OTA_ERR_BAD_OFFSET;
        return ESP_ERR_INVALID_SIZE;
    }
    if (total_bytes != s_status.total_bytes || expected_crc32 != s_status.expected_crc32 ||
        s_status.actual_crc32 != expected_crc32) {
        ESP_LOGE(TAG, "OTA #%lu CRC32 mismatch (actual=0x%08lx expected=0x%08lx)",
                 (unsigned long)session_id, (unsigned long)s_status.actual_crc32,
                 (unsigned long)expected_crc32);
        bsp_ota_status_t snap;
        fail_session_locked(BSP_OTA_ERR_CRC_MISMATCH, &snap);
        unlock_state();
        esp_ota_abort(s_ota_handle);
        s_ota_opened = false;
        xSemaphoreGive(s_flash_lock);
        if (err_out) *err_out = BSP_OTA_ERR_CRC_MISMATCH;
        return ESP_ERR_INVALID_CRC;
    }
    s_status.phase = BSP_OTA_PHASE_VERIFYING;
    s_cmd_started = false;
    unlock_state();

    /* esp_ota_end 会从 Flash 读回完整镜像校验分段校验和与 SHA-256 摘要 */
    esp_err_t ret = esp_ota_end(s_ota_handle);
    s_ota_opened = false;
    if (ret == ESP_OK) {
        ret = esp_ota_set_boot_partition(s_target_part);
    }

    bsp_ota_status_t snap;
    lock_state();
    if (ret == ESP_OK) {
        s_status.phase = BSP_OTA_PHASE_COMMITTED;
        s_status.percent = 100;
        s_status.err = BSP_OTA_ERR_NONE;
        if (err_out) *err_out = BSP_OTA_ERR_NONE;
        ESP_LOGI(TAG, "OTA #%lu verified & boot partition switched to '%s'",
                 (unsigned long)session_id, s_target_part->label);
    } else {
        ESP_LOGE(TAG, "OTA #%lu finalize failed: %s", (unsigned long)session_id,
                 esp_err_to_name(ret));
        fail_session_locked(BSP_OTA_ERR_FLASH_IO, &snap);
        if (err_out) *err_out = BSP_OTA_ERR_FLASH_IO;
    }
    snap = s_status;
    unlock_state();

    xSemaphoreGive(s_flash_lock);
    send_bar_notify(s_active_conn, &snap);
    return ret;
}

void bsp_ota_abort_session(bsp_ota_err_t reason)
{
    xSemaphoreTake(s_flash_lock, portMAX_DELAY);
    if (s_ota_opened) {
        esp_ota_abort(s_ota_handle);
        s_ota_opened = false;
    }
    if (s_job_queue) xQueueReset(s_job_queue);

    bsp_ota_status_t snap;
    bool was_active = false;
    lock_state();
    if (s_status.phase == BSP_OTA_PHASE_READY || s_status.phase == BSP_OTA_PHASE_RECEIVING ||
        s_status.phase == BSP_OTA_PHASE_VERIFYING) {
        was_active = true;
        s_status.phase =
            (reason == BSP_OTA_ERR_NONE) ? BSP_OTA_PHASE_ABORTED : BSP_OTA_PHASE_ERROR;
        s_status.err = reason;
    }
    s_cmd_started = false;
    s_writer_busy = false;
    s_seq_error = false;
    s_cur_packet = 0;
    s_rx_offset = 0;
    esp_ble_ota_set_fw_length(0);
    refresh_pending_verify();
    snap = s_status;
    unlock_state();
    xSemaphoreGive(s_flash_lock);

    if (was_active) {
        ESP_LOGW(TAG, "OTA session #%lu aborted (reason=%d)", (unsigned long)snap.session_id,
                 reason);
        send_bar_notify(s_active_conn, &snap);
    }
}

void bsp_ota_get_status(bsp_ota_status_t *out)
{
    if (!out) return;
    lock_state();
    refresh_pending_verify();
    *out = s_status;
    unlock_state();
}

uint32_t bsp_ota_last_active_ms(void)
{
    return s_last_active_ms;
}
