#include "inbox_store.h"

#include "app_config.h"
#include "esp32s3_nvs.h"
#include "esp32s3_partition.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define NVS_NAMESPACE           "ll_inbox"
#define KEY_INDEX               "index"
#define KEY_VERSION             "ver"
#define KEY_MAX_ID              "max_id"
#define KEY_RX_OFFSET           "rx_off"
#define KEY_TOMBSTONES          "tombs"

#define BLOCK_SIZE              0x10000u
#define MAX_BLOCKS              32
#define BLOCKS_PER_MSG          BSP_DIV_ROUND_UP(LL_AUDIO_MAX_BYTES, BLOCK_SIZE)
#define READBACK_CHUNK          1024
#define LEGACY_STATE_PLAYED     2       /* 旧固件的“已播放”状态，升级后视为已删除 */

/* 存入 NVS 的索引项。数组顺序就是播放顺序，接收中的留言排在最后 */
typedef struct {
    uint32_t id;
    uint32_t size;
    uint32_t crc32;
    uint8_t state;          /* LL_MSG_RECEIVING / LL_MSG_QUEUED */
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
static uint32_t s_version;
static uint32_t s_max_id;
static uint32_t s_rx_received;
static record_t s_records[INBOX_MAX_MSGS];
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
    esp_err_t ret = esp32s3_nvs_save(s_nvs, KEY_INDEX, s_records, s_count * sizeof(record_t));
    if (ret == ESP_OK) ret = esp32s3_nvs_set_u32(s_nvs, KEY_VERSION, s_version);
    return ret;
}

static esp_err_t save_tombstones(void)
{
    if (s_tombstone_count == 0) return ESP_OK;
    return esp32s3_nvs_save(s_nvs, KEY_TOMBSTONES, s_tombstones,
                        s_tombstone_count * sizeof(tombstone_t));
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

static bool is_receiving(const record_t *record)
{
    return record && record->state == LL_MSG_RECEIVING;
}

static bool is_queued(const record_t *record)
{
    return record && record->state == LL_MSG_QUEUED;
}

static void add_tombstone(const record_t *record)
{
    if (find_tombstone(record->id)) return;
    if (s_tombstone_count == INBOX_TOMBSTONES) {
        s_tombstone_count = BSP_ARRAY_REMOVE(s_tombstones, s_tombstone_count, 0);
    }
    s_tombstones[s_tombstone_count++] =
        (tombstone_t){.id = record->id, .size = record->size, .crc32 = record->crc32};
}

/* 删除第 index 项（不保存）。完整的留言留下墓碑 */
static void remove_at(size_t index)
{
    if (!is_receiving(&s_records[index])) add_tombstone(&s_records[index]);
    s_count = BSP_ARRAY_REMOVE(s_records, s_count, index);
}

static record_t *receiving_record(void)
{
    return s_count > 0 && is_receiving(&s_records[s_count - 1]) ? &s_records[s_count - 1]
                                                                : NULL;
}

static size_t queued_count(void)
{
    size_t n = 0;
    for (size_t i = 0; i < s_count; ++i) n += is_queued(&s_records[i]);
    return n;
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
        for (uint32_t b = 0; b < s_records[i].block_count; ++b) used[s_records[i].blocks[b]] = true;
    }
    uint32_t got = 0;
    for (uint32_t b = 0; b < s_block_total && got < count; ++b) {
        if (!used[b]) blocks[got++] = (uint8_t)b;
    }
    return got == count;
}

static void to_info(size_t index, inbox_msg_t *out)
{
    const record_t *record = &s_records[index];
    const bool receiving = is_receiving(record);
    *out = (inbox_msg_t){
        .id = record->id,
        .size = record->size,
        .crc32 = record->crc32,
        .state = (ll_msg_state_t)record->state,
        .received = receiving ? s_rx_received : record->size,
        .position = receiving ? 0xFF : (uint8_t)index,
    };
}

