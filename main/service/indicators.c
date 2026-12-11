#include "indicators.h"

#include "app_config.h"
#include "bsp_board.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TICK_MS                 50

#define FAULT_BLINK_MS          100     /* 亮 100 ms、灭 100 ms，共 3 次 */
#define FAULT_BLINK_COUNT       3
#define SUCCESS_MS              300
#define UNPLAYED_BLINK_MS       500     /* 黄色闪烁：亮 0.5 秒、灭 0.5 秒 */
#define PAIRING_BLINK_MS        250     /* 蓝色闪烁：亮 0.25 秒、灭 0.25 秒 */
#define BREATH_PERIOD_MS        2000
#define BREATH_MIN              24
#define BREATH_STEP             16      /* 呼吸亮度的量化步长，减少重绘次数 */
#define BREATH(now)             bsp_color_breath(now, BREATH_PERIOD_MS, BREATH_MIN, BREATH_STEP)
#define PLAYING_LEVEL           160     /* 播放中白色的亮度 */
#define IDLE_BLUE_LEVEL         120     /* 未连接时蓝色常亮的亮度 */

static volatile bool s_recording;
static volatile bool s_playing;
static volatile bool s_ota;
static volatile bool s_unplayed;
static volatile bool s_low_battery;
static volatile bool s_connected;
static volatile bool s_pairing;
static volatile bool s_family_hello;
static volatile bool s_rainbow;
static volatile uint32_t s_rainbow_period_ms = INDICATORS_RAINBOW_DEFAULT_MS;
static volatile bool s_test;
static volatile uint32_t s_test_rgb;     /* 0xRRGGBB */

/* 一次性效果：记录开始时刻（32 位毫秒，读写是原子的）和是否仍在进行 */
typedef struct {
    volatile uint32_t start_ms;
    volatile bool active;
} effect_t;

static effect_t s_fault;
static effect_t s_success;
static volatile bool s_all_off;

/* 展示版本灯效 */
#define SHOW_BREATHE_MS         2000
#define SHOW_BLINK_MS           1000
static volatile indicators_show_t s_show;
static volatile uint32_t s_show_rgb;
static volatile uint32_t s_show_period_ms;

static void show_color(uint32_t now, uint8_t *r, uint8_t *g, uint8_t *b)
{
    const uint32_t rgb = s_show_rgb;
    const uint32_t period = s_show_period_ms;
    uint32_t level = 255;
    switch (s_show) {
    case INDICATORS_SHOW_SOLID:
        break;
    case INDICATORS_SHOW_BREATHE:
        level = bsp_color_breath(now, period ? period : SHOW_BREATHE_MS, 0, 4);
        break;
    case INDICATORS_SHOW_BLINK:
        level = bsp_color_blink(now, (period ? period : SHOW_BLINK_MS) / 2) ? 255 : 0;
        break;
    case INDICATORS_SHOW_RAINBOW:
        bsp_color_rainbow(now, period ? period : INDICATORS_RAINBOW_DEFAULT_MS, r, g, b);
        return;
    default:
        return;     /* OFF：全灭 */
    }
    *r = (uint8_t)(((rgb >> 16) & 0xFF) * level / 255);
    *g = (uint8_t)(((rgb >> 8) & 0xFF) * level / 255);
    *b = (uint8_t)((rgb & 0xFF) * level / 255);
}

static void effect_start(effect_t *effect)
{
    effect->start_ms = bsp_time_ms();
    effect->active = true;
}

/* 效果仍在进行时返回已经过的毫秒数，否则返回 -1 */
static int effect_age(effect_t *effect, uint32_t now, uint32_t duration_ms)
{
    if (!effect->active) return -1;
    const uint32_t age = now - effect->start_ms;
    if (age >= duration_ms) {
        effect->active = false;
        return -1;
    }
    return (int)age;
}

