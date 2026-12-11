/*
 * 串口调试命令（Type-C 原生 USB，以回车结束），用来在没有人按键时模拟操作：
 *   hello            模拟按一下按键1
 *   short            模拟短按按键2（播放 / 停止）
 *   rec <毫秒>       模拟按住按键2 指定时长后松开（录音）
 *   press / release  模拟按下 / 松开按键2
 *   factory          模拟两个键同时按住 8 秒（恢复出厂并睡眠）
 *   tone [毫秒]      在收件箱里生成一条测试提示音留言
 *   fh <秒>          家人问候计时快进
 *   inbox            打印收件箱
 *   uid              打印 BLE INFO.device_id（LUCKYLINK_UID=<32 位小写 hex>）
 *   status           打印当前状态
 *   rainbow [毫秒] / rainbow off   RGB 灯彩虹测试
 *   reset            直接恢复出厂，然后重启
 *   ship             恢复出厂并睡眠，任一按键唤醒（与两键 8 秒、BLE TEST_MODE arg0=2 相同）
 * 出货固件关闭控制台（BOARD_DEBUG_CONSOLE = 0），联调时打开
 *   help             列出全部命令
 * 命令表和行读取由 ESP32S3_Luca_BSP 的 esp32s3_console 实现；
 * 模拟的按键和真实按键走同一条去抖和业务路径。
 */
#pragma once

void debug_console_start(void);
