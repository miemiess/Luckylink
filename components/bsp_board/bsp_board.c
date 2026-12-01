/*
 * LuckyLink 产品 PCB 的板级装配（引脚见 bsp_board_config.h，【待实测】项目见 Docs/产品板指南.md）：
 *
 *   按键1 / 按键2   GPIO17 / GPIO18，低有效，内部上拉；深度睡眠用 EXT1 任一为低唤醒
 *   录音灯          GPIO48，高有效
 *   中央 RGB 灯     WS2812 @ GPIO47，RMT 发送，亮度按 BOARD_RGB_MAX_BRIGHTNESS 缩放
 *   麦克风          ICS-43434 @ I2S0 RX（24 位数据、32 位时隙）
 *   功放            MAX98357A @ I2S1 TX
 *   电池电压        ADC1_CH0 @ GPIO1，1:2 分压
 */
#include "bsp_board.h"

#include "esp_log.h"

#define KEY_RELEASE_WAIT_MS     5000

static const char *TAG = "bsp_board";

esp_err_t bsp_board_init(void)
{
    /* 上电后尽早让录音灯熄灭 */
    static const bsp_led_config_t leds[BSP_LED_COUNT] = {
        [BSP_LED_REC] = {.gpio = BOARD_PIN_REC_LED, .on_level = BOARD_REC_LED_ON_LEVEL},
    };
    esp_err_t ret = bsp_led_init(leds, BSP_LED_COUNT);
    if (ret != ESP_OK) return ret;

    static const bsp_key_config_t keys[BSP_KEY_COUNT] = {
        [BSP_KEY_HELLO] = {.gpio = BOARD_PIN_BTN_HELLO, .active_level = BOARD_BTN_ACTIVE_LEVEL,
                           .internal_pull = true},
        [BSP_KEY_VOICE] = {.gpio = BOARD_PIN_BTN_VOICE, .active_level = BOARD_BTN_ACTIVE_LEVEL,
                           .internal_pull = true},
    };
    ret = bsp_key_init(keys, BSP_KEY_COUNT);
    if (ret != ESP_OK) return ret;

    const bsp_ws2812_config_t rgb = {
        .gpio = BOARD_PIN_RGB,
        .resolution_hz = BOARD_RGB_RMT_RESOLUTION_HZ,
        .order_grb = BOARD_RGB_ORDER_GRB,
        .max_brightness = BOARD_RGB_MAX_BRIGHTNESS,
    };
    ret = bsp_ws2812_init(&rgb);
    if (ret != ESP_OK) ESP_LOGW(TAG, "WS2812 unavailable: %s", esp_err_to_name(ret));
    return ESP_OK;
}

esp_err_t bsp_board_audio_init(void)
{
    const bsp_i2s_mic_config_t mic = {
        .port = BOARD_MIC_I2S_PORT,
        .bclk = BOARD_PIN_MIC_BCLK,
        .ws = BOARD_PIN_MIC_WS,
        .din = BOARD_PIN_MIC_SD,
        .sample_rate = BOARD_AUDIO_SAMPLE_RATE * BOARD_MIC_DECIMATION,
        .slot_32bit = true,     /* ICS-43434：24 位数据占 32 位时隙，驱动取高 16 位 */
        .dma_desc_num = BOARD_AUDIO_DMA_DESC_NUM,
        .dma_frame_num = BOARD_AUDIO_CHUNK_FRAMES,
    };
    esp_err_t ret = bsp_i2s_mic_init(&mic);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "microphone I2S init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    const bsp_i2s_spk_config_t speaker = {
        .port = BOARD_SPK_I2S_PORT,
        .bclk = BOARD_PIN_SPK_BCLK,
        .ws = BOARD_PIN_SPK_WS,
        .dout = BOARD_PIN_SPK_DIN,
        .sample_rate = BOARD_AUDIO_SAMPLE_RATE,
        .dma_desc_num = BOARD_AUDIO_DMA_DESC_NUM,
        .dma_frame_num = BOARD_AUDIO_CHUNK_FRAMES,
    };
    ret = bsp_i2s_spk_init(&speaker);
    if (ret != ESP_OK) ESP_LOGE(TAG, "speaker I2S init failed: %s", esp_err_to_name(ret));
    return ret;
}

esp_err_t bsp_board_battery_init(void)
{
#if BOARD_BAT_ENABLED
    const bsp_battery_config_t battery = {
        .adc_channel = BOARD_BAT_ADC_CHANNEL,
        .atten_db = BOARD_BAT_ATTEN_DB,
        .divider_num = BOARD_BAT_DIVIDER_NUM,
        .divider_den = BOARD_BAT_DIVIDER_DEN,
        .offset_mv = BOARD_BAT_OFFSET_MV,
    };
    return bsp_battery_init(&battery);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

bool bsp_board_woken_by_key(void)
{
    return bsp_power_woken_by_pin();
}

void bsp_board_deep_sleep(const char *reason)
{
    bsp_led_all_off();
    bsp_ws2812_set(0, 0, 0);
    /* 喇叭：MAX98357A 不能关断，播放模块停止 I2S 时钟后即无输出 */

    /* 等按键都松开，否则会立刻被唤醒 */
    for (int waited = 0; waited < KEY_RELEASE_WAIT_MS && bsp_key_read(); waited += 10) {
        bsp_delay_ms(10);
    }
    bsp_power_deep_sleep(BOARD_WAKE_PIN_MASK, BOARD_BTN_ACTIVE_LEVEL == 0, reason);
}