static void indicators_task(void *arg)
{
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        const uint32_t now = bsp_time_ms();
        uint8_t r = 0, g = 0, b = 0;

        const int fault_age = effect_age(&s_fault, now, 2 * FAULT_BLINK_MS * FAULT_BLINK_COUNT);
        const bool success = effect_age(&s_success, now, SUCCESS_MS) >= 0;
        if (s_all_off) {
            /* 准备睡眠：RGB 全灭（WS2812 会保持最后的颜色，必须刷一次全灭） */
        } else if (s_rainbow) {
            bsp_color_rainbow(now, s_rainbow_period_ms, &r, &g, &b);
        } else if (s_test) {
            const uint32_t rgb = s_test_rgb;
            r = (uint8_t)(rgb >> 16);
            g = (uint8_t)(rgb >> 8);
            b = (uint8_t)rgb;
        } else if (s_show != INDICATORS_SHOW_NONE) {
            show_color(now, &r, &g, &b);
        } else if (fault_age >= 0) {
            if (bsp_color_blink((uint32_t)fault_age, FAULT_BLINK_MS)) r = 255;
        } else if (s_recording) {
            /* 录音由红色小灯表示，RGB 熄灭 */
        } else if (s_playing) {
            r = g = b = PLAYING_LEVEL;
        } else if (success) {
            g = 255;
        } else if (s_ota) {
            /* OTA 固件升级中：青色呼吸 */
            const uint8_t level = BREATH(now);
            g = (uint8_t)(level * 180 / 255);
            b = level;
        } else if (s_family_hello) {
            const uint8_t level = BREATH(now);
            r = level;
            g = (uint8_t)(level * 200 / 255);
        } else if (s_unplayed) {
            if (bsp_color_blink(now, UNPLAYED_BLINK_MS)) {
                r = 255;
                g = 200;
            }
        } else if (s_low_battery) {
            r = BREATH(now);
        } else if (s_pairing) {
            if (bsp_color_blink(now, PAIRING_BLINK_MS)) b = 255;
        } else if (!s_connected) {
            b = IDLE_BLUE_LEVEL;
        }
        if (bsp_board()->rgb) ws2812_show(bsp_board()->rgb, r, g, b);
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(TICK_MS));
    }
}

esp_err_t indicators_init(void)
{
    esp32s3_led_set(bsp_board()->rec_led, false);
    if (xTaskCreate(indicators_task, "indicators", APP_TASK_INDICATORS_STACK, NULL,
                    APP_TASK_INDICATORS_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void indicators_set_recording(bool on)
{
    s_recording = on;
    if (!s_test) esp32s3_led_set(bsp_board()->rec_led, on);  /* 录音灯不等下一个节拍，立即生效 */
}

void indicators_set_playing(bool on)
{
    s_playing = on;
}

void indicators_set_ota(bool on)
{
    s_ota = on;
}

void indicators_set_unplayed(bool on)
{
    s_unplayed = on;
}

void indicators_set_low_battery(bool on)
{
    s_low_battery = on;
}

void indicators_set_connected(bool on)
{
    s_connected = on;
}

void indicators_set_pairing(bool on)
{
    s_pairing = on;
}

void indicators_all_off(void)
{
    s_all_off = true;
}

void indicators_set_show(indicators_show_t effect, uint32_t rgb, uint32_t period_ms)
{
    s_show_rgb = rgb;
    s_show_period_ms = period_ms;
    s_show = effect;
}

void indicators_notify_success(void)
{
    effect_start(&s_success);
}

void indicators_notify_fault(void)
{
    effect_start(&s_fault);
}

void indicators_start_family_hello(void)
{
    s_family_hello = true;
}

void indicators_stop_family_hello(void)
{
    s_family_hello = false;
}

void indicators_set_rainbow(bool on, uint32_t period_ms)
{
    if (period_ms == 0) period_ms = INDICATORS_RAINBOW_DEFAULT_MS;
    s_rainbow_period_ms = BSP_CLAMP(period_ms, INDICATORS_RAINBOW_MIN_MS, INDICATORS_RAINBOW_MAX_MS);
    s_rainbow = on;
}

void indicators_set_test(bool on)
{
    s_test_rgb = 0;
    s_test = on;
    esp32s3_led_set(bsp_board()->rec_led, on ? false : s_recording);
}

void indicators_test_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    s_test_rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

void indicators_test_rec_led(bool on)
{
    if (s_test) esp32s3_led_set(bsp_board()->rec_led, on);
}
