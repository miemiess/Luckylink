/*
 * BLE 外设：GAP、GATT、配对绑定和授权（开发规范第 7 节）。
 *
 *  - 设备是 Peripheral / GATT Server，只允许一个连接；
 *  - 广播包放 flags 和 128 位服务 UUID，名称 LuckyLink-XXXX 放扫描响应；
 *  - LE Secure Connections Just Works + bonding。只有在未绑定且配对窗口打开时才接纳新的绑定，
 *    绑定的手机成为“所有者”；其他手机配对后会被删除绑定并断开；
 *  - CONTROL 和 RX_AUDIO 特征要求链路加密，并且只接受所有者的写入；
 *  - EVENT / AUDIO 通知只发给已授权且已订阅的连接。
 *
 * NimBLE 回调里只做校验和入队：收到的 CONTROL 帧和链路变化通过回调交给业务控制器。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define BLE_SERVICE_DEVICE_ID_LEN   16
#define BLE_SERVICE_DEVICE_ID_HEX_SIZE (BLE_SERVICE_DEVICE_ID_LEN * 2 + 1)

typedef struct {
    bool connected;
    bool authorized;        /* 链路已加密，且对端是所有者 */
    bool event_subscribed;
    bool audio_subscribed;
    bool has_owner;         /* 已有绑定的所有者 */
    uint16_t mtu;
    uint16_t pairing_remaining_s;   /* 配对窗口剩余秒数，0 表示未打开 */
} ble_link_state_t;

typedef struct {
    /* 连接、授权、订阅、MTU 有变化时调用 */
    void (*on_link_changed)(void);
    /* 收到所有者写入的 CONTROL 帧（长度已校验为 20）。
     * 返回 false 表示队列已满，GATT 层回复资源不足 */
    bool (*on_control)(const uint8_t *frame);
    /* 收到所有者写入的 RX_AUDIO 包（长度 10..244）。只能复制入队 */
    bool (*on_rx_audio)(const uint8_t *data, size_t len);
} ble_service_callbacks_t;

/* 写入 INFO 特征（JSON）的设备信息；字符串须长期有效（通常是常量） */
typedef struct {
    const char *fw_version;
    const char *fw_variant;     /* 固件版本标记，如 "show"；NULL 表示普通固件，INFO 不写该字段 */
    bool mic;                   /* false：挂坠不用自己的麦克风录音（展会无麦克风版），INFO 写 "mic":false */
    const char *hw_name;
    uint32_t inbox_capacity;    /* 收件箱可用字节数 */
    uint32_t inbox_max_msgs;
} ble_service_info_t;

/* 初始化 NimBLE 并开始广播 */
esp_err_t ble_service_init(const ble_service_callbacks_t *callbacks,
                           const ble_service_info_t *info);

/* 当前链路状态快照，可在任意任务调用 */
void ble_service_get_state(ble_link_state_t *out);

/* 设备名（LuckyLink-XXXX） */
const char *ble_service_device_name(void);

/* 读取已初始化的设备 ID，格式与 INFO.device_id 相同（32 个小写十六进制字符）。 */
void ble_service_get_device_id_hex(char out[BLE_SERVICE_DEVICE_ID_HEX_SIZE]);

/* 发送 EVENT / AUDIO 通知。返回 false 表示没有发出（未就绪或发送缓冲已满），
 * 调用者应稍后重试，不能当作已发送 */
bool ble_service_notify_event(const uint8_t *data, size_t len);
bool ble_service_notify_audio(const uint8_t *data, size_t len);

/* 是否已有绑定的所有者。只读 NVS，可在 ble_service_init() 之前调用 */
bool ble_service_is_bound(void);

/* 打开配对窗口 seconds 秒。只在没有所有者时有意义：窗口内第一个完成绑定的手机成为所有者；
 * 已有所有者时不接受任何新绑定 */
void ble_service_open_pairing_window(uint16_t seconds);

/* 周期调用（约每秒一次）：关闭到期的配对窗口，断开长时间未授权的连接 */
void ble_service_tick(void);

/* 删除所有者和全部绑定并断开连接（恢复出厂 / 调试） */
void ble_service_unbind(void);

/* 指定连接句柄是否为当前已加密且通过所有者鉴权的连接（供 OTA GATT 服务鉴权回调使用） */
bool ble_service_is_conn_authorized(uint16_t conn_handle);

/* 当前连接的 RSSI（dBm）。没有连接返回 ESP_ERR_INVALID_STATE */
esp_err_t ble_service_conn_rssi(int8_t *rssi);

/* NimBLE Host 是否已完成同步并启动广播（供升级后回滚自检判断蓝牙栈健康状态） */
bool ble_service_host_synced(void);
