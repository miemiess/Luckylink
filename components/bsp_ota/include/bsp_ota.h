/*
 * OTA 板级支持包（components/bsp_ota）：
 *   1. 分区表保护程序：启动时审计物理 Flash 容量、分区对齐、边界不越界、任意两分区无重叠、
 *      业务数据分区（nvs / otadata / clips / inbox）存在且与双 OTA 槽完全隔离；
 *   2. 回滚保护自检：配合 CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE，检测新固件 PENDING_VERIFY 状态，
 *      关键初始化失败时自动回滚旧槽位，稳定运行或 APP 确认后标记 VALID；
 *   3. 官方 BLE OTA 集成：应用 espressif/ble_ota^0.1.18 协议与回调接口，在现有 NimBLE 实例上挂载
 *      带加密与所有者鉴权的 0x8018 服务（0x8020 RECV_FW / 0x8021 PROGRESS_BAR / 0x8022 COMMAND /
 *      0x8023 CUSTOMER），扇区 CRC16-CCITT + 全镜像 CRC32 + ESP-IDF 镜像头五重校验，后台独立任务异步写 Flash。
 *
 * 线程安全性：
 *   - bsp_ota_verify_partitions / bsp_ota_init 在启动阶段单线程调用；
 *   - bsp_ota_get_status / bsp_ota_is_pending_verify 可在任意任务调用；
 *   - GATT 回调运行在 NimBLE Host 任务中，仅做 RAM 组包与 CRC16 校验，绝不执行 Flash 擦写；
 *   - Flash 擦写由内部专用任务完成，进度与异常通过 on_event 回调通知控制器（回调只应做入队）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 官方 espressif/ble_ota 0x8018 服务与特征 16-bit UUID */
#define BSP_OTA_BLE_SVC_UUID16          0x8018
#define BSP_OTA_BLE_CHR_RECV_FW_UUID16  0x8020
#define BSP_OTA_BLE_CHR_BAR_UUID16      0x8021
#define BSP_OTA_BLE_CHR_COMMAND_UUID16  0x8022
#define BSP_OTA_BLE_CHR_CUSTOM_UUID16   0x8023

#define BSP_OTA_SECTOR_SIZE             4096u
#define BSP_OTA_ACK_LEN                 20u

/* 受保护的数据分区约束项 */
typedef struct {
    const char *label;          /* 分区名，例如 "clips"、"inbox" */
    uint8_t subtype;            /* data 子类型，例如 0x40、0x41 */
    uint32_t min_bytes;         /* 允许的最小字节数 */
} bsp_ota_protected_data_t;

/* 启动与升级前的分区表保护规则 */
typedef struct {
    uint32_t min_flash_bytes;   /* 物理 Flash 最小容量（例如 4 * 1024 * 1024） */
    uint32_t min_app_bytes;     /* 单个 OTA 槽最小容量（例如 960 * 1024） */
    const bsp_ota_protected_data_t *data_partitions;
    size_t data_partition_count;
} bsp_ota_partition_rules_t;

/* 分区诊断快照 */
typedef struct {
    uint32_t flash_bytes;
    char running_label[17];
    uint32_t running_addr;
    uint32_t running_size;
    char target_label[17];
    uint32_t target_addr;
    uint32_t target_size;
    bool pending_verify;        /* 当前固件处于升级后首次启动待确认状态 */
    bool rollback_possible;     /* 另一槽位存在可回退的有效固件 */
    char last_invalid_label[17];/* 若刚发生过失败回滚，记录失败槽位名，否则为空字符串 */
} bsp_ota_diag_t;

/* OTA 运行阶段（与协议层 LL_EVT_OTA_PROGRESS 对齐） */
typedef enum {
    BSP_OTA_PHASE_IDLE = 0,
    BSP_OTA_PHASE_READY = 1,        /* 已通过前置校验，等待 0x8022 START 与 0x8020 扇区数据 */
    BSP_OTA_PHASE_RECEIVING = 2,    /* 正在接收并异步写入非活动 OTA 分区 */
    BSP_OTA_PHASE_VERIFYING = 3,    /* 数据收齐，正在做全镜像 CRC32 与 ESP-IDF 镜像校验 */
    BSP_OTA_PHASE_COMMITTED = 4,    /* 已切换引导分区，准备重启 */
    BSP_OTA_PHASE_ABORTED = 5,      /* 主动取消或断线中止 */
    BSP_OTA_PHASE_ERROR = 6,        /* 校验/写入/超时失败 */
    BSP_OTA_PHASE_CONFIRMED = 7,    /* 新固件已通过自检或 APP 确认，取消回滚 */
} bsp_ota_phase_t;

/* OTA 错误原因细分 */
typedef enum {
    BSP_OTA_ERR_NONE = 0,
    BSP_OTA_ERR_INVALID_ARG,
    BSP_OTA_ERR_NO_SPACE,
    BSP_OTA_ERR_BAD_HEADER,         /* 非 ESP32-S3 镜像或 project_name 不匹配 */
    BSP_OTA_ERR_SAME_VERSION,       /* 要求严格升级版本时检测到相同版本号 */
    BSP_OTA_ERR_CRC_MISMATCH,       /* 扇区 CRC16 或全镜像 CRC32 不匹配 */
    BSP_OTA_ERR_BAD_OFFSET,         /* 未收齐全部字节就请求提交 */
    BSP_OTA_ERR_FLASH_IO,           /* Flash 擦写或 esp_ota_end 校验失败 */
    BSP_OTA_ERR_ROLLBACK_STATE,     /* 当前固件未确认或无可回滚固件 */
    BSP_OTA_ERR_TIMEOUT,            /* 传输超时中止 */
} bsp_ota_err_t;

