#include "bsp_partition.h"

#include "esp_log.h"

static const char *TAG = "bsp_partition";

const esp_partition_t *bsp_partition_find(uint8_t subtype, const char *label)
{
    const esp_partition_t *partition =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, subtype, label);
    if (!partition) ESP_LOGE(TAG, "partition '%s' (subtype 0x%02x) not found", label, subtype);
    return partition;
}

esp_err_t bsp_partition_erase(const esp_partition_t *partition, uint32_t offset, uint32_t len)
{
    if (!partition) return ESP_ERR_INVALID_ARG;
    uint32_t end = offset + (len + BSP_FLASH_SECTOR_SIZE - 1) / BSP_FLASH_SECTOR_SIZE *
                                BSP_FLASH_SECTOR_SIZE;
    if (end > partition->size) end = partition->size;
    if (end <= offset) return ESP_OK;
    esp_err_t ret = esp_partition_erase_range(partition, offset, end - offset);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "erase '%s' 0x%lx+0x%lx failed: %s", partition->label,
                 (unsigned long)offset, (unsigned long)(end - offset), esp_err_to_name(ret));
    }
    return ret;
}
