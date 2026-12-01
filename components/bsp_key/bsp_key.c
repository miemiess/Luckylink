#include "bsp_key.h"

#include "driver/gpio.h"
#include "driver/rtc_io.h"

static bsp_key_config_t s_keys[BSP_KEY_MAX];
static int s_count;

esp_err_t bsp_key_init(const bsp_key_config_t *keys, int count)
{
    if (!keys || count <= 0 || count > BSP_KEY_MAX) return ESP_ERR_INVALID_ARG;
    for (int i = 0; i < count; ++i) {
        const bsp_key_config_t *key = &keys[i];
        if (rtc_gpio_is_valid_gpio(key->gpio)) rtc_gpio_deinit(key->gpio);
        const bool low_active = key->active_level == 0;
        const gpio_config_t config = {
            .pin_bit_mask = 1ULL << key->gpio,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = key->internal_pull && low_active,
            .pull_down_en = key->internal_pull && !low_active,
        };
        esp_err_t ret = gpio_config(&config);
        if (ret != ESP_OK) return ret;
        s_keys[i] = *key;
    }
    s_count = count;
    return ESP_OK;
}

uint32_t bsp_key_read(void)
{
    uint32_t pressed = 0;
    for (int i = 0; i < s_count; ++i) {
        if (gpio_get_level(s_keys[i].gpio) == s_keys[i].active_level) pressed |= 1u << i;
    }
    return pressed;
}

int bsp_key_gpio(int index)
{
    return index >= 0 && index < s_count ? s_keys[index].gpio : -1;
}

void bsp_key_debounce_init(bsp_key_debounce_t *d, uint32_t initial, uint32_t poll_ms,
                           uint32_t debounce_ms)
{
    *d = (bsp_key_debounce_t){
        .stable = initial,
        /* 首次发现变化到确认之间正好是去抖时间 */
        .samples = (uint8_t)(debounce_ms / (poll_ms ? poll_ms : 1) + 1),
    };
}

uint32_t bsp_key_debounce_update(bsp_key_debounce_t *d, uint32_t raw, int64_t now_us)
{
    uint32_t changed = 0;
    for (int i = 0; i < BSP_KEY_MAX; ++i) {
        const uint32_t mask = 1u << i;
        if (((raw ^ d->stable) & mask) == 0) {
            d->count[i] = 0;
            continue;
        }
        if (d->count[i] == 0) d->change_us[i] = now_us;
        if (++d->count[i] < d->samples) continue;
        d->count[i] = 0;
        d->stable ^= mask;
        changed |= mask;
    }
    return changed;
}
