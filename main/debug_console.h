/*
 * 串口调试命令（115200，以回车结束），用来在没有人按键时模拟操作：
 *   hello        模拟按一下按键1
 *   rec <毫秒>   模拟按住按键2 指定时长后松开
 *   press        模拟按下按键2（不松开）
 *   release      模拟松开按键2
 *   pair         打开 60 秒配对窗口（等同长按 BOOT 5 秒）
 *   status       打印当前状态
 *   reset        恢复出厂：清空问候、录音和绑定
 * 模拟的按键和真实按键走同一条去抖和业务路径。
 */
#pragma once

void debug_console_start(void);
