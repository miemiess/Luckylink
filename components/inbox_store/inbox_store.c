#include "inbox_store.h"

#include <string.h>
#include "board_config.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#define NVS_NAMESPACE           "ll_inbox"
#define KEY_INDEX               "index"
#define KEY_MAX_ID              "max_id"
#define KEY_RX_OFFSET           "rx_off"
#define KEY_TOMBSTONES          "tombs"

#define INBOX_PARTITION_SUBTYPE 0x41
#define BLOCK_SIZE              0x10000u
#define MAX_BLOCKS              32
#define BLOCKS_PER_MSG          ((LL_AUDIO_MAX_BYTES + BLOCK_SIZE - 1) / BLOCK_SIZE)
#define READBACK_CHUNK          1024

/* 存入 NVS 的索引项 */
typedef struct {
    uint32_t id;
    uint32_t size;
    uint32_t crc32;
    uint8_t state;          /* ll_msg_state_t */
    uint8_t block_count;
    uint8_t erased;         /* RECEIVING：已擦除的块数（按块列表顺序） */
    uint8_t blocks[BLOCKS_PER_MSG];
} record_t;

typedef struct {
    uint32_t id;
    uint32_t size;
    uint32_t crc32;
} tombstone_t;

static const char *TAG = "inbox_store";

static const esp_partition_t *s_partition;
static nvs_handle_t s_nvs;
static SemaphoreHandle_t s_lock;
static uint32_t s_block_total;
static uint32_t s_max_id;
static uint32_t s_rx_received;
static record_t s_records[INBOX_MAX_MSGS];  /* 按 ID 升序 */
static size_t s_count;
static tombstone_t s_tombstones[INBOX_TOMBSTONES];
static size_t s_tombstone_count;

static void lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

static esp_err_t save_index(void)
{
    esp_err_t ret;
    if (s_count == 0) {
        ret = nvs_erase_key(s_nvs, KEY_INDEX);
        if (ret == ESP_ERR_NVS_NOT_FOUND) ret = ESP_OK;
    } else {
        ret = nvs_set_blob(s_nvs, KEY_INDEX, s_records, s_count * sizeof(record_t));
    }
    if (ret == ESP_OK) ret = nvs_commit(s_nvs);
    if (ret != ESP_OK) ESP_LOGE(TAG, "save index failed: %s", esp_err_to_name(ret));
    return ret;
}

static esp_err_t save_tombstones(void)
{
    if (s_tombstone_count == 0) return ESP_OK;
    esp_err_t ret = nvs_set_blob(s_nvs, KEY_TOMBSTONES, s_tombstones,
                                 s_tombstone_count * sizeof(tombstone_t));
    if (ret == ESP_OK) ret = nvs_commit(s_nvs);
    return ret;
}

static record_t *find_record(uint32_t id)
{
    for (size_t i = 0; i < s_count; ++i) {
        if (s_records[i].id == id) return &s_records[i];
    }
    return NULL;
}

static const tombstone_t *find_tombstone(uint32_t id)
{
    for (size_t i = 0; i < s_tombstone_count; ++i) {
        if (s_tombstones[i].id == id) return &s_tombstones[i];
    }
    return NULL;
}

static void add_tombstone(const record_t *record)
{
    if (find_tombstone(record->id)) return;
    if (s_tombstone_count == INBOX_TOMBSTONES) {
        memmove(&s_tombstones[0], &s_tombstones[1],
                (INBOX_TOMBSTONES - 1) * sizeof(tombstone_t));
        s_tombstone_count--;
    }
    s_tombstones[s_tombstone_count++] =
        (tombstone_t){.id = record->id, .size = record->size, .crc32 = record->crc32};
}

/* 删除第 index 项（不保存）。完整的留言留下墓碑 */
static void remove_at(size_t index)
{
    if (s_records[index].state != LL_MSG_RECEIVING) add_tombstone(&s_records[index]);
    memmove(&s_records[index], &s_records[index + 1],
            (s_count - index - 1) * sizeof(record_t));
    s_count--;
}

