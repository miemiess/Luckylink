/*
 * 留言播放（开发规范 10.3）：从收件箱流式读取 16 kHz PCM16，经 I2S TX 送到喇叭。
 *
 *  - player_play() 等到第一块音频已送入 DMA、真正开始输出才返回，
 *    调用者随后把留言标记为已播放并通知 APP；
 *  - player_stop() 立即停止并等待播放任务空闲，返回本次已播放时长；
 *  - 自然播完或出错时通过回调通知（由调用者主动停止的不回调）。
 * 录音与播放互斥由业务控制器保证：开始录音前先调用 player_stop()。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    uint32_t token;         /* player_play() 传入的标识，用于区分不同次播放 */
    uint32_t msg_id;
    uint32_t played_ms;
    bool error;             /* true：读 Flash 或 I2S 出错 */
} player_finished_t;

/* 回调在播放任务里执行，只应做入队之类的快速操作 */
typedef void (*player_callback_t)(const player_finished_t *finished);

/* 须先调用 bsp_board_audio_init() */
esp_err_t player_init(player_callback_t callback);

/* 开始播放一条留言。size 为 PCM 字节数。正在播放时返回 ESP_ERR_INVALID_STATE */
esp_err_t player_play(uint32_t msg_id, uint32_t size, uint32_t token);

/* 停止播放。返回 true 表示确实停止了一次正在进行的播放（*played_ms 为已播放时长）；
 * 返回 false 表示当时没有在播放（可能刚好自然结束，结束回调会照常到达） */
bool player_stop(uint32_t *played_ms);

bool player_active(void);

/* 播放内置的“叮”提示音（约 0.4 秒，收件箱为空时短按使用）。不阻塞、不回调；
 * 正在播放时忽略。之后调用 player_play() 前要先 player_stop() */
void player_ding(void);

/* 播放内置的唤醒提示音“叮咚”（两个上行的音，约 0.65 秒），从睡眠或静默被按键唤醒时使用。
 * 不阻塞、不回调；正在播放时忽略 */
void player_wake_chime(void);
