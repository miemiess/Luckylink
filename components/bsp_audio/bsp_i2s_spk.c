#include "bsp_i2s_spk.h"

#include "driver/i2s_std.h"

static i2s_chan_handle_t s_tx;
static bool s_enabled;

esp_err_t bsp_i2s_spk_init(const bsp_i2s_spk_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    i2s_chan_config_t channel_config = I2S_CHANNEL_DEFAULT_CONFIG(config->port, I2S_ROLE_MASTER);
    channel_config.dma_desc_num = config->dma_desc_num;
    channel_config.dma_frame_num = config->dma_frame_num;
    channel_config.auto_clear = true;       /* 没有新数据时输出静音 */
    esp_err_t ret = i2s_new_channel(&channel_config, &s_tx, NULL);
    if (ret != ESP_OK) return ret;

    const i2s_std_config_t std_config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(config->sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = config->bclk,
            .ws = config->ws,
            .dout = config->dout,
            .din = I2S_GPIO_UNUSED,
        },
    };
    return i2s_channel_init_std_mode(s_tx, &std_config);
}

bool bsp_i2s_spk_ready(void)
{
    return s_tx != NULL;
}

esp_err_t bsp_i2s_spk_start(const void *preload, size_t len, size_t *loaded)
{
    if (!s_tx) return ESP_ERR_INVALID_STATE;
    size_t done = 0;
    esp_err_t ret = ESP_OK;
    if (preload && len > 0) ret = i2s_channel_preload_data(s_tx, preload, len, &done);
    if (ret == ESP_OK) ret = i2s_channel_enable(s_tx);
    s_enabled = (ret == ESP_OK);
    if (loaded) *loaded = done;
    return ret;
}

void bsp_i2s_spk_stop(void)
{
    if (s_enabled) i2s_channel_disable(s_tx);
    s_enabled = false;
}

esp_err_t bsp_i2s_spk_write(const void *data, size_t len, size_t *written, uint32_t timeout_ms)
{
    if (!s_enabled) return ESP_ERR_INVALID_STATE;
    return i2s_channel_write(s_tx, data, len, written, timeout_ms);
}
