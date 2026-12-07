/*
 * 生产测试的硬件测试层（只用于本工程，协议和测试项见 Docs/生产测试.md）。
 *
 *  - 经 bsp_board() 的句柄驱动硬件，不理解 BLE 和业务状态，由控制器的测试模式（app_test.c）调用；
 *  - 一个后台任务串行执行测试项，采样、放音等长操作不阻塞控制器；
 *  - 激活期间每 5 ms 读一次按键（按键1、按键2、BOOT），去抖后经 on_input 上报；
 *  - 每个测试项的全部测量值经 on_report 一次交回。回调运行在测试任务里，只应复制和入队。
 * 只做测量，不判定合格与否：门限在上位机，换门限不用改固件。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "ll_protocol.h"

#define HW_TEST_MAX_FIELDS      6

typedef struct {
    uint8_t item;           /* ll_test_item_t */
    uint8_t status;         /* ll_status_t，见 ll_protocol.h 中 ll_test_item_t 的说明 */
    uint8_t count;          /* 有效字段数 */
    uint32_t field[HW_TEST_MAX_FIELDS][2];
} hw_test_report_t;

typedef struct {
    void (*on_report)(const hw_test_report_t *report);
    /* pressed / changed 用 LL_TEST_KEY_* 位；edges 为两次上报之间的原始电平跳变次数 */
    void (*on_input)(uint32_t pressed, uint32_t changed, uint32_t edges);
} hw_test_callbacks_t;

/* 创建测试任务（平时阻塞，不占 CPU）。在 bsp_board_init() 和 bsp_board_audio_init() 之后调用 */
esp_err_t hw_test_init(const hw_test_callbacks_t *callbacks);

/* 进入 / 退出测试模式：接管或交还指示灯、开始或停止读键；退出时中止正在执行的测试项 */
void hw_test_set_active(bool active);
bool hw_test_active(void);

/* 检查参数并排队执行一项。返回 LL_OK、LL_NOT_READY（未激活）、LL_BUSY（上一项未完成）、
 * LL_BAD_ARGUMENT（测试项或参数无效）。结果稍后经 on_report 交回 */
ll_status_t hw_test_run(uint8_t item, uint32_t arg0, uint32_t arg1, uint32_t arg2);

/* 中止当前和已排队的测试项（它们以 LL_TIMEOUT 结束） */
void hw_test_stop(void);

/* 记下本次生产测试的结果（NVS "ll_test"，恢复出厂不清除），SYS_INFO 会回读 */
esp_err_t hw_test_save_result(uint32_t unix_time, uint32_t result, uint32_t failed_mask);
