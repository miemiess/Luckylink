"""LuckyLink v2 播放列表协议。协议层不依赖平台或事件循环。"""
import re
import struct
import zlib
from enum import IntEnum
from typing import NamedTuple

SERVICE, CONTROL, EVENT, AUDIO, INFO, RX_AUDIO = (
    f"b7e1000{i}-6c75-4c6b-9a21-4c75636b794c" for i in range(6)
)
RATE = 16_000
MIN_PCM, MAX_PCM = 9_600, 960_000


class Op(IntEnum):
    SESSION_HELLO = 0x01
    GET_STATUS = 0x02
    ACK_HELLO = 0x03
    LIST_CLIP = 0x10
    START_UPLOAD = 0x11
    AUDIO_ACK = 0x12
    COMMIT_CLIP = 0x13
    PAUSE_UPLOAD = 0x14
    APP_HELLO = 0x21
    ACK_HELLO_RESULT = 0x22
    PING = 0x30
    MSG_BEGIN = 0x40
    MSG_COMMIT = 0x41
    MSG_ABORT = 0x42
    MSG_LIST = 0x43
    MSG_DELETE = 0x44
    SET_PLAY_MODE = 0x45
    MSG_MOVE = 0x46
    RGB_TEST = 0x50  # 诊断：arg0=1 开始彩虹 / 0 停止；arg1=一圈毫秒数，0 为默认 3000，否则 500..60000
    TEST_MODE = 0x51  # 生产测试：obj=UNIX 时间；arg0=1 进入 / 0 退出 / 2 退出、恢复出厂并深睡（任一键唤醒）；arg1=结果；arg2=不通过位图
    TEST_RUN = 0x52   # obj=测试项，arg0..2=参数；测完发 TEST_REPORT
    TEST_STOP = 0x53  # 中止当前测试项
    READ_BATTERY = 0x54  # 诊断：按需读取电池电压，COMMAND_RESULT.arg1 返回 mV（或 IO_ERROR 时返回超范围读数/0）
    SHOW_LIGHT = 0x55    # 展示版：arg0=灯效(0..5, 0xFF查询), arg1=0xRRGGBB, arg2=周期ms(0默认或200..60000)
    SHOW_MODE = 0x56     # 展示版：arg0=1循环/0普通/0xFF查询
    SHOW_VOICES = 0x57   # 展示版：内置语音开关 arg0=1开/0关/0xFF查询
    OTA_BEGIN = 0x60
    OTA_COMMIT = 0x61
    OTA_ABORT = 0x62
    OTA_CONFIRM = 0x63


RGB_DEFAULT_MS = 3000
RGB_PERIOD_MS = (500, 60000)
BATTERY_MV_RANGE = (2500, 4500)
MAIN_STATES = ("启动", "空闲", "录音中", "收尾中", "录音待传", "上传中", "故障")

SHOW_QUERY = 0xFF
SHOW_PERIOD_MS = (200, 60000)
BUILTIN_VOICE_BASE = 0xFFFF0000
MAX_MSG_ID = BUILTIN_VOICE_BASE - 1
SHOW_LIGHT_MODES = (
    "恢复默认（AUTO）",
    "全灭（OFF）",
    "常亮（SOLID）",
    "呼吸（BREATHE）",
    "闪烁（BLINK）",
    "彩虹（RAINBOW）",
)
SHOW_RECORD_STOP, SHOW_RECORD_START, SHOW_RECORD_LIMIT = 0, 1, 2


class DeviceProfile(NamedTuple):
    variant: str
    mic: bool
    kind: str       # "std" | "show_mic" | "show_no_mic"
    label: str      # "普通版" | "展示版" | "展会无麦版"
    is_showcase: bool
    proxy_mic: bool


def parse_device_profile(info) -> DeviceProfile:
    """从 INFO 字典解析设备类型（缺省 variant='std', mic=True，不依赖 fw 后缀）。"""
    if not isinstance(info, dict):
        return DeviceProfile("std", True, "std", "普通版", False, False)
    raw_variant = info.get("variant")
    variant = raw_variant if isinstance(raw_variant, str) and raw_variant else "std"
    raw_mic = info.get("mic")
    if isinstance(raw_mic, bool):
        mic = raw_mic
    elif isinstance(raw_mic, int):
        mic = bool(raw_mic)
    else:
        mic = True
    if variant == "show":
        if mic:
            return DeviceProfile("show", True, "show_mic", "展示版", True, False)
        return DeviceProfile("show", False, "show_no_mic", "展会无麦版", True, True)
    return DeviceProfile(variant, mic, "std", "普通版", False, False)


def decode_show_light(arg1: int) -> tuple[int, int]:
    return (arg1 >> 24) & 0xFF, arg1 & 0xFFFFFF


def decode_show_voices(arg1: int) -> tuple[bool, int, float]:
    """解析 SHOW_VOICES 的 COMMAND_RESULT.arg1：位0-7开关、位8-15条数、位16-31总时长(0.1s)。"""
    enabled = bool(arg1 & 0xFF)
    count = (arg1 >> 8) & 0xFF
    duration_s = ((arg1 >> 16) & 0xFFFF) / 10.0
    return enabled, count, duration_s


def builtin_voice_index(object_id: int) -> int | None:
    """object_id >= 0xFFFF0000 为内置语音，返回 1 起序号；否则返回 None。"""
    if object_id >= BUILTIN_VOICE_BASE:
        return object_id - BUILTIN_VOICE_BASE + 1
    return None


