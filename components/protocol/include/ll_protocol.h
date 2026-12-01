/*
 * LuckyLink BLE 协议版本 2 的纯编解码（开发规范第 8、9、10 节）。
 * 只做字节序列和结构体之间的转换，不操作任何硬件。
 * 全部整数为小端；按偏移显式编码，不直接发送 C 结构体内存。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LL_PROTOCOL_VERSION     2
#define LL_FRAME_LEN            20      /* CONTROL 和 EVENT 帧的固定长度 */
#define LL_AUDIO_HEADER_LEN     8       /* clip_id/msg_id + offset */
#define LL_NOTIFY_MAX_LEN       244     /* 单次 notify / RX_AUDIO 写入的最大长度 */
#define LL_MAX_WINDOW           8       /* 上下行窗口包数上限 */

/* 固定音频格式：16 kHz、单声道、有符号 PCM16 小端（上下行相同） */
#define LL_AUDIO_CODEC_PCM16    1
#define LL_AUDIO_SAMPLE_RATE    16000
#define LL_AUDIO_BYTES_PER_SEC  32000
#define LL_AUDIO_MAX_MS         30000
#define LL_AUDIO_MIN_MS         300
#define LL_AUDIO_MAX_BYTES      (LL_AUDIO_BYTES_PER_SEC * (LL_AUDIO_MAX_MS / 1000))
#define LL_AUDIO_MIN_BYTES      (LL_AUDIO_BYTES_PER_SEC * LL_AUDIO_MIN_MS / 1000)

/* CONTROL opcode（APP -> 设备） */
typedef enum {
    /* 会话与通用 */
    LL_OP_SESSION_HELLO = 0x01,
    LL_OP_GET_STATUS    = 0x02,
    LL_OP_PING          = 0x30,
    /* 上行 */
    LL_OP_ACK_HELLO     = 0x03,
    LL_OP_LIST_CLIP     = 0x10,
    LL_OP_START_UPLOAD  = 0x11,
    LL_OP_AUDIO_ACK     = 0x12,
    LL_OP_COMMIT_CLIP   = 0x13,
    LL_OP_PAUSE_UPLOAD  = 0x14,
    /* 下行 */
    /* 0x20 保留（原 SET_UNREAD，播放列表方案下取消，返回 UNSUPPORTED） */
    LL_OP_APP_HELLO     = 0x21,
    LL_OP_ACK_HELLO_RESULT = 0x22,
    LL_OP_MSG_BEGIN     = 0x40,
    LL_OP_MSG_COMMIT    = 0x41,
    LL_OP_MSG_ABORT     = 0x42,
    LL_OP_MSG_LIST      = 0x43,
    LL_OP_MSG_DELETE    = 0x44,
    LL_OP_SET_PLAY_MODE = 0x45,
    LL_OP_MSG_MOVE      = 0x46,
    /* 诊断 */
    LL_OP_RGB_TEST      = 0x50,     /* arg0 = 1 彩虹 / 0 停止；arg1 = 一圈毫秒数，0 为默认 */
} ll_opcode_t;

/* EVENT 类型（设备 -> APP） */
typedef enum {
    LL_EVT_COMMAND_RESULT    = 0x80,
    LL_EVT_STATUS            = 0x81,
    LL_EVT_HELLO             = 0x82,
    LL_EVT_RECORD_STARTED    = 0x83,
    LL_EVT_RECORD_STOPPED    = 0x84,
    LL_EVT_CLIP_META         = 0x85,
    LL_EVT_UPLOAD_PAUSED     = 0x86,
    LL_EVT_CLIP_COMMITTED    = 0x87,
    LL_EVT_PLAYBACK_STARTED  = 0x88,
    LL_EVT_PLAYBACK_FINISHED = 0x89,
    LL_EVT_RX_ACK            = 0x8A,
    LL_EVT_MSG_STORED        = 0x8B,
    LL_EVT_INBOX_ITEM        = 0x8C,
    LL_EVT_PLAYLIST          = 0x8D,
    LL_EVT_APP_HELLO_RESULT  = 0x8E,
    LL_EVT_ERROR             = 0x8F,
    LL_EVT_FACTORY_RESET     = 0x90,    /* 挂坠已恢复出厂，随后断开并睡眠；参数全为 0 */
} ll_event_type_t;

/* 扫描响应里的厂商数据（APP 不连接就能判断挂坠是否已绑定）：
 * 公司 ID 0xFFFF（蓝牙规范保留给测试用，量产前换成正式 ID）、格式版本、标志、device_id 前 8 字节 */
#define LL_ADV_COMPANY_ID       0xFFFF
#define LL_ADV_FORMAT           1
#define LL_ADV_FLAG_PAIRED      0x01    /* 已绑定；为 0 表示处于配对广播态（出厂或刚恢复出厂） */
#define LL_ADV_DEVICE_ID_LEN    8

/* 状态码 */
typedef enum {
    LL_OK = 0,
    LL_BAD_VERSION = 1,
    LL_BAD_LENGTH = 2,
    LL_BAD_ARGUMENT = 3,
    LL_UNAUTHORIZED = 4,
    LL_BUSY = 5,
    LL_NO_SPACE = 6,
    LL_NOT_FOUND = 7,
    LL_BAD_OFFSET = 8,
    LL_CRC_MISMATCH = 9,
    LL_IO_ERROR = 10,
    LL_TOO_SHORT = 11,
    LL_LOW_BATTERY = 12,
    LL_UNSUPPORTED = 13,
    LL_NOT_READY = 14,
    LL_TIMEOUT = 15,
    LL_STALE_LIST = 16,         /* MSG_MOVE 带的列表版本号不是最新的 */
} ll_status_t;