static uint32_t free_blocks(void)
{
    uint32_t used = 0;
    for (size_t i = 0; i < s_count; ++i) used += s_records[i].block_count;
    return s_block_total > used ? s_block_total - used : 0;
}

/* 分配 count 个空闲块，写入 blocks */
static bool allocate_blocks(uint8_t *blocks, uint32_t count)
{
    bool used[MAX_BLOCKS] = {false};
    for (size_t i = 0; i < s_count; ++i) {
        for (uint32_t b = 0; b < s_records[i].block_count; ++b) {
            used[s_records[i].blocks[b]] = true;
        }
    }
    uint32_t got = 0;
    for (uint32_t b = 0; b < s_block_total && got < count; ++b) {
        if (!used[b]) blocks[got++] = (uint8_t)b;
    }
    return got == count;
}

static void to_info(const record_t *record, inbox_msg_t *out)
{
    out->id = record->id;
    out->size = record->size;
    out->crc32 = record->crc32;
    out->state = (ll_msg_state_t)record->state;
    out->received = record->state == LL_MSG_RECEIVING ? s_rx_received : record->size;
}

/* 留言内偏移 -> 分区内地址，len 截断到块边界 */
static uint32_t map_offset(const record_t *record, uint32_t offset, size_t *len)
{
    const uint32_t block = offset / BLOCK_SIZE;
    const uint32_t within = offset % BLOCK_SIZE;
    if (*len > BLOCK_SIZE - within) *len = BLOCK_SIZE - within;
    return record->blocks[block] * BLOCK_SIZE + within;
}

esp_err_t inbox_store_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    s_partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, INBOX_PARTITION_SUBTYPE,
                                           BOARD_INBOX_PARTITION_LABEL);
    if (!s_partition) {
        ESP_LOGE(TAG, "partition '%s' not found", BOARD_INBOX_PARTITION_LABEL);
        return ESP_ERR_NOT_FOUND;
    }
    s_block_total = s_partition->size / BLOCK_SIZE;
    if (s_block_total > MAX_BLOCKS) s_block_total = MAX_BLOCKS;

    esp_err_t ret = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &s_nvs);
    if (ret != ESP_OK) return ret;

    if (nvs_get_u32(s_nvs, KEY_MAX_ID, &s_max_id) != ESP_OK) s_max_id = 0;
    if (nvs_get_u32(s_nvs, KEY_RX_OFFSET, &s_rx_received) != ESP_OK) s_rx_received = 0;

    size_t size = sizeof(s_records);
    ret = nvs_get_blob(s_nvs, KEY_INDEX, s_records, &size);
    s_count = (ret == ESP_OK && size % sizeof(record_t) == 0) ? size / sizeof(record_t) : 0;

    size = sizeof(s_tombstones);
    ret = nvs_get_blob(s_nvs, KEY_TOMBSTONES, s_tombstones, &size);
    s_tombstone_count = (ret == ESP_OK) ? size / sizeof(tombstone_t) : 0;

    ESP_LOGI(TAG, "%u messages, %u unplayed, %lu/%lu blocks free, max id %lu",
             (unsigned)s_count, inbox_store_unplayed_count(), (unsigned long)free_blocks(),
             (unsigned long)s_block_total, (unsigned long)s_max_id);
    return ESP_OK;
}

uint32_t inbox_store_capacity(void)
{
    return s_block_total * BLOCK_SIZE;
}

size_t inbox_store_list(inbox_msg_t *out, size_t max)
{
    lock();
    size_t n = s_count < max ? s_count : max;
    for (size_t i = 0; i < n; ++i) to_info(&s_records[i], &out[i]);
    unlock();
    return n;
}

bool inbox_store_find(uint32_t id, inbox_msg_t *out)
{
    lock();
    const record_t *record = find_record(id);
    if (record && out) to_info(record, out);
    unlock();
    return record != NULL;
}

uint8_t inbox_store_unplayed_count(void)
{
    uint8_t n = 0;
    for (size_t i = 0; i < s_count; ++i) {
        if (s_records[i].state == LL_MSG_UNPLAYED) n++;
    }
    return n;
}

