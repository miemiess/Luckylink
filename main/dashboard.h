/*
 * 开发板专用的 LCD 界面（产品没有屏幕，只用于演示和调试）：
 *
 *   第 1 行      设备名、固件版本；右上角的小圆点模拟中央 RGB 灯（由 board 组件绘制）
 *   第 2～5 行   连接状态、主状态、电量和待确认问候数、录音片段
 *   下半屏       调试信息：实时滚动显示 LuckyLink 各模块的日志（与串口日志同源），
 *                以及任何模块的警告和错误。警告为黄色，错误为红色
 */
#pragma once

#include "board_config.h"

#if BOARD_HAS_LCD

/* 开始把日志同步到屏幕。尽早调用，才能看到启动阶段的日志 */
void dashboard_log_init(void);

/* 启动界面刷新任务。须在 app_controller_start() 之后调用 */
void dashboard_start(void);

#else
/* 没有屏幕的板子（产品 PCB）：不编译 dashboard.c，调用处保持不变 */
static inline void dashboard_log_init(void) {}
static inline void dashboard_start(void) {}
#endif
