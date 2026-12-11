/*
 * 业务层配置：固件版本、FreeRTOS 任务表、与硬件无关的交互参数。
 * 引脚和电气参数在 components/bsp_board/include/bsp_board_config.h，不在这里。
 * 本文件不 include bsp_board.h：存储、协议等与硬件无关的模块包含它时不会看到硬件接口，
 * 真正访问硬件的文件自己 include "bsp_board.h"。
 */
#pragma once

/* 展示版本（showcase 分支）：版本号带 -show。见 Docs/展示版本.md
 * 版本标记写进 INFO 特征：
 *   "variant"：APP_FW_VARIANT（普通固件没有这个字段，上位机按 "std" 处理）；
 *   "mic"：挂坠是否用自己的麦克风录音（普通固件没有这个字段，按 true 处理）。
 * APP_SHOW_NO_MIC = 1：展会无麦克风版。长按按键2不采集，只发 SHOW_RECORD 事件，由上位机用电脑麦克风代录；
 * APP_SHOW_NO_MIC = 0：展示版但麦克风正常。录音、上传与普通固件相同，灯效和循环播放照常可用。 */
#define APP_FW_VERSION                  "0.2.1-show"
#define APP_FW_VARIANT                  "show"
#define APP_SHOW_NO_MIC                 1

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
#define APP_TASK_OTA_PRIO               4       /* BLE OTA 后台异步写 Flash 与镜像校验 */
#define APP_TASK_OTA_STACK              4096
#define APP_TASK_INDICATORS_PRIO        3       /* 灯效刷新 */
#define APP_TASK_INDICATORS_STACK       3072
#define APP_TASK_BATTERY_PRIO           2       /* 电池采样 */
#define APP_TASK_BATTERY_STACK          3072
#define APP_TASK_TEST_PRIO              5       /* 生产测试：只在测试模式下工作（采样、放音、读键） */
#define APP_TASK_TEST_STACK             4096
#define APP_TASK_CONSOLE_PRIO           2       /* 调试命令 */
#define APP_TASK_CONSOLE_STACK          3072

/* ---------------- 按键交互（规范第 5、7 节）---------------- */
#define APP_BTN_POLL_MS                 10
#define APP_BTN_DEBOUNCE_MS             30
#define APP_BTN_LONG_PRESS_MS           600     /* 按键2：达到此时长为长按（录音） */
#define APP_BTN_FACTORY_RESET_MS        8000    /* 两个键同时按住此时长：恢复出厂并深度睡眠 */
#define APP_PAIRING_WINDOW_S            120     /* 未绑定时开放配对的时长，到期自动重开（规范 7.2） */
/* 睡眠（2026-12-11）：两键按满 8 秒 = 恢复出厂并深度睡眠，任一按键唤醒（响唤醒提示音）后开放配对；
 * BLE TEST_MODE arg0=2 相同。挂坠只在这里睡眠：未绑定时配对窗口到期直接重开。静默模式已删除 */

/* ---------------- 电池（规范第 11 节）---------------- */
/* 0：只按需读取（BLE READ_BATTERY、调试命令 bat、生产测试），不启动周期采样任务。
 *    电量一直报“未知”（STATUS / HELLO 电压 0），不亮低电量灯，不因电量拒绝播放和 OTA。
 * 1：恢复规范第 11 节的周期采样、分级、低电量灯和低电量拒绝 */
#define APP_BAT_AUTO_SAMPLE             0
#define APP_BAT_SAMPLE_PERIOD_MS        30000   /* 空载采样周期 */
#define APP_BAT_LOAD_PERIOD_MS          60000   /* 负载期间降频采样，只记带载电压 */
#define APP_BAT_LOAD_MAX_MS             300000  /* 负载持续超过此时长，带载读数也参与分级 */
#define APP_BAT_SETTLE_MS               2000    /* 负载结束后等电压回升再补测 */
#define APP_BAT_VALID_MIN_MV            2500    /* 超出此范围按“未知”处理 */
#define APP_BAT_VALID_MAX_MV            4500
#define APP_BAT_CAL_MIN_SPAN_MV         200     /* 两个校准点原始电压至少相差这么多才求增益 */
#define APP_BAT_OTA_MIN_MV              3800    /* OTA 前空载电压下限（原型值，待放电曲线标定） */

/* ---------------- 存储分区（partitions.csv，按 4MB 双 OTA 布局）---------------- */
#define APP_CLIP_PARTITION_LABEL        "clips"
#define APP_CLIP_PARTITION_SUBTYPE      0x40
#define APP_CLIP_PARTITION_MIN_BYTES    960000  /* 30 秒 16kHz PCM16 原件下限 */
#define APP_INBOX_PARTITION_LABEL       "inbox"
#define APP_INBOX_PARTITION_SUBTYPE     0x41
#define APP_INBOX_PARTITION_MIN_BYTES   960000  /* 至少容纳单条 30 秒留言（15 个 64KiB 块） */

/* ---------------- 收件箱 ---------------- */
#define APP_INBOX_MAX_MSGS              8

/* ---------------- BLE OTA 与回滚保护 ---------------- */
#define APP_OTA_IDLE_TIMEOUT_S          30      /* 升级途中超过此时长无数据到达则自动中止恢复业务 */
#define APP_OTA_CONFIRM_SOAK_S          15      /* 新固件启动自检通过后稳定运行此时长自动确认有效 */
#define APP_OTA_REBOOT_DEFAULT_MS       800     /* OTA_COMMIT 成功后等待通知发出的默认重启延时 */
#define APP_OTA_REBOOT_MIN_MS           200
#define APP_OTA_REBOOT_MAX_MS           5000

/* ---------------- 生产测试（Docs/生产测试.md）---------------- */
#define APP_TEST_IDLE_TIMEOUT_S         600     /* 测试模式下这么久没有测试命令则自动退出 */
