#include "audio_hw.h"
/* 开发板：ES8388 编解码器 + I2S0 全双工（BOARD_AUDIO_ES8388 = 1） */

#include "board.h"
#include "board_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ll_protocol.h"

static const char *TAG = "audio_hw";

static i2c_master_dev_handle_t s_codec;
static i2s_chan_handle_t s_rx;
static i2s_chan_handle_t s_tx;

static esp_err_t codec_write(uint8_t reg, uint8_t value)
{
    const uint8_t data[2] = {reg, value};
    return i2c_master_transmit(s_codec, data, sizeof(data), 100);
}

static esp_err_t codec_write_table(const uint8_t (*table)[2], size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        esp_err_t ret = codec_write(table[i][0], table[i][1]);
        if (ret != ESP_OK) return ret;
    }
    return ESP_OK;
}

/* 寄存器配置取自开发板厂商的录音、音乐播放例程（31_recoding、30_music） */
static esp_err_t codec_init(void)
{
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_ES8388_ADDR,
        .scl_speed_hz = BOARD_I2C_SPEED_HZ,
    };
    esp_err_t ret = i2c_master_bus_add_device(board_i2c_bus(), &config, &s_codec);
    if (ret != ESP_OK) return ret;

    static const uint8_t reset[][2] = {
        {0x00, 0x80}, {0x00, 0x00},     /* 软复位 */
    };
    ret = codec_write_table(reset, sizeof(reset) / sizeof(reset[0]));
    if (ret != ESP_OK) return ret;
    vTaskDelay(pdMS_TO_TICKS(200));

    const uint8_t pga = (uint8_t)((BOARD_MIC_PGA_GAIN & 0x0F) | (BOARD_MIC_PGA_GAIN << 4));
    const uint8_t setup[][2] = {
        {0x01, 0x58}, {0x01, 0x50},
        {0x02, 0xF3}, {0x02, 0xF0},
        {0x03, 0x09},       /* ADC 上电，芯片内部麦克风偏置关闭 */
        {0x00, 0x06},       /* 使能参考 */
        {0x04, 0x00},       /* DAC 输出先全部关闭 */
        {0x08, 0x00},       /* 从机模式，MCLK 不分频 */
        {0x2B, 0x80},       /* DAC 与 ADC 共用 LRCK */
        {0x09, pga},        /* 左右通道 PGA 增益 */
        {0x0C, 0x4C},       /* 左右数据都取左 ADC，I2S 格式，16 位 */
        {0x0D, 0x02},       /* MCLK / 采样率 = 256 */
        {0x10, 0x00}, {0x11, 0x00},     /* ADC 数字音量 0 dB */
        {0x17, 0x18},       /* DAC：I2S 格式，16 位 */
        {0x18, 0x02},       /* DAC：MCLK / 采样率 = 256 */
        {0x1A, 0x00}, {0x1B, 0x00},     /* DAC 数字音量 0 dB */
        {0x27, 0xB8}, {0x2A, 0xB8},     /* DAC 送入左右输出混音器 */
        {0x02, 0x00},       /* ADC 和 DAC 都上电 */
        {0x0A, 0x00},       /* 输入通道 1（板载麦克风） */
        {0x12, 0xE4},       /* 打开立体声 ALC，自动调节录音电平 */
        {0x2E, 0x00}, {0x2F, 0x00},     /* 耳机音量 0 */
        {0x30, 0x00}, {0x31, 0x00},     /* 喇叭音量 0 */
    };
    ret = codec_write_table(setup, sizeof(setup) / sizeof(setup[0]));
    vTaskDelay(pdMS_TO_TICKS(100));
    return ret;
}

static esp_err_t i2s_init(void)
{
    i2s_chan_config_t channel_config =
        I2S_CHANNEL_DEFAULT_CONFIG(BOARD_I2S_PORT, I2S_ROLE_MASTER);
    channel_config.dma_desc_num = 8;            /* 8 x 20 ms 的 DMA 缓冲 */
    channel_config.dma_frame_num = AUDIO_HW_CHUNK_FRAMES;
    channel_config.auto_clear = true;           /* TX 没有新数据时输出静音 */
    esp_err_t ret = i2s_new_channel(&channel_config, &s_tx, &s_rx);
    if (ret != ESP_OK) return ret;

    const i2s_std_config_t std_config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(LL_AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = BOARD_PIN_I2S_MCLK,
            .bclk = BOARD_PIN_I2S_BCLK,
            .ws = BOARD_PIN_I2S_WS,
            .dout = BOARD_PIN_I2S_DOUT,
            .din = BOARD_PIN_I2S_DIN,
        },
    };
    ret = i2s_channel_init_std_mode(s_tx, &std_config);
    if (ret == ESP_OK) ret = i2s_channel_init_std_mode(s_rx, &std_config);
    return ret;
}

esp_err_t audio_hw_init(void)
{
    esp_err_t ret = codec_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "ES8388 init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = i2s_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S init failed: %s", esp_err_to_name(ret));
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
    esp_err_t ret = i2s_channel_enable(s_tx);   /* 先启动时钟 */
    if (ret != ESP_OK) return ret;
    ret = i2s_channel_enable(s_rx);
    if (ret != ESP_OK) i2s_channel_disable(s_tx);
    return ret;
}

void audio_hw_rx_stop(void)
{
    i2s_channel_disable(s_rx);
    i2s_channel_disable(s_tx);
}

esp_err_t audio_hw_speaker(bool on)
{
    if (!s_codec) return ESP_ERR_INVALID_STATE;
    const uint8_t volume = on ? BOARD_SPK_VOLUME : 0;
    const uint8_t regs[][2] = {
        {0x04, on ? 0x3C : 0x00},       /* LOUT1/ROUT1 + LOUT2/ROUT2 */
        {0x2E, volume}, {0x2F, volume},
        {0x30, volume}, {0x31, volume},
    };
    esp_err_t ret = codec_write_table(regs, sizeof(regs) / sizeof(regs[0]));
    const esp_err_t pin = board_xl9555_write(BOARD_XL_SPK_EN, on ? 0 : BOARD_XL_SPK_EN);
    return ret != ESP_OK ? ret : pin;
}

void audio_hw_apply_volume(int16_t *samples, size_t count)
{
    (void)samples;
    (void)count;        /* 音量由 ES8388 输出寄存器控制（BOARD_SPK_VOLUME） */
}
