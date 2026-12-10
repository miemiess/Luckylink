#include "buttons.h"

#include "app_config.h"
#include "bsp_board.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define ALL_BUTTONS     (BUTTON_HELLO | BUTTON_VOICE)

_Static_assert(BUTTON_HELLO == BSP_BIT(BOARD_KEY_HELLO), "BUTTON_HELLO must match BOARD_KEY_HELLO");
_Static_assert(BUTTON_VOICE == BSP_BIT(BOARD_KEY_VOICE), "BUTTON_VOICE must match BOARD_KEY_VOICE");

/* 手势识别的状态，只在按键任务里使用 */
typedef struct {
    bool hello_armed;       /* 本次按下有效，松开时要发 HELLO */
    bool voice_armed;       /* 本次按下有效（不是上电前就按住的） */
    bool voice_long;        /* 本次按下已判定为长按 */
    int64_t voice_press_us;
    bool combo;             /* 两个键同时按住，单独功能都已取消 */
    bool combo_fired;
    bool combo_quiet_armed; /* 本次组合键已按满 5 秒，松开时要发 QUIET */
    bool combo_recording;   /* 组合键是在按键2已判定长按（录音）后才开始的 */
    int64_t combo_start_us;
} gesture_t;

static buttons_callback_t s_callback;
static volatile uint32_t s_injected;

static void combo_begin(gesture_t *g, bool recording, int64_t time_us)
{
    g->combo = true;
    g->combo_fired = false;
    g->combo_quiet_armed = false;
    g->combo_recording = recording;
    g->combo_start_us = time_us;
}

/* 组合键结束（任一键松开）：按满 5 秒但没到 8 秒，进入静默模式 */
static void combo_end(gesture_t *g, int64_t time_us)
{
    g->combo = false;
    if (g->combo_quiet_armed && !g->combo_fired) s_callback(BUTTON_EVT_QUIET, time_us);
}

static void on_hello(gesture_t *g, bool pressed, int64_t time_us)
{
    if (pressed) {
        g->hello_armed = true;
        /* 按键2按住期间按下（含长按录音中）：进入组合键，按键1不发 HELLO */
        if (g->voice_armed) combo_begin(g, g->voice_long, time_us);
        return;
    }
    if (!g->hello_armed) return;
    g->hello_armed = false;
    if (g->combo) {
        combo_end(g, time_us);      /* 组合键提前松开：不到 5 秒什么都不做 */
        /* 按键2之后松开也不触发功能；但录音中的按键2松开仍要结束录音 */
        if (!g->combo_recording) g->voice_armed = false;
    } else {
        s_callback(BUTTON_EVT_HELLO_PRESS, time_us);
    }
}

static void on_voice(gesture_t *g, bool pressed, int64_t time_us)
{
    if (pressed) {
        g->voice_press_us = time_us;
        g->voice_armed = true;
        g->voice_long = false;
        s_callback(BUTTON_EVT_VOICE_DOWN, time_us);
        if (g->hello_armed) combo_begin(g, false, time_us);
        return;
    }
    if (!g->voice_armed) return;
    g->voice_armed = false;
    if (g->combo) {
        combo_end(g, time_us);
        g->hello_armed = false;     /* 按键1之后松开也不发 HELLO */
        /* 录音中进入的组合键提前松开：录音照常结束、片段保留 */
        if (g->combo_recording && !g->combo_fired) {
            s_callback(BUTTON_EVT_VOICE_RELEASE, time_us);
        }
    } else {
        s_callback(g->voice_long ? BUTTON_EVT_VOICE_RELEASE : BUTTON_EVT_VOICE_SHORT, time_us);
    }
}

/* 按住时长到达阈值的判定 */
static void on_hold(gesture_t *g, int64_t now)
{
    /* 组合键按满 5 秒：之后松开进入静默模式（只报一次）。是否真的在录音由控制器判断 */
    if (g->combo && !g->combo_quiet_armed &&
        now - g->combo_start_us >= (int64_t)APP_BTN_QUIET_MS * 1000) {
        g->combo_quiet_armed = true;
        s_callback(BUTTON_EVT_QUIET_ARMED, now);
    }
    /* 组合键按满 8 秒：恢复出厂（只报一次，之后的松开什么都不做） */
    if (g->combo && !g->combo_fired &&
        now - g->combo_start_us >= (int64_t)APP_BTN_FACTORY_RESET_MS * 1000) {
        g->combo_fired = true;
        s_callback(BUTTON_EVT_FACTORY_RESET, now);
    }
    /* 按键2按住达到阈值：判定为长按（组合键期间不判定） */
    if (g->voice_armed && !g->voice_long && !g->combo &&
        now - g->voice_press_us >= (int64_t)APP_BTN_LONG_PRESS_MS * 1000) {
        g->voice_long = true;
        s_callback(BUTTON_EVT_VOICE_LONG, now);
    }
}

static void buttons_task(void *arg)
{
    /* 以上电时的状态为起点：已经按住的键不会产生按下事件 */
    esp32s3_key_debounce_t debounce;
    esp32s3_key_debounce_init(&debounce, esp32s3_key_read(bsp_board()->keys) & ALL_BUTTONS, APP_BTN_POLL_MS,
                          APP_BTN_DEBOUNCE_MS);
    gesture_t gesture = {0};
    TickType_t wake = xTaskGetTickCount();

    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(APP_BTN_POLL_MS));
        const int64_t now = bsp_time_us();
        const uint32_t raw = (esp32s3_key_read(bsp_board()->keys) | s_injected) & ALL_BUTTONS;
        const uint32_t changed = esp32s3_key_debounce_update(&debounce, raw, now);

        /* 同一节拍内两个键都变化时按键1先处理，与按键序号一致 */
        if (changed & BUTTON_HELLO) {
            on_hello(&gesture, debounce.stable & BUTTON_HELLO,
                     debounce.change_us[BOARD_KEY_HELLO]);
        }
        if (changed & BUTTON_VOICE) {
            on_voice(&gesture, debounce.stable & BUTTON_VOICE,
                     debounce.change_us[BOARD_KEY_VOICE]);
        }
        on_hold(&gesture, now);
    }
}

esp_err_t buttons_init(buttons_callback_t callback)
{
    if (!callback) return ESP_ERR_INVALID_ARG;
    s_callback = callback;
    if (xTaskCreate(buttons_task, "buttons", APP_TASK_BUTTONS_STACK, NULL,
                    APP_TASK_BUTTONS_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void buttons_inject(uint32_t mask, bool pressed)
{
    if (pressed) {
        s_injected |= mask;
    } else {
        s_injected &= ~mask;
    }
}