bool inbox_store_next_unplayed(inbox_msg_t *out)
{
    lock();
    bool found = false;
    for (size_t i = 0; i < s_count && !found; ++i) {
        if (s_records[i].state == LL_MSG_UNPLAYED) {
            to_info(&s_records[i], out);
            found = true;
        }
    }
    unlock();
    return found;
}

bool inbox_store_latest_played(inbox_msg_t *out)
{
    lock();
    bool found = false;
    for (size_t i = s_count; i > 0 && !found; --i) {
        if (s_records[i - 1].state == LL_MSG_PLAYED) {
            to_info(&s_records[i - 1], out);
            found = true;
        }
    }
    unlock();
    return found;
}

bool inbox_store_receiving(inbox_msg_t *out)
{
    lock();
    bool found = false;
    for (size_t i = 0; i < s_count && !found; ++i) {
        if (s_records[i].state == LL_MSG_RECEIVING) {
            if (out) to_info(&s_records[i], out);
            found = true;
        }
    }
    unlock();
    return found;
}

inbox_begin_result_t inbox_store_begin(uint32_t id, uint32_t size, uint32_t crc32)
{
    inbox_begin_result_t result = {.status = LL_OK};
    if (id == 0 || size % 2 != 0 || size < LL_AUDIO_MIN_BYTES || size > LL_AUDIO_MAX_BYTES) {
        result.status = LL_BAD_ARGUMENT;
        return result;
    }

    lock();
    record_t *existing = find_record(id);
    if (existing) {
        if (existing->size != size || existing->crc32 != crc32) {
            result.status = LL_BAD_ARGUMENT;
        } else if (existing->state != LL_MSG_RECEIVING) {
            result.already_stored = true;
        } else {
            result.resume_offset = s_rx_received;   /* 续传 */
        }
        unlock();
        return result;
    }
    if (id <= s_max_id) {
        result.status = LL_BAD_ARGUMENT;    /* ID 已经用过 */
        unlock();
        return result;
    }

    /* 同时只保留一条接收中留言：APP 是唯一发送方，由它决定顺序 */
    for (size_t i = 0; i < s_count; ++i) {
        if (s_records[i].state == LL_MSG_RECEIVING) {
            ESP_LOGW(TAG, "dropping unfinished message %lu", (unsigned long)s_records[i].id);
            remove_at(i);
            break;
        }
    }

    /* 空间或条数不足：按 ID 从小到大回收已播放留言 */
    const uint32_t needed = (size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    while (free_blocks() < needed || s_count >= INBOX_MAX_MSGS) {
        size_t victim = s_count;
        for (size_t i = 0; i < s_count; ++i) {
            if (s_records[i].state == LL_MSG_PLAYED) {
                victim = i;
                break;
            }
        }
        if (victim == s_count) break;
        ESP_LOGI(TAG, "reclaiming played message %lu", (unsigned long)s_records[victim].id);
        remove_at(victim);
        result.evicted++;
    }
    if (free_blocks() < needed || s_count >= INBOX_MAX_MSGS) {
        if (result.evicted) {
            save_index();
            save_tombstones();
        }
        result.status = LL_NO_SPACE;
        unlock();
        return result;
    }

    record_t record = {
        .id = id, .size = size, .crc32 = crc32, .state = LL_MSG_RECEIVING,
        .block_count = (uint8_t)needed,
    };
    allocate_blocks(record.blocks, needed);
    size_t pos = s_count;   /* 按 ID 升序插入（新 ID 一定最大，但保持通用） */
    while (pos > 0 && s_records[pos - 1].id > id) pos--;
    memmove(&s_records[pos + 1], &s_records[pos], (s_count - pos) * sizeof(record_t));
    s_records[pos] = record;
    s_count++;

    s_max_id = id;
    s_rx_received = 0;
    esp_err_t ret = nvs_set_u32(s_nvs, KEY_MAX_ID, s_max_id);
    if (ret == ESP_OK) ret = nvs_set_u32(s_nvs, KEY_RX_OFFSET, 0);
    if (ret == ESP_OK) ret = save_tombstones();
    if (ret == ESP_OK) ret = save_index();
    if (ret != ESP_OK) result.status = LL_IO_ERROR;
    unlock();
    ESP_LOGI(TAG, "message %lu: %lu bytes in %lu blocks", (unsigned long)id,
             (unsigned long)size, (unsigned long)needed);
    return result;
}

/* 擦除 record 的第 block 块（如果还没擦除）。调用者持锁 */
static esp_err_t ensure_erased(record_t *record, uint32_t block)
{
    while (record->erased <= block && record->erased < record->block_count) {
        const uint32_t address = record->blocks[record->erased] * BLOCK_SIZE;
        esp_err_t ret = esp_partition_erase_range(s_partition, address, BLOCK_SIZE);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "erase block failed: %s", esp_err_to_name(ret));
            return ret;
        }
        record->erased++;
        ret = save_index();
        if (ret != ESP_OK) return ret;
    }
    return ESP_OK;
}

