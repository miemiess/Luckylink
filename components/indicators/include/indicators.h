/*
 * 指示灯：红色录音灯和中央 RGB 灯的唯一写入者（开发规范 5.6）。
 *
 * 效果与优先级（由高到低）：
 *   0 RGB 测试       彩虹色循环（APP 的 RGB_TEST 命令或调试命令打开），盖过下面全部效果
 *   1 故障/拒绝      RGB 红色闪烁 3 次
 *   2 录音           红色小灯（录音灯）常亮，RGB 熄灭
 *   3 播放留言       RGB 白色常亮
 *   4 问候/录音送达  RGB 绿色亮 0.3 秒
 *   5 收件箱为空     只响“叮”一声（由播放器发声），不亮灯
 *   6 家人问候待查看 RGB 黄色呼吸，按任一键结束
 *   7 有未播放留言   RGB 黄色闪烁
 *   8 低电量         RGB 红色呼吸
 *   9 配对窗口       RGB 蓝色闪烁
 *  10 未连接         RGB 蓝色常亮
 *  11 已连接空闲     熄灭
 *
 * 红色录音灯只表示麦克风正在有效采集，由 indicators_set_recording() 立即控制。
 * 所有函数可在任意任务调用。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t indicators_init(void);

void indicators_set_recording(bool on);
void indicators_set_playing(bool on);
void indicators_set_unplayed(bool on);
void indicators_set_low_battery(bool on);
void indicators_set_connected(bool on);
void indicators_set_pairing(bool on);

/* 问候被 APP 确认、录音交付给 APP 时调用：绿色亮 0.3 秒 */
void indicators_notify_success(void);
void indicators_notify_fault(void);

/* 家人问候：开始提示（黄色呼吸，直到按键）/ 结束 / 是否仍在提示 */
void indicators_start_family_hello(void);
void indicators_stop_family_hello(void);
bool indicators_family_hello_active(void);

/* RGB 测试：彩虹色一直循环，period_ms 为转一圈的时长。只在内存里，重启或关闭后恢复正常灯效 */
#define INDICATORS_RAINBOW_DEFAULT_MS   3000
#define INDICATORS_RAINBOW_MIN_MS       500
#define INDICATORS_RAINBOW_MAX_MS       60000
void indicators_set_rainbow(bool on, uint32_t period_ms);
bool indicators_rainbow_active(void);