def decode_show_record(ev) -> tuple[int, int, int]:
    if ev.kind != Kind.SHOW_RECORD:
        raise ValueError("不是 SHOW_RECORD 事件")
    return ev.obj, ev.a, ev.b


def main_state_name(bits):
    if bits is None:
        return "—"
    main = bits & 255
    return MAIN_STATES[main] if main < len(MAIN_STATES) else f"未知({main})"


class Kind(IntEnum):
    RESULT = 0x80
    STATUS = 0x81
    HELLO = 0x82
    RECORD_STARTED = 0x83
    RECORD_STOPPED = 0x84
    CLIP_META = 0x85
    UPLOAD_PAUSED = 0x86
    CLIP_COMMITTED = 0x87
    PLAYBACK_STARTED = 0x88
    PLAYBACK_FINISHED = 0x89
    RX_ACK = 0x8A
    MSG_STORED = 0x8B
    INBOX_ITEM = 0x8C
    PLAYLIST = 0x8D
    APP_HELLO_RESULT = 0x8E
    ERROR = 0x8F
    FACTORY_RESET = 0x90
    OTA_PROGRESS = 0x91
    TEST_REPORT = 0x92  # obj bits0..7 测试项、bits8..15 字段号、bit31 最后一帧；a/b 为测量值
    TEST_INPUT = 0x93   # 测试模式下按键：obj 按下位图，a 变化位，b 原始跳变次数
    SHOW_RECORD = 0x94  # 展示版电脑代录：obj 序号，a=1 START / 0 STOP / 2 LIMIT，b=挂坠计时 ms


STATUS = ("成功（OK）", "协议版本不匹配（BAD_VERSION）", "长度无效（BAD_LENGTH）",
          "参数无效（BAD_ARGUMENT）", "尚未配对授权（UNAUTHORIZED）",
          "挂坠正在录音或传输（BUSY）", "收件箱已满，请删除留言（NO_SPACE）",
          "对象不存在（NOT_FOUND）", "续传偏移无效（BAD_OFFSET）",
          "校验失败（CRC_MISMATCH）", "存储或设备读写失败（IO_ERROR）",
          "录音不足 300 毫秒（TOO_SHORT）", "电量过低（LOW_BATTERY）",
          "固件不支持此命令（UNSUPPORTED）", "设备未就绪（NOT_READY）", "等待超时（TIMEOUT）",
          "播放列表已变化，请按最新列表重新操作（STALE_LIST）")


def status_name(code):
    return STATUS[code] if 0 <= code < len(STATUS) else f"未知状态 0x{code:02x}"


class Event(NamedTuple):
    version: int
    kind: Kind
    flags: int
    status: int
    seq: int
    obj: int
    a: int
    b: int


def control(version, op, tx, obj=0, a=0, b=0, c=0):
    if version != 2 or not 1 <= tx <= 65535:
        raise ValueError("无效协议版本或事务编号")
    try:
        return struct.pack("<BBHIIII", version, op, tx, obj, a, b, c)
    except struct.error as exc:
        raise ValueError("命令字段超出无符号整数范围") from exc


def event(data, version):
    if len(data) != 20 or version != 2 or data[0] != version or data[2]:
        raise ValueError("EVENT 长度、版本或保留位错误")
    v, kind, *rest = struct.unpack("<BBBBIIII", data)
    return Event(v, Kind(kind), *rest)


def payload_limit(mtu):
    if mtu < 23:
        raise ValueError("MTU 小于 23")
    return (min(mtu - 3, 244) - 8) // 2 * 2


def audio(obj, offset, pcm, mtu):
    if not 0 < obj <= 0xffffffff or not 0 <= offset <= 0xffffffff or offset % 2:
        raise ValueError("音频编号或偏移无效")
    if not 0 < len(pcm) <= payload_limit(mtu) or len(pcm) % 2:
        raise ValueError("音频包长度无效")
    return struct.pack("<II", obj, offset) + pcm


def parse_audio(data, mtu):
    if len(data) < 8:
        raise ValueError("音频包头不完整")
    obj, offset = struct.unpack_from("<II", data)
    pcm = data[8:]
    audio(obj, offset, pcm, mtu)
    return obj, offset, pcm


def crc32(data):
    return zlib.crc32(data) & 0xffffffff


def wav_header(size):
    return struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", size + 36, b"WAVE", b"fmt ",
                       16, 1, 1, RATE, RATE * 2, 2, 16, b"data", size)


def validate_info(info, version):
    if not isinstance(info, dict) or info.get("protocol") != version:
        reported = info.get("protocol") if isinstance(info, dict) else "未知"
        raise ValueError(f"设备协议为 {reported}，请升级至协议 v2 播放列表固件")
    identity = info.get("device_id")
    if not isinstance(identity, str) or not re.fullmatch("[0-9a-f]{32}", identity):
        raise ValueError("INFO.device_id 必须为 32 位小写十六进制")
    if "audio" in info:
        fmt = info["audio"]
        if not isinstance(fmt, dict) or any(fmt.get(k) != v for k, v in
                (("codec", 1), ("rate", RATE), ("channels", 1), ("bits", 16))):
            raise ValueError("挂坠音频格式与 16 kHz 单声道 PCM16 不匹配")
    if version == 2:
        inbox = info.get("inbox", {})
        if not info.get("rx_audio") or not isinstance(inbox, dict) or not isinstance(inbox.get("capacity_bytes"), int) or inbox["capacity_bytes"] <= 0:
            raise ValueError("INFO 缺少下行能力或有效收件箱容量")
