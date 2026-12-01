/*
 * 业务层配置：固件版本、FreeRTOS 任务表、与硬件无关的交互参数。
 * 引脚和电气参数在 components/bsp_board/include/bsp_board_config.h，不在这里。
 */
#pragma once

#include "bsp_board.h"

#define APP_FW_VERSION                  "0.2.0"

/* ---------------- FreeRTOS 任务表 ----------------
 * 优先级数值越大越优先（NimBLE host 任务由 sdkconfig 配置）。规则：
 *   1. 任务只在各模块的 init / start 函数里创建，栈和优先级只用这里的宏；
 *   2. 模块之间只通过队列 / 回调入队通信，业务状态只由控制器任务修改；
 *   3. 回调运行在调用方任务里，只做复制和入队，不做阻塞操作。 */
#define APP_TASK_CONTROLLER_PRIO        8       /* 业务控制器：事件分发、协议、状态机 */
#define APP_TASK_CONTROLLER_STACK       6144
#define APP_TASK_RECORDER_PRIO          7       /* 录音：I2S 读取不能被打断太久 */
#define APP_TASK_RECORDER_STACK         4096
#define APP_TASK_RECORDER_ERASE_PRIO    1       /* 录音槽后台擦除时临时降到此优先级 */
#define APP_TASK_PLAYER_PRIO            7       /* 播放：I2S 写入 */
#define APP_TASK_PLAYER_STACK           3072
#define APP_TASK_BUTTONS_PRIO           6       /* 按键扫描与手势识别 */
#define APP_TASK_BUTTONS_STACK          3072
#define APP_TASK_INDICATORS_PRIO        3       /* 灯效刷新 */
#define APP_TASK_INDICATORS_STACK       3072
#define APP_TASK_BATTERY_PRIO           2       /* 电池采样 */
#define APP_TASK_BATTERY_STACK          3072
#define APP_TASK_CONSOLE_PRIO           2       /* 调试命令 */
#define APP_TASK_CONSOLE_STACK          3072

/* ---------------- 按键交互（规范第 5、7 节）---------------- */
#define APP_BTN_POLL_MS                 10
#define APP_BTN_DEBOUNCE_MS             30
#define APP_BTN_LONG_PRESS_MS           600     /* 按键2：达到此时长为长按（录音） */
#define APP_BTN_FACTORY_RESET_MS        8000    /* 两个键同时按住此时长：恢复出厂 */
#define APP_PAIRING_WINDOW_S            120     /* 唤醒后开放配对的时长（规范 7.2） */

/* ---------------- 电池（规范第 10 节）---------------- */
#define APP_BAT_SAMPLE_PERIOD_MS        30000
#define APP_BAT_VALID_MIN_MV            2500    /* 超出此范围按“未知”处理 */
#define APP_BAT_VALID_MAX_MV            4500

/* ---------------- 存储分区（partitions.csv，按 4MB 布局）---------------- */
#define APP_CLIP_PARTITION_LABEL        "clips"
#define APP_CLIP_PARTITION_SUBTYPE      0x40
#define APP_INBOX_PARTITION_LABEL       "inbox"
#define APP_INBOX_PARTITION_SUBTYPE     0x41

/* ---------------- 收件箱 ---------------- */
#define APP_INBOX_MAX_MSGS              8