/* 留言内偏移 -> 分区内地址，len 截断到块边界 */
static uint32_t map_offset(const record_t *record, uint32_t offset, size_t *len)
{
    const uint32_t within = offset % BLOCK_SIZE;
    if (*len > BLOCK_SIZE - within) *len = BLOCK_SIZE - within;
    return record->blocks[offset / BLOCK_SIZE] * BLOCK_SIZE + within;
}

/* 按块读写留言数据（跨块时分段） */
static esp_err_t access_data(const record_t *record, uint32_t offset, void *data, size_t len,
                             bool write)
{
    uint8_t *bytes = data;
    esp_err_t ret = ESP_OK;
    while (ret == ESP_OK && len > 0) {
        size_t part = len;
        const uint32_t address = map_offset(record, offset, &part);
        ret = write ? esp_partition_write(s_partition, address, bytes, part)
                    : esp_partition_read(s_partition, address, bytes, part);
        offset += part;
        bytes += part;
        len -= part;
    }
    return ret;
}

esp_err_t inbox_store_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    s_partition = esp32s3_partition_find(APP_INBOX_PARTITION_SUBTYPE, APP_INBOX_PARTITION_LABEL);
    if (!s_partition) return ESP_ERR_NOT_FOUND;
    s_block_total = BSP_MIN(s_partition->size / BLOCK_SIZE, (uint32_t)MAX_BLOCKS);

    esp_err_t ret = esp32s3_nvs_open(NVS_NAMESPACE, &s_nvs);
    if (ret != ESP_OK) return ret;
    s_version = esp32s3_nvs_get_u32(s_nvs, KEY_VERSION, 0);
    s_max_id = esp32s3_nvs_get_u32(s_nvs, KEY_MAX_ID, 0);
    s_rx_received = esp32s3_nvs_get_u32(s_nvs, KEY_RX_OFFSET, 0);

    size_t size = sizeof(s_records);
    ret = esp32s3_nvs_load(s_nvs, KEY_INDEX, s_records, &size);
    s_count = (ret == ESP_OK && size % sizeof(record_t) == 0) ? size / sizeof(record_t) : 0;
    size = sizeof(s_tombstones);
    ret = esp32s3_nvs_load(s_nvs, KEY_TOMBSTONES, s_tombstones, &size);
    s_tombstone_count = (ret == ESP_OK) ? size / sizeof(tombstone_t) : 0;

    /* 旧固件留下的“已播放”留言：按新规则播完即删除 */
    bool changed = false;
    for (size_t i = 0; i < s_count;) {
        if (s_records[i].state == LEGACY_STATE_PLAYED) {
            remove_at(i);
            changed = true;
        } else {
            ++i;
        }
    }
    /* 接收中的留言必须排在最后（播放列表在前） */
    for (size_t i = 0; i + 1 < s_count; ++i) {
        if (is_receiving(&s_records[i])) {
            const record_t receiving = s_records[i];
            memmove(&s_records[i], &s_records[i + 1], (s_count - i - 1) * sizeof(record_t));
            s_records[s_count - 1] = receiving;
            changed = true;
            break;
        }
    }
    if (changed) {
        s_version++;
        save_index();
        save_tombstones();
    }

    ESP_LOGI(TAG, "playlist v%lu: %u queued, %lu/%lu blocks free, max id %lu",
             (unsigned long)s_version, (unsigned)queued_count(), (unsigned long)free_blocks(),
             (unsigned long)s_block_total, (unsigned long)s_max_id);
    return ESP_OK;
}

uint32_t inbox_store_capacity(void)
{
    return s_block_total * BLOCK_SIZE;
}

uint32_t inbox_store_version(void)
{
    return s_version;
}

size_t inbox_store_list(inbox_msg_t *out, size_t max)
{
    lock();
    const size_t n = BSP_MIN(s_count, max);
    for (size_t i = 0; i < n; ++i) to_info(i, &out[i]);
    unlock();
    return n;
}

