#include "indicators.h"

#include <stdint.h>
#include "board.h"
#include "esp_timer.h"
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
#define PLAYING_LEVEL           160     /* 播放中白色的亮度 */
#define IDLE_BLUE_LEVEL         120     /* 未连接时蓝色常亮的亮度 */

static volatile bool s_recording;
static volatile bool s_playing;
static volatile bool s_unplayed;
static volatile bool s_low_battery;
static volatile bool s_connected;
static volatile bool s_pairing;
static volatile bool s_family_hello;
static volatile bool s_rainbow;
static volatile uint32_t s_rainbow_period_ms = INDICATORS_RAINBOW_DEFAULT_MS;

/* 一次性效果：记录开始时刻（32 位毫秒，读写是原子的）和是否仍在进行 */
typedef struct {
    volatile uint32_t start_ms;
    volatile bool active;
} effect_t;

static effect_t s_fault;
static effect_t s_success;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void effect_start(effect_t *effect)
{
    effect->start_ms = now_ms();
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

/* 三角波呼吸，返回 BREATH_MIN..255 */
static uint8_t breath_level(uint32_t now)
{
    const int phase = (int)(now % BREATH_PERIOD_MS);
    const int half = BREATH_PERIOD_MS / 2;
    const int ramp = phase < half ? phase : BREATH_PERIOD_MS - phase;
    const int level = BREATH_MIN + (255 - BREATH_MIN) * ramp / half;
    return (uint8_t)(level / BREATH_STEP * BREATH_STEP);
}

/* 色环：hue 0..1535（每段 256 级，红→黄→绿→青→蓝→品红→红），饱和度和亮度都取最大 */
static void hue_to_rgb(uint32_t hue, uint8_t *r, uint8_t *g, uint8_t *b)
{
    const uint8_t f = (uint8_t)(hue & 0xFF);
    switch ((hue >> 8) % 6) {
    case 0: *r = 255; *g = f; *b = 0; break;
    case 1: *r = 255 - f; *g = 255; *b = 0; break;
    case 2: *r = 0; *g = 255; *b = f; break;
    case 3: *r = 0; *g = 255 - f; *b = 255; break;
    case 4: *r = f; *g = 0; *b = 255; break;
    default: *r = 255; *g = 0; *b = 255 - f; break;
    }
}

static void indicators_task(void *arg)
{
    for (;;) {
        const uint32_t now = now_ms();
        uint8_t r = 0, g = 0, b = 0;

        const int fault_age = effect_age(&s_fault, now, 2 * FAULT_BLINK_MS * FAULT_BLINK_COUNT);
        const bool success = effect_age(&s_success, now, SUCCESS_MS) >= 0;
        if (s_rainbow) {
            const uint32_t period = s_rainbow_period_ms;
            hue_to_rgb((uint64_t)(now % period) * 1536 / period, &r, &g, &b);
        } else if (fault_age >= 0) {
            if ((fault_age / FAULT_BLINK_MS) % 2 == 0) r = 255;
        } else if (s_recording) {
            /* 录音由红色小灯表示，RGB 熄灭 */
        } else if (s_playing) {
            r = g = b = PLAYING_LEVEL;
        } else if (success) {
            g = 255;
        } else if (s_family_hello) {
            const uint8_t level = breath_level(now);
            r = level;
            g = (uint8_t)(level * 200 / 255);
        } else if (s_unplayed) {
            if ((now / UNPLAYED_BLINK_MS) % 2 == 0) {
                r = 255;
                g = 200;
            }
        } else if (s_low_battery) {
            r = breath_level(now);
        } else if (s_pairing) {
            if ((now / PAIRING_BLINK_MS) % 2 == 0) b = 255;
        } else if (!s_connected) {
            b = IDLE_BLUE_LEVEL;
        }
        board_rgb_set(r, g, b);
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
}

esp_err_t indicators_init(void)
{
    board_rec_led_set(false);
    if (xTaskCreate(indicators_task, "indicators", 3072, NULL, 3, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void indicators_set_recording(bool on)
{
    s_recording = on;
    board_rec_led_set(on);      /* 录音灯不等下一个节拍，立即生效 */
}

void indicators_set_playing(bool on)
{
    s_playing = on;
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

bool indicators_family_hello_active(void)
{
    return s_family_hello;
}

void indicators_set_rainbow(bool on, uint32_t period_ms)
{
    if (period_ms == 0) period_ms = INDICATORS_RAINBOW_DEFAULT_MS;
    if (period_ms < INDICATORS_RAINBOW_MIN_MS) period_ms = INDICATORS_RAINBOW_MIN_MS;
    if (period_ms > INDICATORS_RAINBOW_MAX_MS) period_ms = INDICATORS_RAINBOW_MAX_MS;
    s_rainbow_period_ms = period_ms;
    s_rainbow = on;
}

bool indicators_rainbow_active(void)
{
    return s_rainbow;
}
