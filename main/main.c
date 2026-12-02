/*
 * LuckyLink 挂坠固件（产品 PCB）。编译烧录和实测见 Docs/产品板指南.md，
 * 功能定义见 Docs/LuckyLink开发规范-v0.2.md。
 *
 * 启动顺序：板级硬件 → Flash 容量检查 → NVS → 业务控制器（内部启动各业务任务）→ 低功耗 → 调试控制台。
 * 分层：驱动来自 ESP32S3_Luca_BSP 库；components/bsp_board 是本板的引脚表和装配；main/ 是业务层。见 README。
 */
#include "app_config.h"
#include "app_controller.h"
#include "esp32s3_nvs.h"
#include "debug_console.h"
#include "esp_log.h"

static const char *TAG = "main";

void app_main(void)
{
    /* 板级硬件：第一件事是让录音灯保持熄灭 */
    esp_err_t ret = bsp_board_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "board init failed: %s", esp_err_to_name(ret));
        return;
    }
    ESP_LOGI(TAG, "board %s: key1=hello  key2 short=play / hold=record  both 8s=factory reset",
             BOARD_HW_NAME);

    /* 规范要求启动时核对实际 Flash 容量 */
    const uint32_t flash_bytes = esp32s3_power_flash_size();
    ESP_LOGI(TAG, "flash size %lu MB", (unsigned long)(flash_bytes >> 20));
    if (flash_bytes != 0 && flash_bytes < BOARD_FLASH_MIN_BYTES) {
        ESP_LOGE(TAG, "flash smaller than the partition layout, refusing to start");
        return;
    }

    ret = esp32s3_nvs_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(ret));
        return;
    }

    ret = app_controller_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "controller start failed: %s", esp_err_to_name(ret));
        return;
    }

    /* 低功耗（规范第 11 节）：空闲自动浅睡，按键唤醒。失败只影响续航，不影响功能 */
    ret = bsp_board_low_power_init();
    if (ret == ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGI(TAG, "light sleep disabled by board config");
    } else if (ret != ESP_OK) {
        ESP_LOGW(TAG, "light sleep not enabled: %s", esp_err_to_name(ret));
    }

#if BOARD_DEBUG_CONSOLE
    debug_console_start();
#endif
}