esp_err_t inbox_store_prepare(uint32_t id, uint32_t offset)
{
    lock();
    record_t *record = find_record(id);
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    if (record && record->state == LL_MSG_RECEIVING) {
        ret = offset < record->size ? ensure_erased(record, offset / BLOCK_SIZE) : ESP_OK;
    }
    unlock();
    return ret;
}

esp_err_t inbox_store_write(uint32_t id, uint32_t offset, const void *data, size_t len)
{
    lock();
    record_t *record = find_record(id);
    esp_err_t ret = ESP_OK;
    if (!record || record->state != LL_MSG_RECEIVING) {
        ret = ESP_ERR_NOT_FOUND;
    } else if (offset + len > record->size) {
        ret = ESP_ERR_INVALID_SIZE;
    }
    const uint8_t *bytes = data;
    while (ret == ESP_OK && len > 0) {
        ret = ensure_erased(record, offset / BLOCK_SIZE);
        if (ret != ESP_OK) break;
        size_t part = len;
        const uint32_t address = map_offset(record, offset, &part);
        ret = esp_partition_write(s_partition, address, bytes, part);
        offset += part;
        bytes += part;
        len -= part;
    }
    unlock();
    return ret;
}

esp_err_t inbox_store_set_received(uint32_t id, uint32_t received)
{
    lock();
    const record_t *record = find_record(id);
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    if (record && record->state == LL_MSG_RECEIVING) {
        ret = ESP_OK;
        if (received != s_rx_received) {
            ret = nvs_set_u32(s_nvs, KEY_RX_OFFSET, received);
            if (ret == ESP_OK) ret = nvs_commit(s_nvs);
            if (ret == ESP_OK) s_rx_received = received;
        }
    }
    unlock();
    return ret;
}

static esp_err_t compute_crc(const record_t *record, uint32_t *crc_out)
{
    static uint8_t buffer[READBACK_CHUNK];
    uint32_t crc = 0;
    for (uint32_t offset = 0; offset < record->size;) {
        size_t len = record->size - offset;
        if (len > sizeof(buffer)) len = sizeof(buffer);
        const uint32_t address = map_offset(record, offset, &len);
        esp_err_t ret = esp_partition_read(s_partition, address, buffer, len);
        if (ret != ESP_OK) return ret;
        crc = ll_crc32(crc, buffer, len);
        offset += len;
    }
    *crc_out = crc;
    return ESP_OK;
}

