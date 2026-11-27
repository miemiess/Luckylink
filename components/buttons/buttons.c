#include "buttons.h"

#include "board.h"
#include "board_config.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* 连续 N 次采样都是新电平才算稳定：首次发现变化到确认之间正好是去抖时间 */
#define DEBOUNCE_SAMPLES    (BOARD_BTN_DEBOUNCE_MS / BOARD_BTN_POLL_MS + 1)
#define BUTTON_COUNT        2

static const uint8_t BUTTON_MASKS[BUTTON_COUNT] = {BOARD_BTN_HELLO, BOARD_BTN_VOICE};

static buttons_callback_t s_callback;
static volatile uint8_t s_injected;

static void buttons_task(void *arg)
{
    /* 以上电时的状态为起点：已经按住的键不会产生按下事件 */
    uint8_t stable = board_buttons_read() & (BOARD_BTN_HELLO | BOARD_BTN_VOICE);
    uint8_t change_count[BUTTON_COUNT] = {0};
    int64_t change_time[BUTTON_COUNT] = {0};

    bool hello_armed = false;       /* 本次按下有效，松开时要发 HELLO */
    bool voice_armed = false;       /* 本次按下有效（不是上电前就按住的） */
    bool voice_long = false;        /* 本次按下已判定为长按 */
    int64_t voice_press_time = 0;
    bool combo = false;             /* 两个键同时按住，单独功能都已取消 */
    bool combo_fired = false;
    bool combo_recording = false;   /* 组合键是在按键2已判定长按（录音）后才开始的 */
    int64_t combo_start = 0;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(BOARD_BTN_POLL_MS));
        const uint8_t raw = board_buttons_read() | s_injected;
        const int64_t now = esp_timer_get_time();

        for (int i = 0; i < BUTTON_COUNT; ++i) {
            const uint8_t mask = BUTTON_MASKS[i];
            if (((raw ^ stable) & mask) == 0) {
                change_count[i] = 0;
                continue;
            }
            if (change_count[i] == 0) change_time[i] = now;
            if (++change_count[i] < DEBOUNCE_SAMPLES) continue;

            /* 新电平已稳定 30 ms */
            change_count[i] = 0;
            stable ^= mask;
            const bool pressed = stable & mask;

            if (mask == BOARD_BTN_HELLO) {
                if (pressed) {
                    hello_armed = true;
                    /* 按键2按住期间按下（含长按录音中）：进入组合键，按键1不发 HELLO */
                    if (voice_armed) {
                        combo = true;
                        combo_fired = false;
                        combo_recording = voice_long;
                        combo_start = change_time[i];
                    }
                } else if (hello_armed) {
                    hello_armed = false;
                    if (combo) {
                        combo = false;          /* 组合键提前松开：什么都不做 */
                        /* 按键2之后松开也不触发功能；但录音中的按键2松开仍要结束录音 */
                        if (!combo_recording) voice_armed = false;
                    } else {
                        s_callback(BUTTON_EVT_HELLO_PRESS, change_time[i]);
                    }
                }
            } else {
                if (pressed) {
                    voice_press_time = change_time[i];
                    voice_armed = true;
                    voice_long = false;
                    s_callback(BUTTON_EVT_VOICE_DOWN, change_time[i]);
                    if (hello_armed) {
                        combo = true;
                        combo_fired = false;
                        combo_recording = false;
                        combo_start = change_time[i];
                    }
                } else if (voice_armed) {
                    voice_armed = false;
                    if (combo) {
                        combo = false;
                        hello_armed = false;    /* 按键1之后松开也不发 HELLO */
                        /* 录音中进入的组合键提前松开：录音照常结束、片段保留 */
                        if (combo_recording && !combo_fired) {
                            s_callback(BUTTON_EVT_VOICE_RELEASE, change_time[i]);
                        }
                    } else {
                        s_callback(voice_long ? BUTTON_EVT_VOICE_RELEASE : BUTTON_EVT_VOICE_SHORT,
                                   change_time[i]);
                    }
                }
            }
        }

        /* 组合键按满 8 秒：恢复出厂（只报一次，之后的松开什么都不做） */
        if (combo && !combo_fired &&
            now - combo_start >= (int64_t)BOARD_BTN_FACTORY_RESET_MS * 1000) {
            combo_fired = true;
            s_callback(BUTTON_EVT_FACTORY_RESET, now);
        }

        /* 按键2按住达到阈值：判定为长按（组合键期间不判定） */
        if (voice_armed && !voice_long && !combo &&
            now - voice_press_time >= (int64_t)BOARD_BTN_LONG_PRESS_MS * 1000) {
            voice_long = true;
            s_callback(BUTTON_EVT_VOICE_LONG, now);
        }
    }
}

esp_err_t buttons_init(buttons_callback_t callback)
{
    if (!callback) return ESP_ERR_INVALID_ARG;
    s_callback = callback;
    if (xTaskCreate(buttons_task, "buttons", 3072, NULL, 6, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void buttons_inject(uint8_t mask, bool pressed)
{
    if (pressed) {
        s_injected |= mask;
    } else {
        s_injected &= (uint8_t)~mask;
    }
}
