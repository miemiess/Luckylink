/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
/* Includes */
#include "common.h"
#include "gap.h"
#include "gatt_svc.h"
#include "heart_rate.h"
#include "led.h"
#include "lcd.h"

/* Library function declarations */
void ble_store_config_init(void);

/* Private function declarations */
static void on_stack_reset(int reason);
static void on_stack_sync(void);
static void nimble_host_config_init(void);
static void nimble_host_task(void *param);

/* Private functions */
/*
 *  Stack event callback functions
 *      - on_stack_reset is called when host resets BLE stack due to errors
 *      - on_stack_sync is called when host has synced with controller
 */
static void on_stack_reset(int reason) {
    /* On reset, print reset reason to console */
    ESP_LOGI(TAG, "nimble stack reset, reset reason: %d", reason);
}

static void on_stack_sync(void) {
    /* On stack sync, do advertising initialization */
    adv_init();
}

static void nimble_host_config_init(void) {
    /* Set host callbacks */
    ble_hs_cfg.reset_cb = on_stack_reset;
    ble_hs_cfg.sync_cb = on_stack_sync;
    ble_hs_cfg.gatts_register_cb = gatt_svr_register_cb;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    /* Store host configuration */
    ble_store_config_init();
}

static void nimble_host_task(void *param) {
    /* Task entry log */
    ESP_LOGI(TAG, "nimble host task has been started!");

    /* This function won't return until nimble_port_stop() is executed */
    nimble_port_run();

    /* Clean up at exit */
    nimble_port_freertos_deinit();
}

static void heart_rate_task(void *param) {
    /* Task entry log */
    ESP_LOGI(TAG, "heart rate task has been started!");

    /* Loop forever */
    while (1) {
        /* Update heart rate value every 1 second */
        update_heart_rate();
        ESP_LOGI(TAG, "heart rate updated to %d", get_heart_rate());

        /* Send heart rate indication if enabled */
        send_heart_rate_indication();

        /* Sleep */
        vTaskDelay(HEART_RATE_TASK_PERIOD);
    }

    /* Clean up at exit */
    vTaskDelete(NULL);
}

/* LED blink task: toggle LED every 1 s, used to verify flashing */
#define LED_BLINK_PERIOD_MS 1000

static void led_blink_task(void *param) {
    ESP_LOGI(TAG, "led blink task has been started!");

    while (1) {
        if (get_led_state()) {
            led_off();
        } else {
            led_on();
        }
        vTaskDelay(pdMS_TO_TICKS(LED_BLINK_PERIOD_MS));
    }

    vTaskDelete(NULL);
}

/* LCD boot screen: centered "Test success" plus a color check row.
 * The three blocks must look red, green and blue from left to right. */
static void lcd_show_boot_screen(void) {
    lcd_clear(LCD_BLACK);
    lcd_show_string((LCD_WIDTH - 12 * 16) / 2, (LCD_HEIGHT - 32) / 2,
                    "Test success", 32, LCD_WHITE);

    lcd_fill(60, 180, 99, 199, LCD_RED);
    lcd_fill(140, 180, 179, 199, LCD_GREEN);
    lcd_fill(220, 180, 259, 199, LCD_BLUE);
    lcd_show_string(68, 204, "RED", 16, LCD_WHITE);
    lcd_show_string(140, 204, "GREEN", 16, LCD_WHITE);
    lcd_show_string(224, 204, "BLUE", 16, LCD_WHITE);
}

void app_main(void) {
    /* Local variables */
    BaseType_t rc = 0;
    esp_err_t ret;

    /* LED initialization */
    led_init();

    /* Show the boot screen independently of BLE initialization. */
    ret = lcd_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LCD init failed: %s", esp_err_to_name(ret));
    } else {
        lcd_show_boot_screen();
    }

    /* Start LED blink task first so it runs even if BLE init fails */
    rc = xTaskCreate(led_blink_task, "LED Blink", 2 * 1024, NULL, 3, NULL);
    if (rc != pdPASS) {
        ESP_LOGE(TAG, "failed to create led blink task");
    }

    /*
     * NVS flash initialization
     * Dependency of BLE stack to store configurations
     */
    ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "failed to initialize nvs flash, error code: %d ", ret);
        return;
    }

    /* NimBLE stack initialization */
    ret = nimble_port_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "failed to initialize nimble stack, error code: %d ",
                 ret);
        return;
    }

#if CONFIG_BT_NIMBLE_GAP_SERVICE
    /* GAP service initialization */
    rc = gap_init();
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to initialize GAP service, error code: %d", rc);
        nimble_port_deinit();
        return;
    }
#endif

    /* GATT server initialization */
    rc = gatt_svc_init();
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to initialize GATT server, error code: %d", rc);
        nimble_port_deinit();
        return;
    }

    /* NimBLE host configuration initialization */
    nimble_host_config_init();

    /* Start NimBLE host task thread and return */
    nimble_port_freertos_init(nimble_host_task);

    rc = xTaskCreate(heart_rate_task, "Heart Rate", 4 * 1024, NULL, 5, NULL);
    if (rc != pdPASS) {
        ESP_LOGE(TAG, "failed to create heart rate task");
        return;
    }
    return;
}
