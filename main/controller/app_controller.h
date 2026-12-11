/*
 * 业务控制器：唯一的业务状态拥有者（开发规范第 4、5、8、9、10 节）。
 * 实现按职责拆在 main/controller/ 下的几个文件里，见 app_priv.h。
 *
 * 按键、BLE、录音、播放模块只把事件投递到控制器的队列，由控制器任务串行处理：
 *   主状态  BOOT → IDLE → RECORDING → FINALIZING → CLIP_PENDING → UPLOADING → IDLE
 *   连接、播放、下行接收、短按播放开关、家人问候提示与主状态正交；
 *   READY = 已授权 + EVENT/AUDIO 已订阅 + 完成 SESSION_HELLO。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "battery.h"
#include "ble_service.h"
#include "clip_store.h"
#include "esp_err.h"
#include "ll_protocol.h"

/* 给显示界面用的状态快照 */
typedef struct {
    ll_main_state_t state;
    ble_link_state_t link;
    bool ready;
    battery_status_t battery;
    uint32_t hello_pending;     /* 未确认的 HELLO 数 */
    bool has_clip;              /* 有待上传的片段 */
    clip_info_t clip;
    uint32_t upload_acked;      /* 上传已确认的字节数 */
    /* 下行 */
    bool play_enabled;          /* 按键2短按播放开关 */
    uint8_t inbox_count;        /* 收件箱条数（含接收中的） */
    uint8_t inbox_unplayed;     /* 播放列表条数 */
    uint32_t playing_msg;       /* 正在播放的留言，0 表示没有 */
    uint32_t rx_msg;            /* 正在接收的留言，0 表示没有 */
    uint32_t rx_received;
    uint32_t rx_size;
    bool family_hello;          /* 有待确认的家人问候 */
    bool family_hello_lit;      /* 黄灯正在呼吸（不在暂停期） */
    uint32_t family_hello_s;    /* 已等待确认的秒数 */
    /* OTA 升级 */
    uint32_t ota_session;       /* 当前或最近一次 OTA 会话 ID */
    uint32_t ota_written;
    uint32_t ota_total;
    uint8_t ota_percent;
    bool ota_pending_verify;    /* 当前运行固件是否待自检确认 */
    char message[40];           /* 最近一条提示 */
} app_snapshot_t;

/* 初始化各业务模块并启动控制器任务。须在 esp32s3_nvs_init() 和 bsp_board_init() 之后调用 */
esp_err_t app_controller_start(void);

/* 读取状态快照，可在任意任务调用 */
void app_controller_get_snapshot(app_snapshot_t *out);

/* 恢复出厂：清空问候、录音、留言和绑定，然后重启（调试命令 reset）。与两键按住 8 秒相同 */
void app_controller_factory_reset(void);

/* 恢复出厂并睡眠（出货指令：串口 ship、BLE TEST_MODE arg0=2）：清空后深睡，任一按键唤醒；
 * 唤醒后响提示音并开放配对。挂坠只通过这条指令进入睡眠 */
void app_controller_factory_reset_sleep(void);

/* 调试用：在收件箱里生成一条 duration_ms 长的测试提示音留言（不经过 BLE） */
void app_controller_debug_add_tone(uint32_t duration_ms);

/* 调试用：让待确认的家人问候的计时快进 seconds 秒（验证 5 分钟 / 10 分钟 / 12 小时） */
void app_controller_debug_advance_family_hello(uint32_t seconds);

/* 调试用：打印收件箱内容 */
void app_controller_debug_list_inbox(void);
