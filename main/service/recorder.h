/*
 * 录音生命周期（开发规范第 5、6 节）：采集 16 kHz 单声道 PCM16 并写入 clip_store。
 *
 *  - recorder_start() 后先启动 I2S、丢弃稳定段，采集可用时回调 STARTED；
 *  - recorder_stop(cutoff) 以按键松开时刻为截止点：截止点之前已采集的样本全部保留，
 *    之后的样本丢弃；如果此时采集还没开始，则取消本次录音，不会稍后自行开始；
 *  - 连续录满 30 s 自动停止；
 *  - 有效音频不足 300 ms 时作废片段；
 *  - I2S 丢样或 Flash 写入失败时停止并作废片段，不把有缺口的录音当作完整片段；
 *  - 片段交付或作废后，槽的擦除也在录音任务里后台完成。
 *
 * 回调在录音任务里执行，只应做入队之类的快速操作。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "ll_protocol.h"

typedef enum {
    RECORDER_EVT_STARTED,   /* 采集已可用，可以点亮录音灯 */
    RECORDER_EVT_FINISHED,  /* 录音结束，结果见 status */
    RECORDER_EVT_SLOT_READY, /* 槽擦除完成，可以开始下一次录音 */
} recorder_event_type_t;

typedef struct {
    recorder_event_type_t type;
    uint32_t clip_id;
    /* 以下字段仅 FINISHED 有效 */
    bool started;               /* 是否发出过 STARTED */
    ll_status_t status;         /* LL_OK：片段完整；LL_TOO_SHORT / LL_IO_ERROR：已作废 */
    ll_stop_reason_t reason;
    uint32_t bytes;
    uint32_t crc32;
    uint32_t duration_ms;
} recorder_event_t;

typedef void (*recorder_callback_t)(const recorder_event_t *event);

/* 启动录音任务。须先调用 bsp_board_audio_init()。上电时如果槽需要擦除会自动开始擦除 */
esp_err_t recorder_init(recorder_callback_t callback);

/* 开始录音。clip_id 须已由 clip_store_alloc_id() 分配 */
esp_err_t recorder_start(uint32_t clip_id);

/* 停止录音。cutoff_us 为按键松开的时刻（esp_timer 时间） */
void recorder_stop(int64_t cutoff_us);

/* 作废正在进行的录音（恢复出厂用）：停止采集、不提交片段、不再回调 FINISHED，
 * 阻塞到录音任务处理完毕。没有录音时立即返回 true；超时返回 false */
bool recorder_cancel(uint32_t timeout_ms);

/* 请求后台擦除槽（片段已交付或恢复出厂后调用） */
void recorder_request_erase(void);

/* 正在录音时返回已录时长（毫秒），否则返回 0 */
uint32_t recorder_elapsed_ms(void);