/* 主状态（STATUS.arg1 的 bits0..7） */
typedef enum {
    LL_STATE_BOOT = 0,
    LL_STATE_IDLE = 1,
    LL_STATE_RECORDING = 2,
    LL_STATE_FINALIZING = 3,
    LL_STATE_CLIP_PENDING = 4,
    LL_STATE_UPLOADING = 5,
    LL_STATE_FAULT = 6,
} ll_main_state_t;

/* 录音停止原因（RECORD_STOPPED.arg1） */
typedef enum {
    LL_STOP_RELEASED = 0,
    LL_STOP_LIMIT = 1,
    LL_STOP_ERROR = 2,
} ll_stop_reason_t;

/* 播放结束原因（PLAYBACK_FINISHED.arg1） */
typedef enum {
    LL_PLAY_END_COMPLETE = 0,
    LL_PLAY_END_STOPPED = 1,        /* 播放中按键2短按：停止，留言保留 */
    LL_PLAY_END_RECORDING = 2,      /* 按键2长按录音打断，留言保留 */
    LL_PLAY_END_ERROR = 3,
    LL_PLAY_END_DELETED = 4,
} ll_play_end_t;

/* 家人问候的结果（APP_HELLO_RESULT.arg0） */
typedef enum {
    LL_HELLO_CONFIRMED = 0,     /* 老人在黄灯呼吸时按了 HELLO 键 */
    LL_HELLO_TIMEOUT = 1,       /* 累计 12 小时没有确认，自动取消 */
} ll_hello_result_t;

/* 留言状态（INBOX_ITEM.arg1 的 bits0..7） */
typedef enum {
    LL_MSG_RECEIVING = 0,       /* 接收中，不在播放列表里 */
    LL_MSG_QUEUED = 1,          /* 在播放列表里等待播放 */
    LL_MSG_PLAYING = 2,         /* 正在播放（仍在列表里，播完才删除） */
} ll_msg_state_t;

/* ERROR 事件的子模块编号（arg0），本固件自行定义 */
typedef enum {
    LL_MODULE_CONTROLLER = 1,
    LL_MODULE_RECORDER = 2,
    LL_MODULE_CLIP_STORE = 3,
    LL_MODULE_EVENT_STORE = 4,
    LL_MODULE_TRANSFER = 5,
    LL_MODULE_INBOX = 6,
    LL_MODULE_RX_TRANSFER = 7,
    LL_MODULE_PLAYER = 8,
} ll_module_t;

typedef struct {
    uint8_t version;
    uint8_t opcode;
    uint16_t tx_id;         /* 1..65535，到 65535 后回绕到 1（0 不合法） */
    uint32_t object_id;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t arg2;
} ll_control_t;

typedef struct {
    uint8_t type;
    uint8_t flags;
    uint8_t status;
    uint32_t sequence;
    uint32_t object_id;
    uint32_t arg0;
    uint32_t arg1;
} ll_event_t;

/* STATUS.arg1 的各个字段 */
typedef struct {
    ll_main_state_t state;
    uint8_t percent;            /* 未知填 255 */
    uint8_t battery_level;      /* 0..3 */
    bool has_clip;
    bool has_unacked_hello;
    bool receiving;             /* 下行接收中 */
    bool play_enabled;          /* 按键2短按播放开关 */
    bool playing;
    bool family_hello;          /* 家人问候待确认 */
    uint8_t queued;             /* 播放列表里的留言条数 */
} ll_status_fields_t;

/* 解码 CONTROL 帧。只检查长度（必须为 20），版本和 opcode 由调用者判断 */
bool ll_control_decode(const uint8_t *data, size_t len, ll_control_t *out);

/* 编码 CONTROL 帧（测试和工具使用） */
void ll_control_encode(const ll_control_t *control, uint8_t out[LL_FRAME_LEN]);

/* 编码 EVENT 帧，version 固定写 LL_PROTOCOL_VERSION */
void ll_event_encode(const ll_event_t *event, uint8_t out[LL_FRAME_LEN]);

/* 给定 ATT MTU 时一个音频包最多携带的 PCM 字节数（恒为偶数）：
 * MTU 23 -> 12，MTU 247 及以上 -> 236。上下行相同 */
size_t ll_audio_max_data(uint16_t mtu);

/* 写音频包头（8 字节）：对象 ID + 偏移 */
void ll_audio_header_encode(uint32_t object_id, uint32_t offset,
                            uint8_t out[LL_AUDIO_HEADER_LEN]);

/* 读音频包头。len 不足 8 时返回 false */
bool ll_audio_header_decode(const uint8_t *data, size_t len, uint32_t *object_id,
                            uint32_t *offset);

/* 组装 STATUS.arg1 位域 */
uint32_t ll_status_bits(const ll_status_fields_t *fields);

/* CRC32/ISO-HDLC，可分段累加：首段 crc 传 0，之后传上一次的返回值。
 * ll_crc32(0, "123456789", 9) == 0xCBF43926 */
uint32_t ll_crc32(uint32_t crc, const void *data, size_t len);

/* 用规范第 13 节的报文样例自检编解码，全部通过返回 true */
bool ll_protocol_selftest(void);