typedef struct {
    bsp_ota_phase_t phase;
    bsp_ota_err_t err;
    uint32_t session_id;
    uint32_t total_bytes;
    uint32_t written_bytes;
    uint32_t expected_crc32;
    uint32_t actual_crc32;
    uint16_t next_sector;
    uint16_t total_sectors;
    uint8_t percent;                /* 0..100 */
    bool pending_verify;
} bsp_ota_status_t;

/* 鉴权回调：NimBLE GATT 读写 0x8018 服务时调用，返回 true 表示该 conn_handle 为已加密授权的所有者 */
typedef bool (*bsp_ota_auth_cb_t)(uint16_t conn_handle);

/* 状态/进度异步通知回调：只应做轻量事件入队，不做阻塞操作 */
typedef void (*bsp_ota_event_cb_t)(const bsp_ota_status_t *status);

typedef struct {
    uint32_t writer_task_stack;     /* 0 表示默认 4096 */
    uint32_t writer_task_prio;      /* 0 表示默认 4 */
    bsp_ota_auth_cb_t is_authorized;
    bsp_ota_event_cb_t on_event;
} bsp_ota_config_t;

/* ---------------- 1. 分区表保护与回滚守卫 ---------------- */

/* 审计分区表完整性、对齐、无重叠、业务分区安全隔离以及双 OTA 槽可用性 */
esp_err_t bsp_ota_verify_partitions(const bsp_ota_partition_rules_t *rules, bsp_ota_diag_t *out);

/* 当前运行固件是否处于新升级后的 ESP_OTA_IMG_PENDING_VERIFY 待确认状态 */
bool bsp_ota_is_pending_verify(void);

/* 另一 OTA 槽位是否存在可回退的有效固件 */
bool bsp_ota_can_rollback(void);

/* 启动关键自检失败时调用：若处于 PENDING_VERIFY 且可回滚，则标记新固件无效并立即回滚重启 */
void bsp_ota_boot_guard_fail(const char *reason);

/* 确认当前固件工作正常，取消回滚标记（幂等） */
esp_err_t bsp_ota_confirm_app(void);

/* 立即回滚到上一个有效 OTA 槽位并重启（仅在 bsp_ota_can_rollback() 为 true 时成功，成功则不返回） */
esp_err_t bsp_ota_rollback_now(void);

/* 读取当前分区诊断信息（运行槽名称、目标槽最大可写字节数、待确认标志） */
void bsp_ota_get_diag(bsp_ota_diag_t *out);

/* ---------------- 2. BLE OTA 服务与会话生命周期 ---------------- */

/* 初始化官方 ble_ota 回调绑定与后台 Flash 写入任务（在 ble_gatts_add_svcs 前或后均可，建议在 BLE 初始化前调用） */
esp_err_t bsp_ota_init(const bsp_ota_config_t *config);

/* 向当前 NimBLE GATT Server 注册 0x8018 OTA 服务（在 ble_svc_gatt_init() 之后、nimble_port_freertos_init() 之前调用） */
esp_err_t bsp_ota_register_gatt(void);

/* 由 GAP 事件转发：处理客户端订阅 0x8020/0x8021/0x8022/0x8023 的通知/指示，返回 true 表示属于 OTA 特征 */
bool bsp_ota_on_gap_subscribe(uint16_t conn_handle, uint16_t attr_handle, bool notify_or_indicate);

/* 由 GAP 事件转发：连接断开时自动中止未完成的 OTA 并释放缓冲 */
void bsp_ota_on_gap_disconnect(uint16_t conn_handle);

/* 开启一次受控 OTA 会话（由业务层处理 CONTROL OTA_BEGIN 通过前置检查后调用） */
esp_err_t bsp_ota_begin_session(uint32_t session_id, uint32_t total_bytes, uint32_t expected_crc32,
                                bool strict_newer_version, bsp_ota_err_t *err_out);

/* 校验全镜像 CRC32 + ESP-IDF 镜像完整性，并切换下次启动分区到新固件槽位（不自动重启，由调用方延时发送应答后重启） */
esp_err_t bsp_ota_commit_session(uint32_t session_id, uint32_t total_bytes, uint32_t expected_crc32,
                                 bsp_ota_err_t *err_out);

/* 中止当前 OTA 会话并清理后台写状态（原运行固件与业务分区不受任何影响） */
void bsp_ota_abort_session(bsp_ota_err_t reason);

/* 查询当前 OTA 会话进度与状态快照（线程安全） */
void bsp_ota_get_status(bsp_ota_status_t *out);

/* 最近一次收到 OTA 数据或开始会话的单调时钟毫秒数（用于业务控制器做空闲超时保护） */
uint32_t bsp_ota_last_active_ms(void);

/* CRC16-CCITT (poly 0x1021, init 0x0000)，与 espressif/ble_ota 官方实现一致，供协议自检复用 */
uint16_t bsp_ota_crc16_ccitt(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif
