#include "indicators.h"

#include <stdint.h>
#include "board.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TICK_MS                 50

#define FAULT_BLINK_MS          100     /* 亮 100 ms、灭 100 ms，共 3 次 */
#define FAULT_BLINK_COUNT       3
#define HELLO_ACK_MS            300
#define FAMILY_HELLO_MS         30000
#define FAMILY_BLINK_MS         250
#define NO_MESSAGE_MS           300
#define LOW_BATTERY_MS          200
#define PAIRING_BLINK_MS        250
#define IDLE_BLINK_PERIOD_MS    5000
#define IDLE_BLINK_ON_MS        100
#define UNPLAYED_PERIOD_MS      5000
#define UNPLAYED_ON_MS          300
#define BREATH_PERIOD_MS        2000
#define BREATH_MIN              40
#define BREATH_STEP             16      /* 呼吸亮度的量化步长，减少重绘次数 */
#define PLAYING_LEVEL           120     /* 播放中白色的亮度 */

static volatile bool s_recording;
static volatile bool s_uploading;
static volatile bool s_receiving;
static volatile bool s_playing;
static volatile bool s_unplayed;
static volatile bool s_connected;
static volatile bool s_pairing;

/* 一次性效果：记录开始时刻（32 位毫秒，读写是原子的）和是否仍在进行 */
typedef struct {
    volatile uint32_t start_ms;
    volatile bool active;
} effect_t;

static effect_t s_fault;
static effect_t s_hello_ack;
static effect_t s_family_hello;
static effect_t s_no_message;
static effect_t s_low_battery;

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

static uint8_t breath_level(uint32_t now)
{
    /* 三角波呼吸 */
    const int phase = (int)(now % BREATH_PERIOD_MS);
    const int half = BREATH_PERIOD_MS / 2;
    const int ramp = phase < half ? phase : BREATH_PERIOD_MS - phase;
    int level = BREATH_MIN + (255 - BREATH_MIN) * ramp / half;
    return (uint8_t)(level / BREATH_STEP * BREATH_STEP);
}

static void indicators_task(void *arg)
{
    for (;;) {
        const uint32_t now = now_ms();
        uint8_t r = 0, g = 0, b = 0;

        const int fault_age = effect_age(&s_fault, now, 2 * FAULT_BLINK_MS * FAULT_BLINK_COUNT);
        const bool hello_ack = effect_age(&s_hello_ack, now, HELLO_ACK_MS) >= 0;
        const int family_age = effect_age(&s_family_hello, now, FAMILY_HELLO_MS);
        const bool no_message = effect_age(&s_no_message, now, NO_MESSAGE_MS) >= 0;
        const bool low_battery = effect_age(&s_low_battery, now, LOW_BATTERY_MS) >= 0;
        if (fault_age >= 0) {
            if ((fault_age / FAULT_BLINK_MS) % 2 == 0) r = 255;
        } else if (s_recording) {
            r = 255;
        } else if (s_playing) {
            r = g = b = PLAYING_LEVEL;
        } else if (hello_ack) {
            g = 255;
        } else if (no_message) {
            r = g = b = 255;
        } else if (family_age >= 0) {
            if ((family_age / FAMILY_BLINK_MS) % 2 == 0) {
                r = 255;
                g = 200;
            }
        } else if (s_uploading || s_receiving) {
            b = breath_level(now);
        } else if (s_unplayed && now % UNPLAYED_PERIOD_MS < UNPLAYED_ON_MS) {
            r = 180;
            b = 255;
        } else if (low_battery) {
            r = 255;
            g = 140;
        } else if (s_pairing) {
            if ((now / PAIRING_BLINK_MS) % 2 == 0) {
                g = 255;
                b = 255;
            }
        } else if (!s_connected) {
            if (now % IDLE_BLINK_PERIOD_MS < IDLE_BLINK_ON_MS) b = 255;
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

void indicators_set_uploading(bool on)
{
    s_uploading = on;
}

void indicators_set_receiving(bool on)
{
    s_receiving = on;
}

void indicators_set_playing(bool on)
{
    s_playing = on;
}

void indicators_set_unplayed(bool on)
{
    s_unplayed = on;
}

void indicators_set_connected(bool on)
{
    s_connected = on;
}

void indicators_set_pairing(bool on)
{
    s_pairing = on;
}

void indicators_notify_hello_acked(void)
{
    effect_start(&s_hello_ack);
}

void indicators_notify_fault(void)
{
    effect_start(&s_fault);
}

void indicators_notify_low_battery(void)
{
    effect_start(&s_low_battery);
}

void indicators_notify_no_message(void)
{
    effect_start(&s_no_message);
}

void indicators_start_family_hello(void)
{
    effect_start(&s_family_hello);
}

void indicators_stop_family_hello(void)
{
    s_family_hello.active = false;
}

bool indicators_family_hello_active(void)
{
    return effect_age(&s_family_hello, now_ms(), FAMILY_HELLO_MS) >= 0;
}
