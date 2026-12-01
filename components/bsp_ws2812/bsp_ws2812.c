#include "bsp_ws2812.h"

#include "driver/rmt_tx.h"

#define TX_WAIT_MS      10

static rmt_channel_handle_t s_channel;
static rmt_encoder_handle_t s_encoder;
static bsp_ws2812_config_t s_config;
static uint32_t s_last = UINT32_MAX;

esp_err_t bsp_ws2812_init(const bsp_ws2812_config_t *config)
{
    if (!config || config->resolution_hz == 0) return ESP_ERR_INVALID_ARG;
    s_config = *config;

    const rmt_tx_channel_config_t channel_config = {
        .gpio_num = config->gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = config->resolution_hz,
        .mem_block_symbols = 48,
        .trans_queue_depth = 2,
    };
    esp_err_t ret = rmt_new_tx_channel(&channel_config, &s_channel);
    if (ret != ESP_OK) return ret;

    /* WS2812 时序：0 = 0.3 us 高 + 0.9 us 低，1 = 0.9 us 高 + 0.3 us 低 */
    const uint32_t tick_ns = 1000000000u / config->resolution_hz;
    const rmt_bytes_encoder_config_t encoder_config = {
        .bit0 = {.level0 = 1, .duration0 = 300 / tick_ns, .level1 = 0, .duration1 = 900 / tick_ns},
        .bit1 = {.level0 = 1, .duration0 = 900 / tick_ns, .level1 = 0, .duration1 = 300 / tick_ns},
        .flags.msb_first = 1,
    };
    ret = rmt_new_bytes_encoder(&encoder_config, &s_encoder);
    if (ret == ESP_OK) ret = rmt_enable(s_channel);
    if (ret != ESP_OK) return ret;
    bsp_ws2812_set(0, 0, 0);
    return ESP_OK;
}

void bsp_ws2812_set(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_channel) return;
    const uint32_t color = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (color == s_last) return;

    const uint8_t max = s_config.max_brightness;
    const uint8_t rr = (uint8_t)(r * max / 255);
    const uint8_t gg = (uint8_t)(g * max / 255);
    const uint8_t bb = (uint8_t)(b * max / 255);
    const uint8_t grb[3] = {gg, rr, bb};
    const uint8_t rgb[3] = {rr, gg, bb};
    const rmt_transmit_config_t tx_config = {.loop_count = 0};
    if (rmt_transmit(s_channel, s_encoder, s_config.order_grb ? grb : rgb, 3, &tx_config) ==
        ESP_OK) {
        rmt_tx_wait_all_done(s_channel, TX_WAIT_MS);
        s_last = color;
    }
}
