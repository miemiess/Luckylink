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
    /* 生产测试（Docs/生产测试.md）：测试模式下业务暂停，按 TEST_RUN 逐项测试硬件 */
    LL_OP_TEST_MODE     = 0x51,     /* obj=UNIX 时间（记结果用，可 0）；arg0=1 进入 / 0 退出 / 2 退出、恢复出厂并睡眠（任一键唤醒）；
                                     * 退出时 arg1=结果 0 不记录 / 1 通过 / 2 不通过，arg2=不通过项位图 */
    LL_OP_TEST_RUN      = 0x52,     /* obj=测试项 ll_test_item_t；arg0..arg2=参数（见各项说明） */
    LL_OP_TEST_STOP     = 0x53,     /* 中止当前测试项，灯灭、声停 */
    LL_OP_READ_BATTERY  = 0x54,     /* 即时读一次电池电压：COMMAND_RESULT.arg1 = 校准后 mV。
                                     * 只读，不更新电量状态，不动灯 */
    /* 展示版本（showcase 分支，Docs/展示版本.md） */
    LL_OP_SHOW_LIGHT    = 0x55,     /* arg0=ll_show_light_t（0xFF 只查询），arg1=0xRRGGBB，arg2=周期 ms（0 默认）；
                                     * RESULT.arg1 = 当前灯效 << 24 | 颜色。存 NVS */
    LL_OP_SHOW_MODE     = 0x56,     /* arg0=1 循环播放 / 0 普通（0xFF 只查询）；RESULT.arg1 = 当前模式。存 NVS */
    LL_OP_SHOW_VOICES   = 0x57,     /* 内置语音：arg0=1 开 / 0 关（0xFF 只查询）；
                                     * RESULT.arg1 = 开关 | 条数 << 8 | 总时长（0.1 秒）<< 16。存 NVS，默认开 */
    /* BLE OTA 固件升级管控（数据通道复用官方 0x8018 服务） */
    LL_OP_OTA_BEGIN     = 0x60,     /* obj=ota_id, arg0=total_bytes, arg1=crc32, arg2=flags */
    LL_OP_OTA_COMMIT    = 0x61,     /* obj=ota_id, arg0=total_bytes, arg1=crc32, arg2=reboot_ms */
    LL_OP_OTA_ABORT     = 0x62,     /* obj=ota_id (或 0 取消任意进行中升级) */
    LL_OP_OTA_CONFIRM   = 0x63,     /* obj=0, arg0=1 确认新固件取消回滚 / 0 立即回退旧槽位 */
} ll_opcode_t;

/* OTA_BEGIN 的 arg2 标志位（未定义位须为 0） */
#define LL_OTA_FLAG_STRICT_VER  0x01u   /* 1 = 拒绝刷入与当前固件版本号完全相同的镜像 */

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
    LL_EVT_OTA_PROGRESS      = 0x91,    /* obj=ota_id, arg0=written_bytes, arg1=ll_ota_progress_bits */
    LL_EVT_TEST_REPORT       = 0x92,    /* 测试结果：obj=ll_test_report_obj()，arg0/arg1=该字段的两个值 */
    LL_EVT_TEST_INPUT        = 0x93,    /* 测试模式下按键变化：obj=按下位图 ll_test_key_bit，arg0=变化位，
                                         * arg1=两次上报之间的原始电平跳变次数（抖动参考） */
    LL_EVT_SHOW_RECORD       = 0x94,    /* 展示版本代录：obj=序号，arg0=ll_show_rec_phase_t，arg1=结束时的时长 ms */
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
    LL_STATE_OTA = 7,           /* 正在进行 BLE OTA 升级 */
} ll_main_state_t;

/* 展示版本：SHOW_LIGHT.arg0 */
typedef enum {
    LL_SHOW_LIGHT_AUTO = 0,         /* 恢复业务灯效 */
    LL_SHOW_LIGHT_OFF = 1,          /* RGB 全灭 */
    LL_SHOW_LIGHT_SOLID = 2,        /* 常亮 */
    LL_SHOW_LIGHT_BREATHE = 3,      /* 呼吸，默认周期 2000 ms */
    LL_SHOW_LIGHT_BLINK = 4,        /* 闪烁（亮灭各半），默认周期 1000 ms */
    LL_SHOW_LIGHT_RAINBOW = 5,      /* 彩虹循环（忽略颜色），默认一圈 3000 ms */
} ll_show_light_t;
#define LL_SHOW_LIGHT_MAX   LL_SHOW_LIGHT_RAINBOW

/* 展示版本：SHOW_RECORD.arg0 */
typedef enum {
    LL_SHOW_REC_STOP = 0,           /* 按键2松开，arg1 = 时长 ms */
    LL_SHOW_REC_START = 1,          /* 按键2长按：上位机开始用电脑麦克风录音 */
    LL_SHOW_REC_LIMIT = 2,          /* 满 30 秒自动结束，arg1 = 30000 */
} ll_show_rec_phase_t;

/* 展示版本内置语音的编号：PLAYBACK_STARTED / FINISHED 的 object_id = 基数 + 序号（0 起）。
 * 不在播放列表里；下行留言不得使用这个范围的 msg_id */
#define LL_SHOW_VOICE_ID_BASE   0xFFFF0000u
#define LL_SHOW_IS_VOICE(id)    ((uint32_t)(id) >= LL_SHOW_VOICE_ID_BASE)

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
    LL_MODULE_OTA = 9,
} ll_module_t;

