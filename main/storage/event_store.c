#include "event_store.h"

#include "esp32s3_nvs.h"
#include "bsp_util.h"
#include "esp_log.h"

#define NVS_NAMESPACE   "ll_evt"
#define KEY_NEXT_ID     "next_id"
#define KEY_QUEUE       "queue"

static const char *TAG = "event_store";

static nvs_handle_t s_nvs;
static uint32_t s_next_id = 1;
static hello_record_t s_queue[EVENT_STORE_CAPACITY];
static size_t s_count;

static esp_err_t save_queue(void)
{
    return esp32s3_nvs_save(s_nvs, KEY_QUEUE, s_queue, s_count * sizeof(hello_record_t));
}

esp_err_t event_store_init(void)
{
    esp_err_t ret = esp32s3_nvs_open(NVS_NAMESPACE, &s_nvs);
    if (ret != ESP_OK) return ret;

    s_next_id = esp32s3_nvs_get_u32(s_nvs, KEY_NEXT_ID, 1);
    size_t size = sizeof(s_queue);
    ret = esp32s3_nvs_load(s_nvs, KEY_QUEUE, s_queue, &size);
    s_count = (ret == ESP_OK && size % sizeof(hello_record_t) == 0)
                  ? size / sizeof(hello_record_t)
                  : 0;
    ESP_LOGI(TAG, "%u pending HELLO, next id %lu", (unsigned)s_count,
             (unsigned long)s_next_id);
    return ESP_OK;
}

esp_err_t event_store_add(uint32_t uptime_ms, uint32_t battery_mv, hello_record_t *out)
{
    if (s_count >= EVENT_STORE_CAPACITY) return ESP_ERR_NO_MEM;
    if (s_next_id == UINT32_MAX) return ESP_ERR_INVALID_SIZE;  /* 不回绕 */

    const hello_record_t record = {
        .id = s_next_id,
        .uptime_ms = uptime_ms,
        .battery_mv = battery_mv,
    };
    /* 先推进并保存 ID：即使随后掉电，这个 ID 也不会被再次使用 */
    esp_err_t ret = esp32s3_nvs_set_u32(s_nvs, KEY_NEXT_ID, s_next_id + 1);
    if (ret != ESP_OK) return ret;
    s_queue[s_count++] = record;
    ret = save_queue();
    if (ret != ESP_OK) {
        s_count--;
        return ret;
    }
    s_next_id++;
    if (out) *out = record;
    return ESP_OK;
}

size_t event_store_count(void)
{
    return s_count;
}

bool event_store_get(size_t index, hello_record_t *out)
{
    if (index >= s_count) return false;
    *out = s_queue[index];
    return true;
}

bool event_store_ack(uint32_t id)
{
    for (size_t i = 0; i < s_count; ++i) {
        if (s_queue[i].id != id) continue;
        s_count = BSP_ARRAY_REMOVE(s_queue, s_count, i);
        save_queue();
        return true;
    }
    return false;
}

esp_err_t event_store_clear(void)
{
    s_count = 0;
    return save_queue();
}
