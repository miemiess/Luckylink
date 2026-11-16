#include "clip_store.h"

#include <string.h>
#include "board_config.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ll_protocol.h"
#include "nvs.h"

#define NVS_NAMESPACE       "ll_clip"
#define KEY_NEXT_ID         "next_id"
#define KEY_SLOT            "slot"
#define KEY_TOMBSTONES      "tombs"

#define CLIP_PARTITION_SUBTYPE  0x40
#define FLASH_SECTOR_SIZE       4096

typedef enum {
    SLOT_CLEAN = 0,
    SLOT_PARTIAL = 1,
    SLOT_COMPLETE = 2,
    SLOT_DIRTY = 3,
} slot_state_t;

/* 存入 NVS 的槽索引 */
typedef struct {
    uint32_t state;
    uint32_t id;
    uint32_t size;
    uint32_t crc32;
    uint32_t dirty_bytes;   /* 需要擦除的字节数，0 表示整个槽 */
} slot_record_t;

static const char *TAG = "clip_store";

static const esp_partition_t *s_partition;
static nvs_handle_t s_nvs;
static SemaphoreHandle_t s_lock;
static uint32_t s_capacity;
static uint32_t s_next_id = 1;
static slot_record_t s_slot;
static clip_info_t s_tombstones[CLIP_STORE_TOMBSTONES];
static size_t s_tombstone_count;

/* 写入过程中的进度，只在录音任务里使用 */
static uint32_t s_write_offset;
static uint32_t s_write_crc;

static esp_err_t save_slot(void)
{
    esp_err_t ret = nvs_set_blob(s_nvs, KEY_SLOT, &s_slot, sizeof(s_slot));
    if (ret == ESP_OK) ret = nvs_commit(s_nvs);
    if (ret != ESP_OK) ESP_LOGE(TAG, "save slot failed: %s", esp_err_to_name(ret));
    return ret;
}

static void lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

esp_err_t clip_store_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    s_partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, CLIP_PARTITION_SUBTYPE,
                                           BOARD_CLIP_PARTITION_LABEL);
    if (!s_partition) {
        ESP_LOGE(TAG, "partition '%s' not found", BOARD_CLIP_PARTITION_LABEL);
        return ESP_ERR_NOT_FOUND;
    }
    s_capacity = s_partition->size < LL_AUDIO_MAX_BYTES ? s_partition->size
                                                          : LL_AUDIO_MAX_BYTES;

    esp_err_t ret = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &s_nvs);
    if (ret != ESP_OK) return ret;

    ret = nvs_get_u32(s_nvs, KEY_NEXT_ID, &s_next_id);
    if (ret == ESP_ERR_NVS_NOT_FOUND) {
        s_next_id = 1;
    } else if (ret != ESP_OK) {
        return ret;
    }

    size_t size = sizeof(s_tombstones);
    ret = nvs_get_blob(s_nvs, KEY_TOMBSTONES, s_tombstones, &size);
    s_tombstone_count = (ret == ESP_OK) ? size / sizeof(clip_info_t) : 0;

    size = sizeof(s_slot);
    ret = nvs_get_blob(s_nvs, KEY_SLOT, &s_slot, &size);
    if (ret != ESP_OK || size != sizeof(s_slot)) {
        /* 首次上电：分区内容未知，整槽擦除 */
        s_slot = (slot_record_t){.state = SLOT_DIRTY};
        save_slot();
    } else if (s_slot.state == SLOT_PARTIAL) {
        /* 录音中途掉电：片段不完整，作废 */
        ESP_LOGW(TAG, "discarding unfinished clip %lu", (unsigned long)s_slot.id);
        s_slot.state = SLOT_DIRTY;
        s_slot.dirty_bytes = 0;
        save_slot();
    }
    ESP_LOGI(TAG, "slot state %lu, clip %lu (%lu bytes), capacity %lu, next id %lu",
             (unsigned long)s_slot.state, (unsigned long)s_slot.id,
             (unsigned long)s_slot.size, (unsigned long)s_capacity,
             (unsigned long)s_next_id);
    return ESP_OK;
}

bool clip_store_ready(void)
{
    return s_slot.state == SLOT_CLEAN;
}

bool clip_store_needs_erase(void)
{
    return s_slot.state == SLOT_DIRTY;
}

esp_err_t clip_store_erase(void)
{
    lock();
    const bool dirty = s_slot.state == SLOT_DIRTY;
    uint32_t bytes = s_slot.dirty_bytes;
    unlock();
    if (!dirty) return ESP_ERR_INVALID_STATE;

    if (bytes == 0 || bytes > s_partition->size) bytes = s_partition->size;
    bytes = (bytes + FLASH_SECTOR_SIZE - 1) / FLASH_SECTOR_SIZE * FLASH_SECTOR_SIZE;
    esp_err_t ret = esp_partition_erase_range(s_partition, 0, bytes);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "erase failed: %s", esp_err_to_name(ret));
        return ret;
    }

    lock();
    s_slot = (slot_record_t){.state = SLOT_CLEAN};
    ret = save_slot();
    unlock();
    ESP_LOGI(TAG, "slot erased (%lu bytes)", (unsigned long)bytes);
    return ret;
}

bool clip_store_pending(clip_info_t *info)
{
    lock();
    const bool pending = s_slot.state == SLOT_COMPLETE;
    if (pending && info) {
        *info = (clip_info_t){.id = s_slot.id, .size = s_slot.size, .crc32 = s_slot.crc32};
    }
    unlock();
    return pending;
}

