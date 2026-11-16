/*
 * 指示灯：红色录音灯和中央 RGB 灯的唯一写入者（开发规范 5.6）。
 *
 * RGB 灯效果与优先级（由高到低）：
 *   故障/拒绝      红色短闪 3 次
 *   录音           红色常亮
 *   播放中         白色常亮（低亮）
 *   HELLO 确认     绿色亮 300 ms
 *   没有可播放留言 白色短闪 1 次
 *   家人问候       黄色闪烁（亮 250 ms / 灭 250 ms），30 s 或按任一键结束
 *   上传/下行接收  蓝色呼吸
 *   未播放留言    紫色，每 5 秒亮 300 ms（短按播放开关为 ON 时）
 *   低电量         橙色短闪一次（只在交互后提示）
 *   配对窗口       青色快闪（本固件的设计决定，规范未定义）
 *   未连接         蓝色慢闪，每 5 秒亮 100 ms
 *   已连接空闲     熄灭
 *
 * 红色录音灯只表示麦克风正在有效采集，由 indicators_set_recording() 立即控制。
 * 所有函数可在任意任务调用。
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t indicators_init(void);

void indicators_set_recording(bool on);
void indicators_set_uploading(bool on);
void indicators_set_receiving(bool on);
void indicators_set_playing(bool on);
void indicators_set_unplayed(bool on);
void indicators_set_connected(bool on);
void indicators_set_pairing(bool on);

void indicators_notify_hello_acked(void);
void indicators_notify_fault(void);
void indicators_notify_low_battery(void);
void indicators_notify_no_message(void);

/* 家人问候：开始（或重新开始 30 s）/ 提前结束 / 是否仍在提示 */
void indicators_start_family_hello(void);
void indicators_stop_family_hello(void);
bool indicators_family_hello_active(void);