bool inbox_store_find(uint32_t id, inbox_msg_t *out)
{
    lock();
    const record_t *record = find_record(id);
    if (record && out) to_info((size_t)(record - s_records), out);
    unlock();
    return record != NULL;
}

uint8_t inbox_store_queued_count(void)
{
    lock();
    const uint8_t n = (uint8_t)queued_count();
    unlock();
    return n;
}

bool inbox_store_head(inbox_msg_t *out)
{
    lock();
    const bool found = s_count > 0 && is_queued(&s_records[0]);
    if (found) to_info(0, out);
    unlock();
    return found;
}

bool inbox_store_receiving(inbox_msg_t *out)
{
    lock();
    const record_t *record = receiving_record();
    if (record && out) to_info(s_count - 1, out);
    unlock();
    return record != NULL;
}

inbox_begin_result_t inbox_store_begin(uint32_t id, uint32_t size, uint32_t crc32)
{
    inbox_begin_result_t result = {.status = LL_OK};
    if (id == 0 || size % 2 != 0 || size < LL_AUDIO_MIN_BYTES || size > LL_AUDIO_MAX_BYTES) {
        result.status = LL_BAD_ARGUMENT;
        return result;
    }

    lock();
    const record_t *existing = find_record(id);
    const tombstone_t *tombstone = find_tombstone(id);
    if (existing) {
        if (existing->size != size || existing->crc32 != crc32) {
            result.status = LL_BAD_ARGUMENT;
        } else if (!is_receiving(existing)) {
            result.already_stored = true;
        } else {
            result.resume_offset = s_rx_received;   /* 续传 */
        }
        goto out;
    }
    if (id <= s_max_id) {
        /* ID 已经用过；如果是已提交后删除的留言，按已保存回答，避免 APP 重复发送 */
        if (tombstone && tombstone->size == size && tombstone->crc32 == crc32) {
            result.already_stored = true;
        } else {
            result.status = LL_BAD_ARGUMENT;
        }
        goto out;
    }

    /* 同时只保留一条接收中留言：APP 是唯一发送方，由它决定顺序 */
    const record_t *unfinished = receiving_record();
    if (unfinished) {
        ESP_LOGW(TAG, "dropping unfinished message %lu", (unsigned long)unfinished->id);
        remove_at(s_count - 1);
    }

    /* 挂坠不自动删除留言：空间或条数不够就拒绝 */
    const uint32_t needed = BSP_DIV_ROUND_UP(size, BLOCK_SIZE);
    if (free_blocks() < needed || s_count >= INBOX_MAX_MSGS) {
        result.status = LL_NO_SPACE;
        save_index();
        goto out;
    }

    record_t *record = &s_records[s_count++];
    *record = (record_t){
        .id = id, .size = size, .crc32 = crc32, .state = LL_MSG_RECEIVING,
        .block_count = (uint8_t)needed,
    };
    allocate_blocks(record->blocks, needed);
    s_max_id = id;
    s_rx_received = 0;
    esp_err_t ret = esp32s3_nvs_set_u32(s_nvs, KEY_MAX_ID, s_max_id);
    if (ret == ESP_OK) ret = esp32s3_nvs_set_u32(s_nvs, KEY_RX_OFFSET, 0);
    if (ret == ESP_OK) ret = save_index();
    if (ret != ESP_OK) result.status = LL_IO_ERROR;
    ESP_LOGI(TAG, "message %lu: %lu bytes in %lu blocks", (unsigned long)id,
             (unsigned long)size, (unsigned long)needed);
out:
    unlock();
    return result;
}

