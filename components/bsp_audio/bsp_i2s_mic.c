#include "bsp_i2s_mic.h"

#include "driver/i2s_std.h"
#include "esp_attr.h"

static i2s_chan_handle_t s_rx;
static volatile bool s_overflow;

static bool IRAM_ATTR on_receive_overflow(i2s_chan_handle_t handle, i2s_event_data_t *event,
                                          void *context)
{
    s_overflow = true;
    return false;
}

esp_err_t bsp_i2s_mic_init(const bsp_i2s_mic_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    i2s_chan_config_t channel_config = I2S_CHANNEL_DEFAULT_CONFIG(config->port, I2S_ROLE_MASTER);
    channel_config.dma_desc_num = config->dma_desc_num;
    channel_config.dma_frame_num = config->dma_frame_num;
    esp_err_t ret = i2s_new_channel(&channel_config, NULL, &s_rx);
    if (ret != ESP_OK) return ret;

    i2s_std_config_t std_config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(config->sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = config->bclk,
            .ws = config->ws,
            .dout = I2S_GPIO_UNUSED,
            .din = config->din,
        },
    };
    if (config->slot_32bit) std_config.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    ret = i2s_channel_init_std_mode(s_rx, &std_config);
    if (ret != ESP_OK) return ret;

    const i2s_event_callbacks_t callbacks = {.on_recv_q_ovf = on_receive_overflow};
    return i2s_channel_register_event_callback(s_rx, &callbacks, NULL);
}

bool bsp_i2s_mic_ready(void)
{
    return s_rx != NULL;
}

esp_err_t bsp_i2s_mic_start(void)
{
    if (!s_rx) return ESP_ERR_INVALID_STATE;
    s_overflow = false;
    return i2s_channel_enable(s_rx);
}

void bsp_i2s_mic_stop(void)
{
    if (s_rx) i2s_channel_disable(s_rx);
}

esp_err_t bsp_i2s_mic_read(void *buffer, size_t len, size_t *got, uint32_t timeout_ms)
{
    if (!s_rx) return ESP_ERR_INVALID_STATE;
    return i2s_channel_read(s_rx, buffer, len, got, timeout_ms);
}

bool bsp_i2s_mic_overflowed(void)
{
    return s_overflow;
}
