#include "bsp_led.h"

#include "driver/gpio.h"

static bsp_led_config_t s_leds[BSP_LED_MAX];
static int s_count;

esp_err_t bsp_led_init(const bsp_led_config_t *leds, int count)
{
    if (!leds || count <= 0 || count > BSP_LED_MAX) return ESP_ERR_INVALID_ARG;
    for (int i = 0; i < count; ++i) {
        const int off = !leds[i].on_level;
        gpio_set_level(leds[i].gpio, off);
        const gpio_config_t config = {
            .pin_bit_mask = 1ULL << leds[i].gpio,
            .mode = GPIO_MODE_OUTPUT,
        };
        esp_err_t ret = gpio_config(&config);
        if (ret != ESP_OK) return ret;
        gpio_set_level(leds[i].gpio, off);
        s_leds[i] = leds[i];
    }
    s_count = count;
    return ESP_OK;
}

void bsp_led_set(int index, bool on)
{
    if (index < 0 || index >= s_count) return;
    gpio_set_level(s_leds[index].gpio, on ? s_leds[index].on_level : !s_leds[index].on_level);
}

void bsp_led_all_off(void)
{
    for (int i = 0; i < s_count; ++i) bsp_led_set(i, false);
}