ll_status_t inbox_store_commit(uint32_t id, uint32_t size, uint32_t crc32)
{
    lock();
    ll_status_t status;
    record_t *record = find_record(id);
    if (!record) {
        const tombstone_t *tombstone = find_tombstone(id);
        status = !tombstone ? LL_NOT_FOUND
                 : (tombstone->size == size && tombstone->crc32 == crc32) ? LL_OK
                                                                          : LL_CRC_MISMATCH;
    } else if (record->size != size || record->crc32 != crc32) {
        status = LL_CRC_MISMATCH;
    } else if (record->state != LL_MSG_RECEIVING) {
        status = LL_OK;     /* 重复提交 */
    } else if (s_rx_received != record->size) {
        status = LL_BAD_OFFSET; /* 还没收齐 */
    } else {
        uint32_t actual = 0;
        if (compute_crc(record, &actual) != ESP_OK) {
            status = LL_IO_ERROR;
        } else if (actual != record->crc32) {
            ESP_LOGW(TAG, "message %lu CRC mismatch (0x%08lx != 0x%08lx), dropped",
                     (unsigned long)id, (unsigned long)actual, (unsigned long)record->crc32);
            remove_at((size_t)(record - s_records));
            save_index();
            status = LL_CRC_MISMATCH;
        } else {
            record->state = LL_MSG_UNPLAYED;
            status = save_index() == ESP_OK ? LL_OK : LL_IO_ERROR;
        }
    }
    unlock();
    return status;
}

ll_status_t inbox_store_abort(uint32_t id)
{
    lock();
    record_t *record = find_record(id);
    ll_status_t status = LL_NOT_FOUND;
    if (record && record->state == LL_MSG_RECEIVING) {
        remove_at((size_t)(record - s_records));
        status = save_index() == ESP_OK ? LL_OK : LL_IO_ERROR;
    }
    unlock();
    return status;
}

ll_status_t inbox_store_delete(uint32_t id, uint32_t *deleted)
{
    uint32_t n = 0;
    ll_status_t status = LL_OK;
    lock();
    if (id == 0) {
        for (size_t i = 0; i < s_count;) {
            if (s_records[i].state == LL_MSG_PLAYED) {
                remove_at(i);
                n++;
            } else {
                ++i;
            }
        }
    } else {
        record_t *record = find_record(id);
        if (record) {
            remove_at((size_t)(record - s_records));
            n = 1;
        } else {
            status = LL_NOT_FOUND;
        }
    }
    if (n > 0) {
        esp_err_t ret = save_tombstones();
        if (ret == ESP_OK) ret = save_index();
        if (ret != ESP_OK) status = LL_IO_ERROR;
    }
    unlock();
    if (deleted) *deleted = n;
    return status;
}

ll_status_t inbox_store_set_played(uint32_t id, bool played)
{
    lock();
    record_t *record = find_record(id);
    ll_status_t status = LL_OK;
    if (!record || record->state == LL_MSG_RECEIVING) {
        status = LL_NOT_FOUND;
    } else {
        const uint8_t state = played ? LL_MSG_PLAYED : LL_MSG_UNPLAYED;
        if (record->state != state) {
            record->state = state;
            if (save_index() != ESP_OK) status = LL_IO_ERROR;
        }
    }
    unlock();
    return status;
}

esp_err_t inbox_store_read(uint32_t id, uint32_t offset, void *buffer, size_t len)
{
    lock();
    const record_t *record = find_record(id);
    record_t copy;
    esp_err_t ret = ESP_OK;
    if (!record || record->state == LL_MSG_RECEIVING) {
        ret = ESP_ERR_NOT_FOUND;
    } else if (offset + len > record->size) {
        ret = ESP_ERR_INVALID_SIZE;
    } else {
        copy = *record;
    }
    unlock();

    uint8_t *bytes = buffer;
    while (ret == ESP_OK && len > 0) {
        size_t part = len;
        const uint32_t address = map_offset(&copy, offset, &part);
        ret = esp_partition_read(s_partition, address, bytes, part);
        offset += part;
        bytes += part;
        len -= part;
    }
    return ret;
}

uint32_t inbox_store_max_id(void)
{
    return s_max_id;
}

esp_err_t inbox_store_reset(void)
{
    lock();
    s_count = 0;
    s_tombstone_count = 0;
    s_max_id = 0;
    s_rx_received = 0;
    nvs_erase_key(s_nvs, KEY_TOMBSTONES);
    nvs_erase_key(s_nvs, KEY_MAX_ID);
    nvs_erase_key(s_nvs, KEY_RX_OFFSET);
    esp_err_t ret = save_index();
    unlock();
    return ret;
}
