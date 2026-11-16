/*
 * LuckyLink 功能演示固件（正点原子 DNESP32S3 开发板）。
 * 功能定义见 Docs/LuckyLink开发规范-v0.2.md，开发板上的硬件对应关系见 README.md。
 */
#include "app_controller.h"
#include "board.h"
#include "board_config.h"
#include "dashboard.h"
#include "debug_console.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "nvs_flash.h"

static const char *TAG = "main";

void app_main(void)
{
    /* 板级硬件：第一件事是让录音灯保持熄灭 */
    esp_err_t ret = board_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "board init failed: %s", esp_err_to_name(ret));
        return;
    }
    /* 从这里开始，日志同时显示在 LCD 的调试信息区 */
    dashboard_log_init();
    ESP_LOGI(TAG, "KEY0=hello  KEY1 short=play / hold=record  BOOT 5s=pairing");

    /* 规范要求启动时核对实际 Flash 容量（本固件按 4MB 布局） */
    uint32_t flash_bytes = 0;
    if (esp_flash_get_size(NULL, &flash_bytes) == ESP_OK) {
        ESP_LOGI(TAG, "flash size %lu MB", (unsigned long)(flash_bytes >> 20));
        if (flash_bytes < 4 * 1024 * 1024) {
            ESP_LOGE(TAG, "flash smaller than the 4MB layout, refusing to start");
            return;
        }
    }

    ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(ret));
        return;
    }

    ret = app_controller_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "controller start failed: %s", esp_err_to_name(ret));
        return;
    }

    dashboard_start();
#if BOARD_DEBUG_CONSOLE
    debug_console_start();
#endif
}
