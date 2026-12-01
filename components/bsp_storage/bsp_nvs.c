#include "bsp_nvs.h"

#include "esp_log.h"
#include "nvs_flash.h"

static const char *TAG = "bsp_nvs";

static esp_err_t check(esp_err_t ret, const char *what, const char *key)
{
    if (ret != ESP_OK) ESP_LOGE(TAG, "%s '%s' failed: %s", what, key, esp_err_to_name(ret));
    return ret;
}

esp_err_t bsp_nvs_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS layout incompatible, erasing");
        ret = nvs_flash_erase();
        if (ret == ESP_OK) ret = nvs_flash_init();
    }
    return ret;
}

esp_err_t bsp_nvs_open(const char *name_space, nvs_handle_t *handle)
{
    return nvs_open(name_space, NVS_READWRITE, handle);
}

esp_err_t bsp_nvs_load(nvs_handle_t handle, const char *key, void *buffer, size_t *len)
{
    return nvs_get_blob(handle, key, buffer, len);
}

esp_err_t bsp_nvs_load_exact(nvs_handle_t handle, const char *key, void *buffer, size_t len)
{
    size_t size = len;
    esp_err_t ret = nvs_get_blob(handle, key, buffer, &size);
    if (ret == ESP_OK && size != len) ret = ESP_ERR_INVALID_SIZE;
    return ret;
}

esp_err_t bsp_nvs_save(nvs_handle_t handle, const char *key, const void *data, size_t len)
{
    if (len == 0) return bsp_nvs_erase(handle, key);
    esp_err_t ret = nvs_set_blob(handle, key, data, len);
    if (ret == ESP_OK) ret = nvs_commit(handle);
    return check(ret, "save", key);
}

uint32_t bsp_nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t fallback)
{
    uint32_t value = 0;
    return nvs_get_u32(handle, key, &value) == ESP_OK ? value : fallback;
}

esp_err_t bsp_nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value)
{
    esp_err_t ret = nvs_set_u32(handle, key, value);
    if (ret == ESP_OK) ret = nvs_commit(handle);
    return check(ret, "set", key);
}

uint8_t bsp_nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t fallback)
{
    uint8_t value = 0;
    return nvs_get_u8(handle, key, &value) == ESP_OK ? value : fallback;
}

esp_err_t bsp_nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value)
{
    esp_err_t ret = nvs_set_u8(handle, key, value);
    if (ret == ESP_OK) ret = nvs_commit(handle);
    return check(ret, "set", key);
}

esp_err_t bsp_nvs_erase(nvs_handle_t handle, const char *key)
{
    esp_err_t ret = nvs_erase_key(handle, key);
    if (ret == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (ret == ESP_OK) ret = nvs_commit(handle);
    return check(ret, "erase", key);
}
