#include "bsp_power.h"

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define LOG_FLUSH_MS    50

static const char *TAG = "bsp_power";

bool bsp_power_woken_by_pin(void)
{
    const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    return cause == ESP_SLEEP_WAKEUP_EXT0 || cause == ESP_SLEEP_WAKEUP_EXT1;
}

void bsp_power_deep_sleep(uint64_t pin_mask, bool wake_low, const char *reason)
{
    /* 睡眠期间用 RTC 上拉 / 下拉把唤醒引脚保持在非唤醒电平 */
    for (int pin = 0; pin < GPIO_NUM_MAX; ++pin) {
        if (!(pin_mask & (1ULL << pin)) || !rtc_gpio_is_valid_gpio(pin)) continue;
        rtc_gpio_init(pin);
        rtc_gpio_set_direction(pin, RTC_GPIO_MODE_INPUT_ONLY);
        if (wake_low) {
            rtc_gpio_pullup_en(pin);
            rtc_gpio_pulldown_dis(pin);
        } else {
            rtc_gpio_pulldown_en(pin);
            rtc_gpio_pullup_dis(pin);
        }
    }
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_sleep_enable_ext1_wakeup(pin_mask,
                                 wake_low ? ESP_EXT1_WAKEUP_ANY_LOW : ESP_EXT1_WAKEUP_ANY_HIGH);
    ESP_LOGI(TAG, "entering deep sleep (%s)", reason ? reason : "-");
    vTaskDelay(pdMS_TO_TICKS(LOG_FLUSH_MS));
    esp_deep_sleep_start();
}

void bsp_power_restart(void)
{
    vTaskDelay(pdMS_TO_TICKS(LOG_FLUSH_MS));
    esp_restart();
}

uint32_t bsp_power_flash_size(void)
{
    uint32_t bytes = 0;
    return esp_flash_get_size(NULL, &bytes) == ESP_OK ? bytes : 0;
}