/* 擦除 record 的第 block 块（如果还没擦除）。调用者持锁 */
static esp_err_t ensure_erased(record_t *record, uint32_t block)
{
    while (record->erased <= block && record->erased < record->block_count) {
        esp_err_t ret = esp32s3_partition_erase(s_partition,
                                            record->blocks[record->erased] * BLOCK_SIZE,
                                            BLOCK_SIZE);
        if (ret != ESP_OK) return ret;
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
    if (is_receiving(record)) {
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
    if (!is_receiving(record)) {
        ret = ESP_ERR_NOT_FOUND;
    } else if (offset + len > record->size) {
        ret = ESP_ERR_INVALID_SIZE;
    } else if (len > 0) {
        /* 一个包最多跨一个块边界：先擦除末尾所在的块 */
        ret = ensure_erased(record, (offset + len - 1) / BLOCK_SIZE);
        if (ret == ESP_OK) ret = access_data(record, offset, (void *)data, len, true);
    }
    unlock();
    return ret;
}

esp_err_t inbox_store_set_received(uint32_t id, uint32_t received)
{
    lock();
    const record_t *record = find_record(id);
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    if (is_receiving(record)) {
        ret = ESP_OK;
        if (received != s_rx_received) {
            ret = esp32s3_nvs_set_u32(s_nvs, KEY_RX_OFFSET, received);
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
        const size_t len = BSP_MIN(record->size - offset, sizeof(buffer));
        esp_err_t ret = access_data(record, offset, buffer, len, false);
        if (ret != ESP_OK) return ret;
        crc = bsp_crc32(crc, buffer, len);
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
    } else if (!is_receiving(record)) {
        status = LL_OK;         /* 重复提交 */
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
            /* 接收中的留言本来就排在最后，改为 QUEUED 即加入播放列表末尾 */
            record->state = LL_MSG_QUEUED;
            s_version++;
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
    if (is_receiving(record)) {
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
            if (is_queued(&s_records[i])) {
                remove_at(i);
                n++;
            } else {
                ++i;
            }
        }
    } else {
        record_t *record = find_record(id);
        if (is_queued(record)) {
            remove_at((size_t)(record - s_records));
            n = 1;
        } else {
            status = LL_NOT_FOUND;
        }
    }
    if (n > 0) {
        s_version++;
        esp_err_t ret = save_tombstones();
        if (ret == ESP_OK) ret = save_index();
        if (ret != ESP_OK) status = LL_IO_ERROR;
    }
    unlock();
    if (deleted) *deleted = n;
    return status;
}

ll_status_t inbox_store_move(uint32_t id, uint32_t position, uint32_t version)
{
    lock();
    ll_status_t status = LL_OK;
    record_t *record = find_record(id);
    if (version != s_version) {
        status = LL_STALE_LIST;
    } else if (!is_queued(record)) {
        status = LL_NOT_FOUND;
    } else {
        const size_t queued = queued_count();
        const size_t from = (size_t)(record - s_records);
        const size_t to = position < queued ? position : queued - 1;
        if (from != to) {
            const record_t moving = *record;
            if (from < to) {
                memmove(&s_records[from], &s_records[from + 1], (to - from) * sizeof(record_t));
            } else {
                memmove(&s_records[to + 1], &s_records[to], (from - to) * sizeof(record_t));
            }
            s_records[to] = moving;
            s_version++;
            if (save_index() != ESP_OK) status = LL_IO_ERROR;
        }
    }
    unlock();
    return status;
}

esp_err_t inbox_store_read(uint32_t id, uint32_t offset, void *buffer, size_t len)
{
    /* 只在锁内复制索引项，读 Flash 不持锁（播放任务读取时不挡住控制器） */
    lock();
    const record_t *record = find_record(id);
    record_t copy;
    esp_err_t ret = ESP_OK;
    if (!record || is_receiving(record)) {
        ret = ESP_ERR_NOT_FOUND;
    } else if (offset + len > record->size) {
        ret = ESP_ERR_INVALID_SIZE;
    } else {
        copy = *record;
    }
    unlock();
    return ret == ESP_OK ? access_data(&copy, offset, buffer, len, false) : ret;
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
    s_version++;
    esp32s3_nvs_erase(s_nvs, KEY_TOMBSTONES);
    esp32s3_nvs_erase(s_nvs, KEY_MAX_ID);
    esp32s3_nvs_erase(s_nvs, KEY_RX_OFFSET);
    esp_err_t ret = save_index();
    unlock();
    return ret;
}