uint32_t clip_store_capacity(void)
{
    return s_capacity;
}

esp_err_t clip_store_alloc_id(uint32_t *id)
{
    if (s_next_id == UINT32_MAX) return ESP_ERR_INVALID_SIZE;   /* 不回绕 */
    esp_err_t ret = nvs_set_u32(s_nvs, KEY_NEXT_ID, s_next_id + 1);
    if (ret == ESP_OK) ret = nvs_commit(s_nvs);
    if (ret != ESP_OK) return ret;
    *id = s_next_id++;
    return ESP_OK;
}

esp_err_t clip_store_begin(uint32_t id)
{
    lock();
    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (s_slot.state == SLOT_CLEAN) {
        s_slot = (slot_record_t){.state = SLOT_PARTIAL, .id = id};
        ret = save_slot();
        if (ret != ESP_OK) s_slot.state = SLOT_DIRTY;
    }
    unlock();
    s_write_offset = 0;
    s_write_crc = 0;
    return ret;
}

esp_err_t clip_store_append(const void *data, size_t len)
{
    if (s_slot.state != SLOT_PARTIAL) return ESP_ERR_INVALID_STATE;
    if (s_write_offset + len > s_capacity) return ESP_ERR_NO_MEM;
    esp_err_t ret = esp_partition_write(s_partition, s_write_offset, data, len);
    if (ret != ESP_OK) return ret;
    s_write_crc = ll_crc32(s_write_crc, data, len);
    s_write_offset += len;
    return ESP_OK;
}

esp_err_t clip_store_finish(clip_info_t *info)
{
    lock();
    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (s_slot.state == SLOT_PARTIAL) {
        s_slot.state = SLOT_COMPLETE;
        s_slot.size = s_write_offset;
        s_slot.crc32 = s_write_crc;
        s_slot.dirty_bytes = s_write_offset;
        ret = save_slot();
        if (ret != ESP_OK) {
            s_slot.state = SLOT_DIRTY;
            s_slot.dirty_bytes = 0;
        } else if (info) {
            *info = (clip_info_t){.id = s_slot.id, .size = s_slot.size, .crc32 = s_slot.crc32};
        }
    }
    unlock();
    return ret;
}

void clip_store_abort(void)
{
    lock();
    if (s_slot.state == SLOT_PARTIAL) {
        s_slot.state = SLOT_DIRTY;
        /* 只擦写过的部分；dirty_bytes 为 0 表示整槽，所以至少记一个扇区 */
        s_slot.dirty_bytes = s_write_offset ? s_write_offset : FLASH_SECTOR_SIZE;
        save_slot();
    }
    unlock();
}

esp_err_t clip_store_read(uint32_t offset, void *buffer, size_t len)
{
    if (s_slot.state != SLOT_COMPLETE) return ESP_ERR_INVALID_STATE;
    if (offset + len > s_slot.size) return ESP_ERR_INVALID_SIZE;
    return esp_partition_read(s_partition, offset, buffer, len);
}

static const clip_info_t *find_tombstone(uint32_t id)
{
    for (size_t i = 0; i < s_tombstone_count; ++i) {
        if (s_tombstones[i].id == id) return &s_tombstones[i];
    }
    return NULL;
}

clip_commit_result_t clip_store_commit(uint32_t id, uint32_t size, uint32_t crc32)
{
    clip_commit_result_t result = CLIP_COMMIT_NOT_FOUND;
    lock();
    const clip_info_t *tombstone = find_tombstone(id);
    if (s_slot.state == SLOT_COMPLETE && s_slot.id == id) {
        if (s_slot.size != size || s_slot.crc32 != crc32) {
            result = CLIP_COMMIT_MISMATCH;
        } else {
            /* 先写墓碑再释放槽：中途掉电时片段仍在，重复 COMMIT 可以再走一遍 */
            if (!tombstone) {
                if (s_tombstone_count == CLIP_STORE_TOMBSTONES) {
                    memmove(&s_tombstones[0], &s_tombstones[1],
                            (CLIP_STORE_TOMBSTONES - 1) * sizeof(clip_info_t));
                    s_tombstone_count--;
                }
                s_tombstones[s_tombstone_count++] =
                    (clip_info_t){.id = id, .size = size, .crc32 = crc32};
            }
            esp_err_t ret = nvs_set_blob(s_nvs, KEY_TOMBSTONES, s_tombstones,
                                         s_tombstone_count * sizeof(clip_info_t));
            if (ret == ESP_OK) {
                s_slot.state = SLOT_DIRTY;
                s_slot.dirty_bytes = s_slot.size;
                ret = save_slot();
            }
            result = (ret == ESP_OK) ? CLIP_COMMIT_OK : CLIP_COMMIT_IO_ERROR;
        }
    } else if (tombstone) {
        result = (tombstone->size == size && tombstone->crc32 == crc32)
                     ? CLIP_COMMIT_OK
                     : CLIP_COMMIT_MISMATCH;
    }
    unlock();
    return result;
}

esp_err_t clip_store_reset(void)
{
    lock();
    s_tombstone_count = 0;
    nvs_erase_key(s_nvs, KEY_TOMBSTONES);
    s_slot = (slot_record_t){.state = SLOT_DIRTY};
    esp_err_t ret = save_slot();
    unlock();
    return ret;
}
