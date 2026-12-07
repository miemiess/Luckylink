/*
 * LuckyLink 挂坠固件（产品 PCB）。编译烧录和实测见 Docs/产品板指南.md，
 * 功能定义见 Docs/LuckyLink开发规范-v0.2.md。
 *
 * 启动顺序：板级硬件 → Flash 容量检查 → NVS → 业务控制器（内部启动各业务任务）→ 低功耗 → 调试控制台。
 * 分层：驱动来自 ESP32S3_Luca_BSP 库；components/bsp_board 是本板的引脚表和装配；main/ 是业务层。见 README。
 */
#include "app_config.h"
#include "app_controller.h"
#include "bsp_board.h"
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
        bsp_ota_boot_guard_fail("board init failed");
        return;
    }
    ESP_LOGI(TAG, "board %s: key1=hello  key2 short=play / hold=record  both 8s=factory reset",
             BOARD_HW_NAME);

    /* 分区表保护程序：核对物理 Flash 容量、分区对齐与无重叠、业务数据区与双 OTA 槽安全隔离 */
    static const bsp_ota_protected_data_t protected_data[] = {
        {.label = APP_CLIP_PARTITION_LABEL,
         .subtype = APP_CLIP_PARTITION_SUBTYPE,
         .min_bytes = APP_CLIP_PARTITION_MIN_BYTES},
        {.label = APP_INBOX_PARTITION_LABEL,
         .subtype = APP_INBOX_PARTITION_SUBTYPE,
         .min_bytes = APP_INBOX_PARTITION_MIN_BYTES},
    };
    bsp_ota_diag_t ota_diag;
    ret = bsp_board_verify_partitions(protected_data, BSP_ARRAY_SIZE(protected_data), &ota_diag);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "partition protection check failed (%s), refusing to start",
                 esp_err_to_name(ret));
        return;
    }
    ESP_LOGI(TAG, "flash %lu MB, running '%s' (pending_verify=%d), next OTA '%s'",
             (unsigned long)(ota_diag.flash_bytes >> 20), ota_diag.running_label,
             ota_diag.pending_verify, ota_diag.target_label);

    ret = esp32s3_nvs_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(ret));
        bsp_ota_boot_guard_fail("NVS init failed");
        return;
    }

    ret = app_controller_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "controller start failed: %s", esp_err_to_name(ret));
        bsp_ota_boot_guard_fail("controller start failed");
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