/* OTA 阶段（LL_EVT_OTA_PROGRESS.arg1 的 bits8..15） */
typedef enum {
    LL_OTA_PHASE_IDLE = 0,
    LL_OTA_PHASE_READY = 1,
    LL_OTA_PHASE_RECEIVING = 2,
    LL_OTA_PHASE_VERIFYING = 3,
    LL_OTA_PHASE_COMMITTED = 4,
    LL_OTA_PHASE_ABORTED = 5,
    LL_OTA_PHASE_ERROR = 6,
    LL_OTA_PHASE_CONFIRMED = 7,
} ll_ota_phase_t;

/* 生产测试项（TEST_RUN.object_id）。每项回一组 TEST_REPORT，字段号从 0 起，最后一帧带结束标志。
 * TEST_REPORT.status：OK 执行完成（是否合格由 APP 按门限判断）；UNSUPPORTED 未开启或不支持；
 * IO_ERROR 硬件读写失败；CRC_MISMATCH 数据校验不一致；TIMEOUT 被 TEST_STOP 中止。
 * 有符号值按 32 位补码传输；dB 值 ×100。 */
typedef enum {
    LL_TEST_SYS_INFO   = 1,     /* f0 Flash 字节, 芯片版本 | 核数<<16；f1 复位原因, 运行毫秒；
                                 * f2 空闲堆, 最小空闲堆；f3 上次测试结果, 不通过位图；f4 上次测试时间, 0 */
    LL_TEST_PARTITIONS = 2,     /* f0 Flash 字节, 标志(bit0 待确认 bit1 可回滚)；f1 运行槽地址, 大小；
                                 * f2 目标槽地址, 大小；f3 clips 大小, inbox 大小 */
    LL_TEST_NVS        = 3,     /* f0 不一致字节数, 耗时 us */
    LL_TEST_FLASH      = 4,     /* clips 分区末尾录音用不到的扇区擦写读校验。f0 偏移, 不一致字节数；
                                 * f1 擦除 us, 写入 us；f2 读取 us, 0 */
    LL_TEST_RSSI       = 5,     /* f0 连接 RSSI dBm, 0 */
    LL_TEST_REC_LED    = 6,     /* arg0 0 灭 / 1 亮 / 2 演示（亮 2 s、灭 0.5 s、闪 3 次）。f0 模式, 0 */
    LL_TEST_RGB        = 7,     /* arg0 0xRRGGBB，arg1 保持毫秒（0 一直保持到下一条）。f0 颜色, 毫秒 */
    LL_TEST_MIC        = 8,     /* arg0 采样毫秒 200..5000。f0 RMS dBFS, 峰值；f1 直流, 削顶样本数；
                                 * f2 零值样本数, 总样本数；f3 100 ms 窗口最大 RMS dBFS, 溢出 */
    LL_TEST_TONE       = 9,     /* arg0 频率 100..7000 Hz，arg1 毫秒 100..5000，arg2 音量 0..100（0 板级默认）。
                                 * f0 频率, 毫秒 */
    LL_TEST_LOOPBACK   = 10,    /* 喇叭→麦克风。arg0 频率（0 为 1000），arg1 每段毫秒（0 为 1000）。
                                 * f0 静音时该频率 dBFS, 放音时 dBFS；f1 静音 RMS dBFS, 放音 RMS dBFS */
    LL_TEST_BATTERY    = 11,    /* f0 原始 mV, 校准后 mV；f1 增益×10000, 偏移 mV；f2 已校准, 电量等级 */
    LL_TEST_BAT_CAL    = 12,    /* arg0 万用表实测 mV。字段同 BATTERY */
    LL_TEST_BAT_LOAD   = 13,    /* arg0 放音毫秒（0 为 2000）。f0 空载 mV, 带载 mV */
    LL_TEST_ITEM_MAX   = 13,
} ll_test_item_t;

#define LL_TEST_REPORT_FINAL    0x80000000u
/* TEST_REPORT.object_id：bits0..7 测试项，bits8..15 字段号，bit31 本项最后一帧 */
static inline uint32_t ll_test_report_obj(uint8_t item, uint8_t field, bool final)
{
    return item | ((uint32_t)field << 8) | (final ? LL_TEST_REPORT_FINAL : 0);
}

/* TEST_INPUT 的按键位 */
#define LL_TEST_KEY_HELLO       0x01u   /* 按键1（SW5） */
#define LL_TEST_KEY_VOICE       0x02u   /* 按键2（SW4） */
#define LL_TEST_KEY_BOOT        0x04u   /* BOOT（SW1） */

/* TEST_MODE.arg0 */
#define LL_TEST_MODE_EXIT       0
#define LL_TEST_MODE_ENTER      1
#define LL_TEST_MODE_EXIT_RESET 2       /* 退出、恢复出厂并深睡（生产测试结束装箱；用户按任一键唤醒后绑定） */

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

/* 组装 LL_EVT_OTA_PROGRESS.arg1 位域：bits0..7=百分比(0..100)，bits8..15=阶段，bits16..31=下一扇区号 */
uint32_t ll_ota_progress_bits(uint8_t percent, ll_ota_phase_t phase, uint16_t next_sector);

/* 音频和留言的 CRC 统一用 CRC32/ISO-HDLC：bsp_crc32()（bsp_crc32.h） */

/* 用规范第 13 节的报文样例自检编解码和 CRC，全部通过返回 true */
bool ll_protocol_selftest(void);
