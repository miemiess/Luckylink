/*
 * 板级驱动：LuckyLink 产品 PCB（引脚见 board_config_product.h）。
 *
 *   按键1 / 按键2   GPIO17 / GPIO18，低有效，内部上拉；深度睡眠用 EXT1 任一为低唤醒
 *   录音灯          GPIO48，高有效
 *   中央 RGB 灯     WS2812 @ GPIO47，RMT 发送，亮度按 BOARD_RGB_MAX_BRIGHTNESS 缩放
 *
 * 【待实测】项目见 Docs/产品板指南.md。
 */
#include "board.h"

#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "board";

static rmt_channel_handle_t s_rgb_channel;
static rmt_encoder_handle_t s_rgb_encoder;
static uint32_t s_rgb_last = UINT32_MAX;

/* ---------------- WS2812 ---------------- */

static esp_err_t rgb_init(void)
{
    const rmt_tx_channel_config_t channel_config = {
        .gpio_num = BOARD_PIN_RGB,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = BOARD_RGB_RMT_RESOLUTION_HZ,
        .mem_block_symbols = 48,
        .trans_queue_depth = 2,
    };
    esp_err_t ret = rmt_new_tx_channel(&channel_config, &s_rgb_channel);
    if (ret != ESP_OK) return ret;

    /* WS2812 时序：0 = 0.3 us 高 + 0.9 us 低，1 = 0.9 us 高 + 0.3 us 低（10 MHz 计数） */
    const uint32_t tick_ns = 1000000000u / BOARD_RGB_RMT_RESOLUTION_HZ;
    const rmt_bytes_encoder_config_t encoder_config = {
        .bit0 = {.level0 = 1, .duration0 = 300 / tick_ns, .level1 = 0, .duration1 = 900 / tick_ns},
        .bit1 = {.level0 = 1, .duration0 = 900 / tick_ns, .level1 = 0, .duration1 = 300 / tick_ns},
        .flags.msb_first = 1,
    };
    ret = rmt_new_bytes_encoder(&encoder_config, &s_rgb_encoder);
    if (ret == ESP_OK) ret = rmt_enable(s_rgb_channel);
    return ret;
}

void board_rgb_set(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_rgb_channel) return;
    const uint32_t color = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (color == s_rgb_last) return;

    const uint8_t rr = (uint8_t)(r * BOARD_RGB_MAX_BRIGHTNESS / 255);
    const uint8_t gg = (uint8_t)(g * BOARD_RGB_MAX_BRIGHTNESS / 255);
    const uint8_t bb = (uint8_t)(b * BOARD_RGB_MAX_BRIGHTNESS / 255);
#if BOARD_RGB_ORDER_GRB
    const uint8_t data[3] = {gg, rr, bb};
#else
    const uint8_t data[3] = {rr, gg, bb};
#endif
    const rmt_transmit_config_t tx_config = {.loop_count = 0};
    if (rmt_transmit(s_rgb_channel, s_rgb_encoder, data, sizeof(data), &tx_config) == ESP_OK) {
        /* 等发送完成：之后线路保持低电平，超过 50 us 即为复位/锁存 */
        rmt_tx_wait_all_done(s_rgb_channel, 10);
        s_rgb_last = color;
    }
}

/* ---------------- 初始化 ---------------- */

esp_err_t board_init(void)
{
    /* 上电后尽早让录音灯熄灭 */
    gpio_set_level(BOARD_PIN_REC_LED, !BOARD_REC_LED_ON_LEVEL);
    const gpio_config_t led_config = {
        .pin_bit_mask = 1ULL << BOARD_PIN_REC_LED,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t ret = gpio_config(&led_config);
    if (ret != ESP_OK) return ret;
    gpio_set_level(BOARD_PIN_REC_LED, !BOARD_REC_LED_ON_LEVEL);

    /* 唤醒时 RTC 引脚还处在 RTC 模式，先交还给数字 GPIO */
    rtc_gpio_deinit(BOARD_PIN_BTN_HELLO);
    rtc_gpio_deinit(BOARD_PIN_BTN_VOICE);
    const gpio_config_t key_config = {
        .pin_bit_mask = (1ULL << BOARD_PIN_BTN_HELLO) | (1ULL << BOARD_PIN_BTN_VOICE),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ret = gpio_config(&key_config);
    if (ret != ESP_OK) return ret;

    ret = rgb_init();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "WS2812 unavailable: %s", esp_err_to_name(ret));
    } else {
        board_rgb_set(0, 0, 0);
    }
    return ESP_OK;
}

void board_rec_led_set(bool on)
{
    gpio_set_level(BOARD_PIN_REC_LED, on ? BOARD_REC_LED_ON_LEVEL : !BOARD_REC_LED_ON_LEVEL);
}

uint8_t board_buttons_read(void)
{
    uint8_t buttons = 0;
    if (gpio_get_level(BOARD_PIN_BTN_HELLO) == BOARD_BTN_ACTIVE_LEVEL) buttons |= BOARD_BTN_HELLO;
    if (gpio_get_level(BOARD_PIN_BTN_VOICE) == BOARD_BTN_ACTIVE_LEVEL) buttons |= BOARD_BTN_VOICE;
    return buttons;
}

/* ---------------- 深度睡眠 ---------------- */

bool board_woken_by_button(void)
{
    const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    return cause == ESP_SLEEP_WAKEUP_EXT0 || cause == ESP_SLEEP_WAKEUP_EXT1;
}

void board_enter_deep_sleep(const char *message)
{
    board_rec_led_set(false);
    board_rgb_set(0, 0, 0);
    /* 喇叭：MAX98357A 不能关断，播放模块停止 I2S 时钟后即无输出 */

    /* 等按键都松开，否则会立刻被唤醒（最多 5 秒） */
    for (int i = 0; i < 500 && board_buttons_read(); ++i) vTaskDelay(pdMS_TO_TICKS(10));

    /* 睡眠期间用 RTC 上拉保持按键为高 */
    const int pins[] = {BOARD_PIN_BTN_HELLO, BOARD_PIN_BTN_VOICE};
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
        rtc_gpio_init(pins[i]);
        rtc_gpio_set_direction(pins[i], RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pullup_en(pins[i]);
        rtc_gpio_pulldown_dis(pins[i]);
    }
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_sleep_enable_ext1_wakeup(BOARD_WAKE_PIN_MASK, ESP_EXT1_WAKEUP_ANY_LOW);
    ESP_LOGI(TAG, "entering deep sleep (%s), %s", message ? message : "-", BOARD_WAKE_HINT);
    vTaskDelay(pdMS_TO_TICKS(50));      /* 让日志输出完 */
    esp_deep_sleep_start();
}
