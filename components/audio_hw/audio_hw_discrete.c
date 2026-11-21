#include "audio_hw.h"
/* 产品板：ICS-43434 数字麦克风（I2S0 RX）+ MAX98357A 功放（I2S1 TX），BOARD_AUDIO_ES8388 = 0 */

#include "board_config.h"
#include "esp_log.h"
#include "ll_protocol.h"

static const char *TAG = "audio_hw";

static i2s_chan_handle_t s_rx;
static i2s_chan_handle_t s_tx;

/* 麦克风：输出 24 位数据、占 32 位时隙、LR 接地为左声道。
 * 数据位宽设为 16 位、时隙 32 位，驱动只取每个时隙的高 16 位，上层仍是 16 位立体声帧。
 * 【待实测】若录音全是噪声或全 0，检查时隙对齐（见 Docs/换板指南.md） */
static esp_err_t mic_init(void)
{
    i2s_chan_config_t channel_config =
        I2S_CHANNEL_DEFAULT_CONFIG(BOARD_MIC_I2S_PORT, I2S_ROLE_MASTER);
    channel_config.dma_desc_num = 8;
    channel_config.dma_frame_num = AUDIO_HW_CHUNK_FRAMES;
    esp_err_t ret = i2s_new_channel(&channel_config, NULL, &s_rx);
    if (ret != ESP_OK) return ret;

    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(LL_AUDIO_SAMPLE_RATE * BOARD_MIC_DECIMATION),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = BOARD_PIN_MIC_BCLK,
            .ws = BOARD_PIN_MIC_WS,
            .dout = I2S_GPIO_UNUSED,
            .din = BOARD_PIN_MIC_SD,
        },
    };
    config.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    return i2s_channel_init_std_mode(s_rx, &config);
}

/* 功放：16 位立体声，左右声道是同一份单声道数据 */
static esp_err_t speaker_init(void)
{
    i2s_chan_config_t channel_config =
        I2S_CHANNEL_DEFAULT_CONFIG(BOARD_SPK_I2S_PORT, I2S_ROLE_MASTER);
    channel_config.dma_desc_num = 8;
    channel_config.dma_frame_num = AUDIO_HW_CHUNK_FRAMES;
    channel_config.auto_clear = true;           /* 没有新数据时输出静音 */
    esp_err_t ret = i2s_new_channel(&channel_config, &s_tx, NULL);
    if (ret != ESP_OK) return ret;

    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(LL_AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = BOARD_PIN_SPK_BCLK,
            .ws = BOARD_PIN_SPK_WS,
            .dout = BOARD_PIN_SPK_DIN,
            .din = I2S_GPIO_UNUSED,
        },
    };
    return i2s_channel_init_std_mode(s_tx, &config);
}

esp_err_t audio_hw_init(void)
{
    esp_err_t ret = mic_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "microphone I2S init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = speaker_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "speaker I2S init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    return ESP_OK;
}

i2s_chan_handle_t audio_hw_rx(void)
{
    return s_rx;
}

i2s_chan_handle_t audio_hw_tx(void)
{
    return s_tx;
}

esp_err_t audio_hw_rx_start(void)
{
    return i2s_channel_enable(s_rx);    /* 麦克风通道自己产生时钟 */
}

void audio_hw_rx_stop(void)
{
    i2s_channel_disable(s_rx);
}

esp_err_t audio_hw_speaker(bool on)
{
    (void)on;           /* MAX98357A 的 SD_MODE 接 3.3V，不能关断；播放模块停止时钟即无输出 */
    return s_tx ? ESP_OK : ESP_ERR_INVALID_STATE;
}

void audio_hw_apply_volume(int16_t *samples, size_t count)
{
#if BOARD_SPK_VOLUME < 100
    for (size_t i = 0; i < count; ++i) {
        samples[i] = (int16_t)((int32_t)samples[i] * BOARD_SPK_VOLUME / 100);
    }
#else
    (void)samples;
    (void)count;
#endif
}
