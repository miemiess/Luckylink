/*
 * 按键去抖、短按/长按与组合键判定（开发规范 5.1、7.2）。
 *  - 按下、松开各需稳定 30 ms；
 *  - 按键1（HELLO）在**松开**时产生一次 HELLO_PRESS（为了能识别组合键），长按不连发；
 *  - 按键2（VOICE）：
 *      按下      -> VOICE_DOWN（用于立即停止播放）
 *      600 ms 内松开 -> VOICE_SHORT（短按，播放）
 *      按住达到 600 ms -> VOICE_LONG（长按，开始录音），之后松开 -> VOICE_RELEASE
 *  - 组合键：两个键同时按住，按键1的 HELLO 取消；按键2还没判定为长按时它的功能也取消。
 *    持续 5 秒产生一次 QUIET_ARMED，之后在 8 秒前松开产生 QUIET（静默模式；正在录音时
 *    控制器忽略这两个事件）；持续 8 秒产生一次 FACTORY_RESET，之后松开什么都不做；
 *    不到 5 秒就松开则什么都不做；
 *  - 按键2长按录音中再按按键1：同样进入组合键（按键1不发 HELLO）。提前松开时录音照常继续，
 *    按键2松开照常发 VOICE_RELEASE；满 8 秒则恢复出厂，正在录的片段由控制器作废；
 *  - 上电时已经按住的键不产生任何事件，必须先松开再按。
 * 回调在按键任务里执行，只应做入队之类的快速操作。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* buttons_inject() 的按键位（与 bsp_board.h 的 BOARD_KEY_* 位序一致，buttons.c 里有编译期检查） */
#define BUTTON_HELLO    (1u << 0)
#define BUTTON_VOICE    (1u << 1)

typedef enum {
    BUTTON_EVT_HELLO_PRESS,
    BUTTON_EVT_VOICE_DOWN,
    BUTTON_EVT_VOICE_SHORT,
    BUTTON_EVT_VOICE_LONG,
    BUTTON_EVT_VOICE_RELEASE,
    BUTTON_EVT_FACTORY_RESET,
    BUTTON_EVT_QUIET_ARMED,
    BUTTON_EVT_QUIET,
} button_event_t;

/* time_us：事件发生的时刻（esp_timer 时间）。按下/松开为电平开始变化的时刻，
 * 不含去抖等待；VOICE_LONG / FACTORY_RESET 为达到阈值的时刻 */
typedef void (*buttons_callback_t)(button_event_t event, int64_t time_us);

esp_err_t buttons_init(buttons_callback_t callback);

/* 调试用：模拟按下/松开，mask 取 BUTTON_HELLO / BUTTON_VOICE。与真实按键取“或” */
void buttons_inject(uint32_t mask, bool pressed);
