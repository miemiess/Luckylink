/*
 * 按键去抖与短按/长按判定（开发规范 5.1）。
 *  - 按下、松开各需稳定 30 ms；
 *  - 按键1（HELLO）只在有效按下时产生一次事件，长按不连发；
 *  - 按键2（VOICE）：
 *      按下      -> VOICE_DOWN（用于立即停止播放）
 *      600 ms 内松开 -> VOICE_SHORT（短按，播放）
 *      按住达到 600 ms -> VOICE_LONG（长按，开始录音），之后松开 -> VOICE_RELEASE
 *    松开事件带有松开时刻，用作录音截止点；
 *  - 上电时已经按住的键不产生任何事件，必须先松开再按；
 *  - BOOT 键持续按住 5 秒产生一次配对事件。
 * 回调在按键任务里执行，只应做入队之类的快速操作。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    BUTTON_EVT_HELLO_PRESS,
    BUTTON_EVT_VOICE_DOWN,
    BUTTON_EVT_VOICE_SHORT,
    BUTTON_EVT_VOICE_LONG,
    BUTTON_EVT_VOICE_RELEASE,
    BUTTON_EVT_PAIR_HOLD,
} button_event_t;

/* time_us：事件发生的时刻（esp_timer 时间）。按下/松开为电平开始变化的时刻，
 * 不含去抖等待；VOICE_LONG 为达到长按阈值的时刻 */
typedef void (*buttons_callback_t)(button_event_t event, int64_t time_us);

esp_err_t buttons_init(buttons_callback_t callback);

/* 调试用：模拟按下/松开，mask 取 board.h 的 BOARD_BTN_*。与真实按键取“或” */
void buttons_inject(uint8_t mask, bool pressed);
