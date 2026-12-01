/*
 * LuckyLink 产品 PCB 的板级装配（引脚见 bsp_board_config.h，【待实测】项目见 Docs/产品板指南.md）：
 *
 *   按键1 / 按键2   GPIO17 / GPIO18，低有效，内部上拉；深度睡眠用 EXT1 任一为低唤醒
 *   录音灯          GPIO48，高有效
 *   中央 RGB 灯     WS2812 @ GPIO47，亮度按 BOARD_RGB_MAX_BRIGHTNESS 缩放
 *   麦克风          ICS-43434 @ I2S0 RX，L/R 接地（左声道）
 *   功放            MAX98357A @ I2S1 TX，SD_MODE 直连 3.3 V（不能关断）
 *   电池电压        ADC1_CH0 @ GPIO1，1:2 分压
 */
#include "bsp_board.h"

#include "esp_log.h"

#define KEY_RELEASE_WAIT_MS     5000

static const char *TAG = "bsp_board";

static bsp_board_t s_board;

const bsp_board_t *bsp_board(void)
{
    return &s_board;
}

esp_err_t bsp_board_init(void)
{
    /* 上电后尽早让录音灯熄灭 */
    const esp32s3_led_config_t rec_led = {
        .gpio = BOARD_PIN_REC_LED,
        .on_level = BOARD_REC_LED_ON_LEVEL,
    };
    esp_err_t ret = esp32s3_led_new(&rec_led, &s_board.rec_led);
    if (ret != ESP_OK) return ret;

    static const esp32s3_key_pin_t keys[BOARD_KEY_COUNT] = {
        [BOARD_KEY_HELLO] = {.gpio = BOARD_PIN_BTN_HELLO, .active_level = BOARD_BTN_ACTIVE_LEVEL,
                             .internal_pull = true},
        [BOARD_KEY_VOICE] = {.gpio = BOARD_PIN_BTN_VOICE, .active_level = BOARD_BTN_ACTIVE_LEVEL,
                             .internal_pull = true},
    };
    const esp32s3_key_config_t key_config = {.keys = keys, .count = BOARD_KEY_COUNT};
    ret = esp32s3_key_new(&key_config, &s_board.keys);
    if (ret != ESP_OK) return ret;

    const ws2812_config_t rgb = {
        .gpio = BOARD_PIN_RGB,
        .led_count = 1,
        .order = BOARD_RGB_ORDER_GRB ? WS2812_ORDER_GRB : WS2812_ORDER_RGB,
        .max_brightness = BOARD_RGB_MAX_BRIGHTNESS,
        .resolution_hz = BOARD_RGB_RMT_RESOLUTION_HZ,
    };
    ret = ws2812_new(&rgb, &s_board.rgb);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "WS2812 unavailable: %s", esp_err_to_name(ret));
        s_board.rgb = NULL;
    }
    return ESP_OK;
}

esp_err_t bsp_board_audio_init(void)
{
    const ics43434_config_t mic = {
        .i2s_port = BOARD_MIC_I2S_PORT,
        .sck_gpio = BOARD_PIN_MIC_BCLK,
        .ws_gpio = BOARD_PIN_MIC_WS,
        .sd_gpio = BOARD_PIN_MIC_SD,
        .channel = ICS43434_CHANNEL_LEFT,
        .sample_rate = BOARD_AUDIO_SAMPLE_RATE,
        .decimation = BOARD_MIC_DECIMATION,
        .gain = BOARD_MIC_DIGITAL_GAIN,
        .frames_per_read = BOARD_AUDIO_CHUNK_FRAMES,
        .dma_desc_num = BOARD_AUDIO_DMA_DESC_NUM,
    };
    esp_err_t ret = ics43434_new(&mic, &s_board.mic);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "microphone init failed: %s", esp_err_to_name(ret));
        s_board.mic = NULL;
        return ret;
    }

    const max98357a_config_t speaker = {
        .i2s_port = BOARD_SPK_I2S_PORT,
        .bclk_gpio = BOARD_PIN_SPK_BCLK,
        .lrclk_gpio = BOARD_PIN_SPK_WS,
        .din_gpio = BOARD_PIN_SPK_DIN,
        .sd_mode_gpio = -1,         /* SD_MODE 直连 3.3 V */
        .sample_rate = BOARD_AUDIO_SAMPLE_RATE,
        .volume = BOARD_SPK_VOLUME,
        .frames_per_write = BOARD_AUDIO_CHUNK_FRAMES,
        .dma_desc_num = BOARD_AUDIO_DMA_DESC_NUM,
    };
    ret = max98357a_new(&speaker, &s_board.speaker);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "speaker init failed: %s", esp_err_to_name(ret));
        s_board.speaker = NULL;
    }
    return ret;
}

esp_err_t bsp_board_battery_init(void)
{
#if BOARD_BAT_ENABLED
    const esp32s3_adc_battery_config_t battery = {
        .gpio = BOARD_PIN_BAT_ADC,
        .atten = ADC_ATTEN_DB_12,
        .divider_num = BOARD_BAT_DIVIDER_NUM,
        .divider_den = BOARD_BAT_DIVIDER_DEN,
        .offset_mv = BOARD_BAT_OFFSET_MV,
    };
    return esp32s3_adc_battery_new(&battery, &s_board.battery);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

bool bsp_board_woken_by_key(void)
{
    return esp32s3_power_wake_cause() == ESP32S3_WAKE_PIN;
}

void bsp_board_deep_sleep(const char *reason)
{
    esp32s3_led_set(s_board.rec_led, false);
    if (s_board.rgb) ws2812_show(s_board.rgb, 0, 0, 0);
    /* 喇叭：MAX98357A 不能关断，播放模块停止 I2S 时钟后即无输出 */

    /* 等按键都松开，否则会立刻被唤醒 */
    for (int waited = 0; waited < KEY_RELEASE_WAIT_MS && esp32s3_key_read(s_board.keys);
         waited += 10) {
        bsp_delay_ms(10);
    }
    esp32s3_power_deep_sleep(esp32s3_key_gpio_mask(s_board.keys), BOARD_BTN_ACTIVE_LEVEL == 0, 0,
                             reason);
}
