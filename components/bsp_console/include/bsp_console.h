/*
 * USB Serial/JTAG 控制台（ESP32-S3 原生 USB，Type-C 口）。
 *
 * 安装驱动后日志输出也改走驱动，避免驱动和直写寄存器两条路径抢同一个 FIFO；
 * 电脑没在读时日志最多等 50 ms 就丢弃，不会卡住业务。
 */
#pragma once

#include <stddef.h>
#include "esp_err.h"

esp_err_t bsp_console_init(void);

/* 阻塞读一行（回车或换行结束，不含行尾），超长部分丢弃。返回行长度 */
size_t bsp_console_read_line(char *line, size_t max);
