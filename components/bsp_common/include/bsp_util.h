/*
 * 常用宏和小工具（只有头文件）。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BSP_ARRAY_SIZE(a)           (sizeof(a) / sizeof((a)[0]))
#define BSP_MIN(a, b)               ((a) < (b) ? (a) : (b))
#define BSP_MAX(a, b)               ((a) > (b) ? (a) : (b))
#define BSP_CLAMP(x, lo, hi)        ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define BSP_DIV_ROUND_UP(n, d)      (((n) + (d) - 1) / (d))
#define BSP_ALIGN_UP(n, align)      (BSP_DIV_ROUND_UP(n, align) * (align))
#define BSP_BIT(n)                  (1u << (n))

/* 从数组中删除第 index 项（后面的前移），返回新的元素个数 */
#define BSP_ARRAY_REMOVE(array, count, index)                                         \
    (memmove(&(array)[index], &(array)[(index) + 1],                                  \
             ((count) - (index) - 1) * sizeof((array)[0])),                           \
     (count) - 1)
