#!/usr/bin/env python3
"""LuckyLink 电脑端演示程序：在还没有手机 APP 时充当 APP。

功能（对应开发规范 v0.2 第 7～10、12 节里 APP 的职责，协议版本 2）：
  - 扫描并连接 LuckyLink 设备，配对绑定，订阅 EVENT / AUDIO，完成 SESSION_HELLO 握手；
  - 上行：收到 HELLO 按 (device_id, event_id) 去重保存后才确认；收到 CLIP_META 分包下载录音，
    断点续传、重复包检查、丢包回退，收齐校验 CRC32 后 COMMIT_CLIP 并保存 WAV；
  - 下行：--app-hello 向挂坠打招呼；--send / --send-tone 把 WAV 或测试音作为留言下发，
    窗口发送、按 RX_ACK 续传，最后 MSG_COMMIT；--play-mode 设置按键2短按播放开关；
  - 断线后自动重连，重新握手并续传（上下行都续传）。

依赖：Python 3.9+ 和 bleak（ESP-IDF 自带的 Python 环境里已经安装）。
用法见 README，常用：
    python tools/luckylink_app.py              连接并一直运行
    python tools/luckylink_app.py --selftest   只自检协议编解码
    python tools/luckylink_app.py --factory-sleep   恢复出厂并睡眠（装箱），任一键唤醒
"""
import argparse
import asyncio
import json
import struct
import sys
import time
import zlib
from pathlib import Path

DEFAULT_OUTPUT_DIR = Path(__file__).resolve().parent.parent / "received"

SERVICE_UUID = "b7e10000-6c75-4c6b-9a21-4c75636b794c"
CONTROL_UUID = "b7e10001-6c75-4c6b-9a21-4c75636b794c"
EVENT_UUID = "b7e10002-6c75-4c6b-9a21-4c75636b794c"
AUDIO_UUID = "b7e10003-6c75-4c6b-9a21-4c75636b794c"
INFO_UUID = "b7e10004-6c75-4c6b-9a21-4c75636b794c"
RX_AUDIO_UUID = "b7e10005-6c75-4c6b-9a21-4c75636b794c"

# 官方 espressif/ble_ota 0x8018 服务与特征 UUID
OTA_SERVICE_UUID = "00008018-0000-1000-8000-00805f9b34fb"
OTA_RECV_FW_UUID = "00008020-0000-1000-8000-00805f9b34fb"
OTA_BAR_UUID = "00008021-0000-1000-8000-00805f9b34fb"
OTA_COMMAND_UUID = "00008022-0000-1000-8000-00805f9b34fb"
OTA_SECTOR_SIZE = 4096
OTA_CMD_START = 0x0001
OTA_CMD_STOP = 0x0002
OTA_CMD_ACK = 0x0003
OTA_FLAG_STRICT_VER = 0x01

PROTOCOL_VERSION = 2
FRAME_LEN = 20
SAMPLE_RATE = 16000

OP_SESSION_HELLO = 0x01
OP_GET_STATUS = 0x02
OP_ACK_HELLO = 0x03
OP_LIST_CLIP = 0x10
OP_START_UPLOAD = 0x11
OP_AUDIO_ACK = 0x12
OP_COMMIT_CLIP = 0x13
OP_PAUSE_UPLOAD = 0x14
OP_APP_HELLO = 0x21
OP_ACK_HELLO_RESULT = 0x22
OP_PING = 0x30
OP_MSG_BEGIN = 0x40
OP_MSG_COMMIT = 0x41
OP_MSG_ABORT = 0x42
OP_MSG_LIST = 0x43
OP_MSG_DELETE = 0x44
OP_SET_PLAY_MODE = 0x45
OP_MSG_MOVE = 0x46
OP_RGB_TEST = 0x50
OP_TEST_MODE = 0x51
OP_READ_BATTERY = 0x54
OP_SHOW_LIGHT = 0x55       # 展示版本：灯效
OP_SHOW_MODE = 0x56        # 展示版本：循环播放模式
OP_SHOW_VOICES = 0x57      # 展示版本：内置语音开关
SHOW_VOICE_ID_BASE = 0xFFFF0000   # 内置语音在 PLAYBACK_* 事件里的 object_id = 基数 + 序号
OP_OTA_BEGIN = 0x60
OP_OTA_COMMIT = 0x61
OP_OTA_ABORT = 0x62
OP_OTA_CONFIRM = 0x63

EVT_COMMAND_RESULT = 0x80
EVT_STATUS = 0x81
EVT_HELLO = 0x82
EVT_RECORD_STARTED = 0x83
EVT_RECORD_STOPPED = 0x84
EVT_CLIP_META = 0x85
EVT_UPLOAD_PAUSED = 0x86
EVT_CLIP_COMMITTED = 0x87
EVT_PLAYBACK_STARTED = 0x88
EVT_PLAYBACK_FINISHED = 0x89
EVT_RX_ACK = 0x8A
EVT_MSG_STORED = 0x8B
EVT_INBOX_ITEM = 0x8C
EVT_PLAYLIST = 0x8D
EVT_APP_HELLO_RESULT = 0x8E
EVT_ERROR = 0x8F
EVT_FACTORY_RESET = 0x90
EVT_OTA_PROGRESS = 0x91
EVT_SHOW_RECORD = 0x94     # 展示版本：电脑代录开始/结束
SHOW_LIGHTS = {"auto": 0, "off": 1, "solid": 2, "breathe": 3, "blink": 4, "rainbow": 5}

# 扫描响应厂商数据：公司 ID 0xFFFF、格式版本 1、标志（bit0 已绑定）、device_id 前 8 字节
ADV_COMPANY_ID = 0xFFFF
ADV_FLAG_PAIRED = 0x01
MODULE_RX_TRANSFER = 7

STATUS_NAMES = [
    "OK", "BAD_VERSION", "BAD_LENGTH", "BAD_ARGUMENT", "UNAUTHORIZED", "BUSY", "NO_SPACE",
    "NOT_FOUND", "BAD_OFFSET", "CRC_MISMATCH", "IO_ERROR", "TOO_SHORT", "LOW_BATTERY",
    "UNSUPPORTED", "NOT_READY", "TIMEOUT", "STALE_LIST",
]
STATE_NAMES = ["BOOT", "IDLE", "RECORDING", "FINALIZING", "CLIP_PENDING", "UPLOADING", "FAULT", "OTA"]
OTA_PHASE_NAMES = ["IDLE", "READY", "RECEIVING", "VERIFYING", "COMMITTED", "ABORTED", "ERROR", "CONFIRMED"]
BATTERY_NAMES = ["未知", "正常", "低", "严重低"]
STOP_REASONS = ["松开按键", "录满 30 秒", "出错"]
PLAY_END_REASONS = ["播完（已从列表删除）", "短按停止（保留）", "长按录音打断（保留）", "出错（保留）",
                    "被删除"]
MSG_STATES = ["接收中", "排队中", "正在播放"]

CONTROL_TIMEOUT_S = 2.0
CONTROL_RETRIES = 3


def device_variant(info: dict) -> tuple[str, bool]:
    """INFO 里的固件版本标记：(variant, mic)。普通固件没有这两个字段，按 ("std", True) 处理。
    variant == "show" 表示展示版本（支持 SHOW_LIGHT / SHOW_MODE）；mic 为 False 表示展会无麦克风版，
    长按录音键时挂坠只发 SHOW_RECORD 事件，由上位机用电脑麦克风代录。"""
    return str(info.get("variant", "std")), bool(info.get("mic", True))


def status_name(code: int) -> str:
    return STATUS_NAMES[code] if code < len(STATUS_NAMES) else f"状态码{code}"


# ---------------- 协议编解码 ----------------

def encode_control(opcode: int, tx_id: int, object_id: int = 0, arg0: int = 0, arg1: int = 0,
                   arg2: int = 0) -> bytes:
    return struct.pack("<BBHIIII", PROTOCOL_VERSION, opcode, tx_id, object_id, arg0, arg1, arg2)


def decode_event(data: bytes) -> dict:
    if len(data) != FRAME_LEN:
        raise ValueError(f"EVENT 帧长度 {len(data)}，应为 {FRAME_LEN}")
    version, event_type, flags, status, sequence, object_id, arg0, arg1 = struct.unpack(
        "<BBBBIIII", data)
    return {"version": version, "type": event_type, "flags": flags, "status": status,
            "sequence": sequence, "object_id": object_id, "arg0": arg0, "arg1": arg1}


def decode_audio(data: bytes):
    clip_id, offset = struct.unpack_from("<II", data, 0)
    return clip_id, offset, bytes(data[8:])


def crc32(data: bytes, crc: int = 0) -> int:
    """CRC32/ISO-HDLC，与 zlib.crc32 相同。"""
    return zlib.crc32(data, crc) & 0xFFFFFFFF


def crc16_ccitt(data: bytes) -> int:
    """CRC16-CCITT (poly 0x1021, init 0x0000)，与 espressif/ble_ota 官方实现一致。"""
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def encode_ota_cmd(cmd_id: int, fw_length: int = 0) -> bytes:
    """编码 0x8022 特征的 20 字节 START(0x0001) / STOP(0x0002) 命令帧。"""
    body = struct.pack("<HI12x", cmd_id, fw_length)
    return body + struct.pack("<H", crc16_ccitt(body))


def decode_ota_ack(data: bytes) -> tuple[int, int, int, bool]:
    """解码 0x8022 CMD_ACK 或 0x8020 FW_ACK 的 20 字节应答帧，返回 (f0, f1, f2, crc_ok)。"""
    if len(data) != FRAME_LEN:
        raise ValueError(f"OTA ACK 长度 {len(data)}，应为 {FRAME_LEN}")
    f0, f1, f2 = struct.unpack_from("<HHH", data, 0)
    rx_crc, = struct.unpack_from("<H", data, 18)
    return f0, f1, f2, rx_crc == crc16_ccitt(data[:18])


def split_ota_sector_packets(sector_idx: int, sector_data: bytes, mtu: int) -> list[bytes]:
    """将单个扇区（<=4096B）追加 2 字节 CRC16-CCITT 后按 MTU 切分为 0x8020 写入包列表。"""
    max_chunk = max(16, min(max(mtu, 23) - 3, 244) - 3)
    stream = sector_data + struct.pack("<H", crc16_ccitt(sector_data))
    offsets = list(range(0, len(stream), max_chunk))
    packets = []
    for idx, off in enumerate(offsets):
        seq = 0xFF if idx == len(offsets) - 1 else idx
        packets.append(struct.pack("<HB", sector_idx, seq) + stream[off:off + max_chunk])
    return packets


def wav_header(total_bytes: int) -> bytes:
    """44 字节标准 PCM WAV 头：16 kHz、单声道、16 位。"""
    return struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + total_bytes, b"WAVE", b"fmt ", 16, 1,
                       1, SAMPLE_RATE, SAMPLE_RATE * 2, 2, 16, b"data", total_bytes)


def selftest() -> bool:
    """用开发规范第 12 节的报文样例检查编解码。"""
    checks = []
    checks.append(encode_control(OP_SESSION_HELLO, 1, arg0=2) == bytes.fromhex(
        "0201010000000000020000000000000000000000"))
    checks.append(encode_control(OP_ACK_HELLO, 2, object_id=42) == bytes.fromhex(
        "020302002a000000000000000000000000000000"))
    checks.append(encode_control(OP_AUDIO_ACK, 3, object_id=7, arg0=6) == bytes.fromhex(
        "0212030007000000060000000000000000000000"))
    checks.append(encode_control(OP_APP_HELLO, 4, object_id=5) == bytes.fromhex(
        "0221040005000000000000000000000000000000"))
    checks.append(encode_control(OP_MSG_BEGIN, 5, 3, 32000, 0x12345678, 8) == bytes.fromhex(
        "0240050003000000007d00007856341208000000"))
    checks.append(encode_control(OP_ACK_HELLO_RESULT, 8, object_id=5) == bytes.fromhex(
        "0222080005000000000000000000000000000000"))
    result = decode_event(bytes.fromhex("028e000009000000050000000000000078000000"))
    checks.append((result["type"], result["object_id"], result["arg0"], result["arg1"])
                  == (EVT_APP_HELLO_RESULT, 5, 0, 120))
    checks.append(encode_control(OP_MSG_MOVE, 9, 3, 0, 12) == bytes.fromhex(
        "024609000300000000000000" "0c00000000000000"))
    checks.append(encode_control(OP_SET_PLAY_MODE, 6, arg0=1) == bytes.fromhex(
        "0245060000000000010000000000000000000000"))
    checks.append(encode_control(OP_MSG_COMMIT, 7, 3, 32000, 0x12345678) == bytes.fromhex(
        "0241070003000000007d00007856341200000000"))
    rx_ack = decode_event(bytes.fromhex("028a000007000000030000000600000000000000"))
    checks.append((rx_ack["type"], rx_ack["sequence"], rx_ack["object_id"], rx_ack["arg0"])
                  == (EVT_RX_ACK, 7, 3, 6))
    hello = decode_event(bytes.fromhex("02820000010000002a00000040e20100d80e0000"))
    checks.append((hello["type"], hello["sequence"], hello["object_id"], hello["arg0"],
                   hello["arg1"]) == (EVT_HELLO, 1, 42, 123456, 3800))
    clip_id, offset, pcm = decode_audio(bytes.fromhex("07000000000000000000e80318fc"))
    checks.append((clip_id, offset, struct.unpack("<3h", pcm)) == (7, 0, (0, 1000, -1000)))
    checks.append(crc32(b"123456789") == 0xCBF43926)
    checks.append(crc16_ccitt(b"123456789") == 0x31C3)
    checks.append(encode_control(OP_OTA_BEGIN, 12, 100, 655360, 0xCBF43926, OTA_FLAG_STRICT_VER)
                  == bytes.fromhex("02600c006400000000000a002639f4cb01000000"))
    ota_ev = decode_event(bytes.fromhex("029100000a000000640000000000050032025000"))
    checks.append((ota_ev["type"], ota_ev["sequence"], ota_ev["object_id"], ota_ev["arg0"],
                   ota_ev["arg1"] & 0xFF, (ota_ev["arg1"] >> 8) & 0xFF, (ota_ev["arg1"] >> 16) & 0xFFFF)
                  == (EVT_OTA_PROGRESS, 10, 100, 327680, 50, 2, 80))
    start_pkt = encode_ota_cmd(OTA_CMD_START, 655360)
    f0, f1, f2, crc_ok = decode_ota_ack(start_pkt)
    checks.append(len(start_pkt) == 20 and crc_ok and (f0, f1, f2) == (OTA_CMD_START, 0, 10))
    pkts = split_ota_sector_packets(3, bytes(range(256)) * 16, 247)
    checks.append(len(pkts) == 18 and pkts[0][:3] == b"\x03\x00\x00" and pkts[-1][2] == 0xFF)
    header = wav_header(960000)
    checks.append(len(header) == 44 and header[40:44] == struct.pack("<I", 960000))
    checks.append(device_variant({"fw": "0.2.1"}) == ("std", True))
    checks.append(device_variant({"fw": "0.2.1-show", "variant": "show", "mic": False}) == ("show", False))
    checks.append(encode_control(OP_SHOW_LIGHT, 1, 0, 3, 0xFF8800, 2000) == bytes.fromhex(
        "0255010000000000030000000088ff00d0070000"))
    checks.append(encode_control(OP_SHOW_VOICES, 2, arg0=0xFF) == bytes.fromhex(
        "0257020000000000ff0000000000000000000000"))
    return all(checks)


# ---------------- 下行留言的音频准备 ----------------

MAX_MSG_BYTES = 30 * 32000
MIN_MSG_BYTES = 32000 * 300 // 1000


def load_wav_as_pcm(path: Path) -> bytes:
    """读 16 位 PCM WAV，混成单声道、线性插值重采样到 16 kHz，返回 PCM16 小端。"""
    import array
    import wave
    with wave.open(str(path), "rb") as wav:
        if wav.getsampwidth() != 2:
            raise ValueError("只支持 16 位 PCM WAV")
        channels, rate = wav.getnchannels(), wav.getframerate()
        raw = wav.readframes(wav.getnframes())
    samples = array.array("h")
    samples.frombytes(raw)
    if sys.byteorder == "big":
        samples.byteswap()
    mono = [sum(samples[i:i + channels]) // channels for i in range(0, len(samples), channels)]
    if rate != SAMPLE_RATE and mono:
        count = int(len(mono) * SAMPLE_RATE / rate)
        step = rate / SAMPLE_RATE
        out = []
        for i in range(count):
            pos = i * step
            j = int(pos)
            frac = pos - j
            nxt = mono[j + 1] if j + 1 < len(mono) else mono[j]
            out.append(int(mono[j] + (nxt - mono[j]) * frac))
        mono = out
    pcm = array.array("h", (max(-32768, min(32767, s)) for s in mono))
    if sys.byteorder == "big":
        pcm.byteswap()
    return pcm.tobytes()


def make_tone(duration_ms: int, freq: int = 660) -> bytes:
    """测试用的提示音：正弦波，响 400 ms、停 200 ms 循环。"""
    import math
    count = SAMPLE_RATE * duration_ms // 1000
    out = bytearray()
    for i in range(count):
        on = (i * 1000 // SAMPLE_RATE) % 600 < 400
        value = int(8000 * math.sin(2 * math.pi * freq * i / SAMPLE_RATE)) if on else 0
        out += struct.pack("<h", value)
    return bytes(out)


def fit_message(pcm: bytes) -> bytes:
    """限制在 0.3～30 秒、偶数字节。"""
    pcm = pcm[:MAX_MSG_BYTES]
    pcm = pcm[:len(pcm) // 2 * 2]
    if len(pcm) < MIN_MSG_BYTES:
        raise ValueError("留言太短（不足 0.3 秒）")
    return pcm


# ---------------- 本地存储 ----------------

class LocalStore:
    """已处理的 HELLO（去重）和下载中的录音，都按 device_id 分开保存。"""

    def __init__(self, root: Path, device_id: str):
        self.dir = root / device_id
        self.dir.mkdir(parents=True, exist_ok=True)
        self.hello_path = self.dir / "hello.json"
        self.hellos = {}
        if self.hello_path.exists():
            self.hellos = json.loads(self.hello_path.read_text(encoding="utf-8"))

    def save_hello(self, event_id: int, uptime_ms: int, battery_mv: int) -> bool:
        """保存一条问候。已存在返回 False（重复通知），新保存返回 True。"""
        key = str(event_id)
        if key in self.hellos:
            return False
        self.hellos[key] = {"device_uptime_ms": uptime_ms, "battery_mv": battery_mv,
                            "phone_received_at": time.strftime("%Y-%m-%d %H:%M:%S")}
        temp = self.hello_path.with_suffix(".tmp")
        temp.write_text(json.dumps(self.hellos, indent=1), encoding="utf-8")
        temp.replace(self.hello_path)   # 写完整再替换，相当于一次事务
        return True

    # ---- 下行留言发件箱：留言 ID 先持久化再使用，断线重连后用同一 ID 续传 ----

    @property
    def outbox_path(self) -> Path:
        return self.dir / "outbox.json"

    def load_outbox(self) -> list:
        if self.outbox_path.exists():
            return json.loads(self.outbox_path.read_text(encoding="utf-8"))
        return []

    def save_outbox(self, items: list):
        temp = self.outbox_path.with_suffix(".tmp")
        temp.write_text(json.dumps(items, indent=1, ensure_ascii=False), encoding="utf-8")
        temp.replace(self.outbox_path)

    def add_message(self, label: str, pcm: bytes) -> dict:
        items = self.load_outbox()
        # 用秒级时间戳做 ID：每台设备单调递增，也不会和挂坠 tone 调试命令生成的小 ID 冲突
        last = max([item["id"] for item in items] + [0])
        msg_id = max(int(time.time()), last + 1)
        path = self.dir / f"msg_{msg_id}.pcm"
        path.write_bytes(pcm)
        item = {"id": msg_id, "label": label, "size": len(pcm), "crc": crc32(pcm),
                "pcm": path.name, "state": "queued"}
        items.append(item)
        self.save_outbox(items)
        return item

    def update_message(self, msg_id: int, **changes):
        items = self.load_outbox()
        for item in items:
            if item["id"] == msg_id:
                item.update(changes)
        self.save_outbox(items)

    def part_path(self, clip_id: int) -> Path:
        return self.dir / f"clip_{clip_id}.part"

    def meta_path(self, clip_id: int) -> Path:
        return self.dir / f"clip_{clip_id}.meta.json"

    def wav_path(self, clip_id: int) -> Path:
        return self.dir / f"clip_{clip_id}.wav"

    def resume_offset(self, clip_id: int, size: int, crc: int) -> int:
        """临时文件与设备上的片段一致时返回已落盘的连续偏移，否则清空并返回 0。"""
        part, meta = self.part_path(clip_id), self.meta_path(clip_id)
        if part.exists() and meta.exists():
            saved = json.loads(meta.read_text(encoding="utf-8"))
            have = part.stat().st_size
            if saved == {"size": size, "crc": crc} and have <= size and have % 2 == 0:
                return have
        part.write_bytes(b"")
        meta.write_text(json.dumps({"size": size, "crc": crc}), encoding="utf-8")
        return 0


# ---------------- 一次连接内的会话 ----------------

class Session:
    def __init__(self, client, args):
        self.client = client
        self.args = args
        self.tx_id = 0
        self.results = {}           # tx_id -> Future
        self.control_lock = asyncio.Lock()
        self.store = None
        self.device_id = ""
        self.events = asyncio.Queue()
        # 下载状态
        self.clip = None            # {"id", "size", "crc"}
        self.next_offset = 0
        self.acked_offset = 0
        self.file = None
        self.need_ack = asyncio.Event()
        self.packets_since_ack = 0
        self.audio_count = 0
        self.download_started = 0.0
        self.download_error = None
        self.download_task = None
        self.list_clip_at = 0.0     # 下载失败后，到这个时刻重新查询片段
        self.last_sequence = 0
        # 下行留言
        self.rx_msg = 0             # 正在发送的留言
        self.rx_acked = 0           # 设备确认已落盘的连续偏移
        self.rx_ack_event = asyncio.Event()
        self.rx_stored = set()      # 收到 MSG_STORED 的留言
        self.rx_busy = False        # 设备开始录音，要求停止下行发送
        self.downlink_task = None
        self.rx_write_count = 0
        self.list_items = []        # 正在接收的 INBOX_ITEM，收到 PLAYLIST 时打印
        self.list_version = None
        self.pending_moves = []     # --move 指定的调序，拿到列表版本号后执行
        self.rx_stale_acks = 0      # 收到的“连续点没前进”的 RX_ACK 次数
        # BLE OTA 状态
        self.info = {}
        self.ota_cmd_acks = asyncio.Queue()
        self.ota_fw_acks = asyncio.Queue()
        self.ota_task = None
        self.should_exit = False

    # ---- 控制请求：串行发送，按 tx_id 配对 COMMAND_RESULT，超时重发同一报文 ----

    async def request(self, opcode: int, object_id: int = 0, arg0: int = 0, arg1: int = 0,
                      arg2: int = 0) -> dict:
        async with self.control_lock:
            self.tx_id = self.tx_id % 65535 + 1
            tx_id = self.tx_id
            frame = encode_control(opcode, tx_id, object_id, arg0, arg1, arg2)
            for _ in range(CONTROL_RETRIES):
                future = asyncio.get_running_loop().create_future()
                self.results[tx_id] = future
                await self.client.write_gatt_char(CONTROL_UUID, frame, response=True)
                try:
                    return await asyncio.wait_for(future, CONTROL_TIMEOUT_S)
                except asyncio.TimeoutError:
                    print(f"  请求 0x{opcode:02x} 超时，重发")
                finally:
                    self.results.pop(tx_id, None)
            raise TimeoutError(f"请求 0x{opcode:02x} 连续 {CONTROL_RETRIES} 次没有应答")

    # ---- 通知回调（在 asyncio 事件循环里执行） ----

    def on_event(self, _char, data: bytearray):
        try:
            event = decode_event(bytes(data))
        except ValueError as error:
            print(f"  忽略异常的 EVENT：{error}")
            return
        if event["version"] != PROTOCOL_VERSION:
            print(f"  忽略未知协议版本 {event['version']}")
            return
        if self.last_sequence and event["sequence"] != self.last_sequence + 1:
            print(f"  [诊断] 通知序号从 {self.last_sequence} 跳到 {event['sequence']}")
        self.last_sequence = event["sequence"]
        if event["type"] == EVT_COMMAND_RESULT:
            future = self.results.get(event["object_id"])
            if future and not future.done():
                future.set_result(event)
        elif event["type"] == EVT_RX_ACK:
            if event["object_id"] == self.rx_msg:
                if event["arg0"] <= self.rx_acked:
                    self.rx_stale_acks += 1
                self.rx_acked = max(self.rx_acked, event["arg0"])
                self.rx_ack_event.set()
        elif event["type"] == EVT_MSG_STORED:
            self.rx_stored.add(event["object_id"])
            self.rx_ack_event.set()
            self.events.put_nowait(event)
        else:
            if event["type"] == EVT_ERROR and event["arg0"] == MODULE_RX_TRANSFER and \
                    event["status"] == 5:
                self.rx_busy = True
                self.rx_ack_event.set()
            self.events.put_nowait(event)

    def on_audio(self, _char, data: bytearray):
        if self.clip is None or self.file is None or len(data) < 8:
            return
        clip_id, offset, pcm = decode_audio(bytes(data))
        self.audio_count += 1
        if self.args.drop_every and self.audio_count % self.args.drop_every == 0:
            return      # 故障注入：假装这个包丢了
        if clip_id != self.clip["id"] or offset % 2 or len(pcm) % 2 or \
                offset + len(pcm) > self.clip["size"]:
            self.download_error = "收到错误的片段 ID 或越界数据"
        elif offset == self.next_offset:
            self.file.write(pcm)
            self.next_offset += len(pcm)
            self.packets_since_ack += 1
        elif offset < self.next_offset:
            # 重复包：内容必须和已保存的一致，一致就丢弃
            overlap = min(len(pcm), self.next_offset - offset)
            self.file.flush()
            self.file.seek(offset)
            same = self.file.read(overlap) == pcm[:overlap]
            self.file.seek(self.next_offset)
            if not same:
                self.download_error = "重复包的内容与已保存的不一致"
        else:
            # 偏移跳跃：中间丢了包，不前进，确认当前的连续位置
            self.packets_since_ack = self.args.window
        # 每收到半个窗口就确认一次，设备的滑动窗口就不会停下来等
        if self.download_error or self.packets_since_ack >= (self.args.window + 1) // 2 or \
                self.next_offset == self.clip["size"]:
            self.need_ack.set()

    # ---- 握手 ----

    async def start(self):
        info = json.loads(bytes(await self.client.read_gatt_char(INFO_UUID)).decode("utf-8"))
        if info.get("protocol") != PROTOCOL_VERSION:
            raise RuntimeError(f"设备协议版本 {info.get('protocol')}，本程序只支持 {PROTOCOL_VERSION}")
        self.info = info
        self.device_id = info["device_id"]
        self.store = LocalStore(Path(self.args.out), self.device_id)
        ota_info = info.get("ota", {})
        ota_note = ""
        if ota_info:
            ota_note = (f"，运行槽 {ota_info.get('running')}（上限 {ota_info.get('max_bytes', 0) // 1024}KB"
                        f"{'，待确认新固件' if ota_info.get('pending_verify') else ''}）")
        self.variant, self.mic = device_variant(info)
        kind = {"std": "普通版"}.get(self.variant, f"{self.variant} 版")
        if self.variant == "show":
            kind = "展示版（有麦克风）" if self.mic else "展会无麦克风版（录音由电脑代录）"
        print(f"设备信息：固件 {info['fw']}（{kind}），硬件 {info['hw']}，ID 末四位 {self.device_id[-4:]}{ota_note}")

        await self.client.start_notify(EVENT_UUID, self.on_event)
        await self.client.start_notify(AUDIO_UUID, self.on_audio)
        result = await self.request(OP_SESSION_HELLO, arg0=PROTOCOL_VERSION)
        if result["status"] != 0:
            raise RuntimeError(f"握手失败：{status_name(result['status'])}")
        print(f"握手完成，MTU {self.client.mtu_size}。现在可以按挂坠上的按键了。")
        inbox = info.get("inbox", {})
        print(f"设备收件箱容量 {inbox.get('capacity_bytes', 0) / 32000:.0f} 秒，"
              f"最多 {inbox.get('max_msgs', 0)} 条")

        # 若刚完成过 --ota 升级重连，核对新固件并发送 OTA_CONFIRM 完成闭环后退出
        if getattr(self.args, "_ota_await_verify", False):
            res = await self.request(OP_OTA_CONFIRM, arg0=1)
            print(f">>> 新固件重连校验完成：运行槽 {ota_info.get('running')}，版本 {info['fw']}，"
                  f"OTA_CONFIRM -> {status_name(res['status'])}")
            self.args._ota_done = True
            self.should_exit = True
            return

        if self.args.ota_confirm:
            res = await self.request(OP_OTA_CONFIRM, arg0=1)
            print(f"确认当前 OTA 固件有效：{status_name(res['status'])}")
        if self.args.ota_rollback:
            res = await self.request(OP_OTA_CONFIRM, arg0=0)
            print(f"请求回退到上一有效 OTA 槽位：{status_name(res['status'])}")
            if res["status"] == 0:
                self.args._ota_done = True
                self.should_exit = True
                return

        if self.args.factory_sleep:
            # 恢复出厂并睡眠（装箱）：先进测试模式，再 TEST_MODE arg0=2 退出、恢复出厂、深睡，任一键唤醒
            res = await self.request(OP_TEST_MODE, arg0=1)
            if res["status"] == 0:
                res = await self.request(OP_TEST_MODE, arg0=2)
            print(f"恢复出厂并睡眠：{status_name(res['status'])}")
            if res["status"] == 0:
                print("  挂坠清除绑定后进入深睡，按任一键唤醒（响唤醒提示音、开放配对）。"
                      "电脑上的旧配对已失效，下次连接前先用 --unpair 删除。")
            self.args._finished = True
            self.should_exit = True
            return

        if self.args.rainbow:
            on = self.args.rainbow != "off"
            period = 0 if self.args.rainbow in ("on", "off") else int(self.args.rainbow)
            result = await self.request(OP_RGB_TEST, arg0=1 if on else 0, arg1=period)
            print(f"RGB 彩虹测试 {self.args.rainbow}：{status_name(result['status'])}")
        if self.args.battery:
            result = await self.request(OP_READ_BATTERY)
            mv = result["arg1"]
            print(f"电池电压：{mv} mV（{status_name(result['status'])}）" if mv or result["status"] == 0
                  else f"电池电压读取：{status_name(result['status'])}")
        if (self.args.show_light or self.args.show_loop or self.args.show_voices) and self.variant != "show":
            print("提示：设备不是展示版本，忽略 --show-light / --show-loop / --show-voices")
        elif self.args.show_light:
            effect, color, period = self.args.show_light
            result = await self.request(OP_SHOW_LIGHT, arg0=effect, arg1=color, arg2=period)
            print(f"展示灯效 {self.args.show_light_text}：{status_name(result['status'])}")
        if self.args.show_loop and self.variant == "show":
            result = await self.request(OP_SHOW_MODE, arg0=1 if self.args.show_loop == "on" else 0)
            print(f"循环播放模式 {self.args.show_loop}：{status_name(result['status'])}")
        if self.args.show_voices and self.variant == "show":
            arg0 = {"on": 1, "off": 0, "query": 0xFF}[self.args.show_voices]
            result = await self.request(OP_SHOW_VOICES, arg0=arg0)
            v = result["arg1"]
            print(f"内置语音：{'开' if v & 0xFF else '关'}，共 {(v >> 8) & 0xFF} 条、"
                  f"{(v >> 16) / 10:.1f} 秒（{status_name(result['status'])}）")
        if self.args.play_mode:
            result = await self.request(OP_SET_PLAY_MODE, arg0=1 if self.args.play_mode == "on" else 0)
            print(f"设置短按播放 {self.args.play_mode}：{status_name(result['status'])}")
        if self.args.app_hello and not getattr(self.args, "_hello_sent", False):
            result = await self.request(OP_APP_HELLO, object_id=int(time.time()))
            self.args._hello_sent = result["status"] == 0
            print(f"向挂坠打招呼：{status_name(result['status'])}（挂坠黄色呼吸，老人按 HELLO 键确认）")
        if self.args.clear_list:
            result = await self.request(OP_MSG_DELETE, object_id=0)
            print(f"清空挂坠播放列表：{status_name(result['status'])}")
        for msg_id in self.args.delete or []:
            result = await self.request(OP_MSG_DELETE, object_id=msg_id)
            print(f"删除留言 #{msg_id}：{status_name(result['status'])}")
        if not getattr(self.args, "_moves_queued", False):
            self.args._moves_queued = True
            self.pending_moves = [tuple(m) for m in (self.args.move or [])]
        await self.request(OP_MSG_LIST)

        # 命令行指定的留言只在第一次连接时加入发件箱，之后断线重连从发件箱续传
        if not getattr(self.args, "_queued", False):
            self.args._queued = True
            for path in self.args.send or []:
                item = self.store.add_message(Path(path).name, fit_message(load_wav_as_pcm(Path(path))))
                print(f"留言 #{item['id']} 已加入发件箱：{path}，{item['size'] / 32000:.1f} 秒")
            if self.args.send_list:
                manifest_path = Path(self.args.send_list)
                manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
                for entry in manifest["messages"]:
                    wav_path = manifest_path.parent / entry["file"]
                    label = entry.get("label", entry["file"])
                    item = self.store.add_message(label, fit_message(load_wav_as_pcm(wav_path)))
                    print(f"留言 #{item['id']} 已加入发件箱：{label}，{item['size'] / 32000:.1f} 秒")
            for ms in self.args.send_tone or []:
                item = self.store.add_message(f"tone {ms}ms", fit_message(make_tone(ms)))
                print(f"留言 #{item['id']} 已加入发件箱：测试音 {ms} ms")
        self.downlink_task = asyncio.create_task(self.send_outbox())
        if self.args.ota and not getattr(self.args, "_ota_await_verify", False):
            self.ota_task = asyncio.create_task(self.perform_ota(Path(self.args.ota)))

    # ---- 事件处理 ----

    async def handle_event(self, event: dict):
        kind, obj, arg0, arg1 = event["type"], event["object_id"], event["arg0"], event["arg1"]
        if kind == EVT_STATUS:
            self.print_status(obj, arg0, arg1)
        elif kind == EVT_HELLO:
            # 先在本地保存成功，再确认；重复通知不重复提示
            is_new = self.store.save_hello(obj, arg0, arg1)
            if is_new:
                print(f"\n>>> 向你打个招呼！（问候 #{obj}，设备电量 {arg1} mV）\n")
            result = await self.request(OP_ACK_HELLO, object_id=obj)
            if result["status"] != 0:
                print(f"  确认问候 #{obj} 失败：{status_name(result['status'])}")
        elif kind == EVT_SHOW_RECORD:
            # 展示版本：挂坠不采集，由上位机用电脑麦克风代录（这里只打印，录音由 TestBle_W 实现）
            if arg0 == 1:
                print(f"[代录 #{obj}] 挂坠按下录音键：开始用电脑麦克风录音……")
            else:
                print(f"[代录 #{obj}] 结束：{arg1 / 1000:.1f} 秒{'（满 30 秒）' if arg0 == 2 else ''}")
        elif kind == EVT_RECORD_STARTED:
            print(f"设备开始录音（片段 #{obj}）……")
        elif kind == EVT_RECORD_STOPPED:
            reason = STOP_REASONS[arg1] if arg1 < len(STOP_REASONS) else str(arg1)
            print(f"设备录音结束：{arg0 / 1000:.1f} 秒，原因：{reason}")
        elif kind == EVT_CLIP_META:
            # 下载放到后台任务里，期间仍然可以处理问候等其他事件
            if self.download_task is None or self.download_task.done():
                self.download_task = asyncio.create_task(self.download(obj, arg0, arg1))
        elif kind == EVT_UPLOAD_PAUSED:
            print(f"设备暂停上传，已确认到 {arg0} 字节")
        elif kind == EVT_CLIP_COMMITTED:
            pass    # 在 download() 里按 COMMIT 的应答处理
        elif kind == EVT_MSG_STORED:
            print(f"挂坠已保存留言 #{obj}（{arg0 / 32000:.1f} 秒）")
        elif kind == EVT_INBOX_ITEM:
            self.list_items.append((obj, arg0, arg1 & 0xFF, (arg1 >> 8) & 0xFF))
        elif kind == EVT_APP_HELLO_RESULT:
            minutes = arg1 / 60
            if arg0 == 0:
                print(f"\n>>> 老人确认收到了你的问候 #{obj}（等了 {minutes:.1f} 分钟）\n")
            else:
                print(f"\n>>> 你的问候 #{obj} 12 小时内没有被确认，挂坠已自动取消\n")
            result = await self.request(OP_ACK_HELLO_RESULT, object_id=obj)
            if result["status"] != 0:
                print(f"  确认问候结果 #{obj} 失败：{status_name(result['status'])}")
        elif kind == EVT_PLAYLIST:
            # 列表结束标记：前面的 INBOX_ITEM 就是挂坠当前的完整列表（以挂坠为准）
            self.list_version = obj
            print(f"[播放列表 v{obj}] 短按播放{'开' if arg0 else '关'}，共 {arg1} 条")
            for msg_id, size, state, position in self.list_items:
                name = MSG_STATES[state] if state < len(MSG_STATES) else str(state)
                where = "  -" if position == 0xFF else f"{position + 1:3d}"
                print(f"  {where}. 留言 #{msg_id}：{size / 32000:.1f} 秒，{name}")
            self.list_items = []
            if self.pending_moves:
                msg_id, position = self.pending_moves.pop(0)
                result = await self.request(OP_MSG_MOVE, object_id=msg_id, arg0=position - 1, arg1=obj)
                print(f"把留言 #{msg_id} 移到第 {position} 位：{status_name(result['status'])}")
                if result["status"] == 16:
                    self.pending_moves.insert(0, (msg_id, position))   # 挂坠会推送新列表，再试一次
        elif kind == EVT_PLAYBACK_STARTED and obj >= SHOW_VOICE_ID_BASE:
            print(f">>> 挂坠开始播放内置语音 {obj - SHOW_VOICE_ID_BASE + 1}（{arg0 / 1000:.1f} 秒）")
        elif kind == EVT_PLAYBACK_FINISHED and obj >= SHOW_VOICE_ID_BASE:
            reason = PLAY_END_REASONS[arg1] if arg1 < len(PLAY_END_REASONS) else str(arg1)
            print(f"内置语音 {obj - SHOW_VOICE_ID_BASE + 1} 播放结束：{reason}")
        elif kind == EVT_PLAYBACK_STARTED:
            print(f">>> 挂坠开始播放留言 #{obj}（{arg0 / 1000:.1f} 秒），列表共 {arg1} 条")
        elif kind == EVT_PLAYBACK_FINISHED:
            reason = PLAY_END_REASONS[arg1] if arg1 < len(PLAY_END_REASONS) else str(arg1)
            print(f"挂坠留言 #{obj} 播放结束：{reason}，播放了 {arg0 / 1000:.1f} 秒")
            if arg1 == 0:
                self.store.update_message(obj, state="played")
        elif kind == EVT_ERROR:
            print(f"设备提示：{status_name(event['status'])}（模块 {arg0}，对象 {obj}）")
        elif kind == EVT_FACTORY_RESET:
            print("\n>>> 挂坠已恢复出厂：绑定和全部数据已清除，挂坠即将断开并睡眠。"
                  "\n    请在电脑蓝牙设置里删除这台设备，按挂坠按键唤醒后重新配对。\n")
        elif kind == EVT_OTA_PROGRESS:
            pct = arg1 & 0xFF
            phase = (arg1 >> 8) & 0xFF
            next_sec = (arg1 >> 16) & 0xFFFF
            phase_name = OTA_PHASE_NAMES[phase] if phase < len(OTA_PHASE_NAMES) else str(phase)
            print(f"\n[OTA 事件 #{obj}] 阶段={phase_name} 进度={pct}% 已写={arg0}B 下一扇区={next_sec}"
                  f" 状态={status_name(event['status'])}")
        else:
            print(f"  未知事件 0x{kind:02x}")

    def print_status(self, clip_id: int, battery_mv: int, bits: int):
        state = bits & 0xFF
        percent = (bits >> 8) & 0xFF
        level = (bits >> 16) & 0x3
        state_text = STATE_NAMES[state] if state < len(STATE_NAMES) else str(state)
        battery = "未知" if battery_mv == 0 else f"{battery_mv / 1000:.2f} V"
        percent_text = "未标定" if percent == 255 else f"{percent}%"
        print(f"[状态] {state_text}，电池 {battery}（{BATTERY_NAMES[level]}，电量 {percent_text}），"
              f"待传片段：{'#' + str(clip_id) if bits & (1 << 18) else '无'}，"
              f"未确认问候：{'有' if bits & (1 << 19) else '无'}，"
              f"播放列表 {(bits >> 24) & 0xFF} 条，短按播放{'开' if bits & (1 << 21) else '关'}"
              f"{'，正在播放' if bits & (1 << 22) else ''}{'，正在接收留言' if bits & (1 << 20) else ''}"
              f"{'，家人问候待确认' if bits & (1 << 23) else ''}")

    # ---- 录音下载 ----

    async def download(self, clip_id: int, size: int, crc: int):
        wav = self.store.wav_path(clip_id)
        if wav.exists():
            # 之前已经收齐并校验过，只是设备没收到回执：重复 COMMIT 即可
            result = await self.request(OP_COMMIT_CLIP, object_id=clip_id, arg0=size, arg1=crc)
            print(f"片段 #{clip_id} 之前已保存，重新确认：{status_name(result['status'])}")
            return

        offset = self.store.resume_offset(clip_id, size, crc)
        self.clip = {"id": clip_id, "size": size, "crc": crc}
        self.next_offset = self.acked_offset = offset
        self.packets_since_ack = 0
        self.download_error = None
        self.need_ack.clear()
        self.file = open(self.store.part_path(clip_id), "r+b")
        self.file.seek(offset)
        self.download_started = time.monotonic()
        print(f"下载片段 #{clip_id}：{size} 字节（{size / 32000:.1f} 秒），从 {offset} 字节开始")
        try:
            result = await self.request(OP_START_UPLOAD, object_id=clip_id, arg0=offset,
                                        arg1=self.args.window)
            if result["status"] != 0:
                print(f"  设备拒绝上传：{status_name(result['status'])}")
                return
            stalled = 0
            while self.next_offset < size:
                try:
                    await asyncio.wait_for(self.need_ack.wait(), 0.5)
                except asyncio.TimeoutError:
                    pass
                self.need_ack.clear()
                if self.download_error:
                    raise RuntimeError(self.download_error)
                if self.next_offset > self.acked_offset:
                    await self.send_ack()
                    stalled = 0
                else:
                    stalled += 1
                    if stalled > 30:     # 15 秒没有任何新数据
                        raise RuntimeError("下载长时间没有进展")
            if self.next_offset > self.acked_offset:
                await self.send_ack()
            await self.finish_download()
        except RuntimeError as error:
            print(f"\n  下载中止：{error}。稍后重新查询片段并续传")
            await self.request(OP_PAUSE_UPLOAD, object_id=clip_id)
            self.list_clip_at = time.monotonic() + 2.0
        except Exception as error:     # 断线等：留给主循环处理，这里只负责收尾
            print(f"\n  下载中断：{error or type(error).__name__}")
        finally:
            if self.file:
                self.file.close()
            self.file = None
            self.clip = None

    async def send_ack(self):
        self.file.flush()       # 先落盘，再确认“这些字节已持久化”
        offset = self.next_offset
        self.packets_since_ack = 0
        result = await self.request(OP_AUDIO_ACK, object_id=self.clip["id"], arg0=offset)
        if result["status"] != 0:
            raise RuntimeError(f"AUDIO_ACK 被拒绝：{status_name(result['status'])}")
        self.acked_offset = offset
        size = self.clip["size"]
        print(f"\r  已接收 {offset}/{size} 字节（{offset * 100 // size}%）", end="", flush=True)

    async def finish_download(self):
        clip_id, size, crc = self.clip["id"], self.clip["size"], self.clip["crc"]
        self.file.flush()
        self.file.close()
        self.file = None
        part = self.store.part_path(clip_id)
        pcm = part.read_bytes()
        elapsed = time.monotonic() - self.download_started
        print(f"\n  收齐，用时 {elapsed:.1f} 秒")
        if len(pcm) != size or crc32(pcm) != crc:
            # 校验失败：清空损坏的临时文件，下次从 0 重传；设备上的原件保留
            part.unlink()
            raise RuntimeError("CRC 校验失败")
        wav = self.store.wav_path(clip_id)
        temp = wav.with_suffix(".wav.tmp")
        temp.write_bytes(wav_header(size) + pcm)
        temp.replace(wav)       # WAV 写完整之后才通知设备可以回收
        result = await self.request(OP_COMMIT_CLIP, object_id=clip_id, arg0=size, arg1=crc)
        if result["status"] != 0:
            print(f"  设备没有接受 COMMIT：{status_name(result['status'])}")
            return
        part.unlink(missing_ok=True)
        self.store.meta_path(clip_id).unlink(missing_ok=True)
        print(f">>> 收到一段语音：{size / 32000:.1f} 秒，已保存为 {wav}")
        if self.args.play and sys.platform == "win32":
            import winsound
            winsound.PlaySound(str(wav), winsound.SND_FILENAME | winsound.SND_ASYNC)

    # ---- 下行留言发送（规范 10.2） ----

    def rx_ack_seen_no_progress(self) -> bool:
        """自上次检查以来，挂坠是否回过连续点没前进的 RX_ACK（说明有丢包或重复包）。"""
        seen = self.rx_stale_acks > 0
        self.rx_stale_acks = 0
        return seen

    def upload_in_progress(self) -> bool:
        return self.download_task is not None and not self.download_task.done()

    async def send_outbox(self):
        try:
            for item in self.store.load_outbox():
                if item["state"] in ("stored", "played", "failed"):
                    continue
                while True:
                    while self.upload_in_progress():    # 上行优先
                        await asyncio.sleep(0.5)
                    outcome = await self.send_message(item)
                    if outcome != "busy":
                        break
                    print("  挂坠忙（有录音待上传或正在录音），稍后重试")
                    await asyncio.sleep(3.0)
        except Exception as error:     # 断线等：留给主循环处理
            print(f"\n  留言发送中断：{error or type(error).__name__}")

    async def send_message(self, item: dict) -> str:
        msg_id, size, crc = item["id"], item["size"], item["crc"]
        pcm = (self.store.dir / item["pcm"]).read_bytes()
        self.rx_msg, self.rx_acked, self.rx_busy = msg_id, 0, False
        self.rx_stale_acks = 0
        self.rx_ack_event.clear()
        self.rx_stored.discard(msg_id)
        result = await self.request(OP_MSG_BEGIN, object_id=msg_id, arg0=size, arg1=crc,
                                    arg2=self.args.window)
        status = result["status"]
        if status == 5:
            return "busy"
        if status != 0:
            print(f"留言 #{msg_id} 被挂坠拒绝：{status_name(status)}")
            self.store.update_message(msg_id, state="failed")
            return "failed"
        # 等第一个 RX_ACK（挂坠在擦除 Flash），或已保存过的 MSG_STORED
        try:
            await asyncio.wait_for(self.rx_ack_event.wait(), 10.0)
        except asyncio.TimeoutError:
            print(f"留言 #{msg_id}：挂坠 10 秒没有给出续传点，稍后重试")
            return "busy"
        if msg_id in self.rx_stored:
            self.store.update_message(msg_id, state="stored")
            return "stored"

        mtu = self.client.mtu_size or 23
        chunk = (min(mtu - 3, 244) - 8) // 2 * 2
        acked = self.rx_acked
        pos = acked
        stalls = 0
        started = time.monotonic()
        print(f"发送留言 #{msg_id}（{item['label']}）：{size} 字节，从 {acked} 开始，每包 {chunk} 字节")
        self.store.update_message(msg_id, state="sending")
        # 滑动窗口：已发送未确认的数据最多 window 个包；确认一到就继续发，不停下来等。
        # 挂坠每收到半个窗口回一次 RX_ACK；有丢包时它回的连续点不前进，这时从那里重发
        window_bytes = self.args.window * chunk
        last_progress = time.monotonic()
        last_print = 0.0
        stalls = 0
        while acked < size:
            limit = min(size, acked + window_bytes)
            while pos < limit:
                n = min(chunk, limit - pos)
                self.rx_write_count += 1
                if not (self.args.drop_every and self.rx_write_count % self.args.drop_every == 0):
                    packet = struct.pack("<II", msg_id, pos) + pcm[pos:pos + n]
                    await self.client.write_gatt_char(RX_AUDIO_UUID, packet, response=False)
                pos += n
            try:
                await asyncio.wait_for(self.rx_ack_event.wait(), 0.5)
            except asyncio.TimeoutError:
                pass
            self.rx_ack_event.clear()
            if self.rx_busy:
                print(f"\n留言 #{msg_id}：挂坠开始录音，暂停发送")
                return "busy"
            now = time.monotonic()
            if self.rx_acked > acked:
                acked = self.rx_acked
                last_progress = now
                stalls = 0
                if pos < acked:
                    pos = acked
            elif pos > acked and self.rx_ack_seen_no_progress():
                pos = acked     # 挂坠报告的连续点没前进：中间丢了包，从这里重发
            if now - last_progress > 2.0:
                stalls += 1
                if stalls >= 5:
                    print(f"\n留言 #{msg_id}：连续 5 次没有进展，暂停，下次连接续传")
                    return "paused"
                pos = acked     # 2 秒没有进展：从最后确认处重发
                last_progress = now
            if now - last_print > 0.5 or acked == size:
                last_print = now
                print(f"\r  已发送 {acked}/{size} 字节（{acked * 100 // size}%）", end="", flush=True)

        elapsed = time.monotonic() - started
        result = await self.request(OP_MSG_COMMIT, object_id=msg_id, arg0=size, arg1=crc)
        status = result["status"]
        if status == 0:
            print(f"\n>>> 留言 #{msg_id} 已传到挂坠（{elapsed:.1f} 秒），挂坠短按按键2即可播放")
            self.store.update_message(msg_id, state="stored")
            return "stored"
        print(f"\n留言 #{msg_id} 提交失败：{status_name(status)}，将从头重发")
        return "busy" if status == 9 else "failed"

    # ---- BLE OTA 固件升级（CONTROL 管控 + 0x8018 扇区数据流） ----

    def on_ota_cmd_ack(self, _char, data: bytearray):
        try:
            ack_type, cmd_id, status, crc_ok = decode_ota_ack(bytes(data))
            if crc_ok and ack_type == OTA_CMD_ACK:
                self.ota_cmd_acks.put_nowait((cmd_id, status))
        except ValueError:
            pass

    def on_ota_fw_ack(self, _char, data: bytearray):
        try:
            sec, status, exp_sec, crc_ok = decode_ota_ack(bytes(data))
            if crc_ok:
                self.ota_fw_acks.put_nowait((sec, status, exp_sec))
        except ValueError:
            pass

    async def wait_ota_cmd_ack(self, expect_cmd: int, timeout: float = 5.0) -> int:
        deadline = time.monotonic() + timeout
        while True:
            rem = max(0.1, deadline - time.monotonic())
            cmd_id, status = await asyncio.wait_for(self.ota_cmd_acks.get(), rem)
            if cmd_id == expect_cmd:
                return status

    async def perform_ota(self, bin_path: Path):
        try:
            fw = bin_path.read_bytes()
            if len(fw) < 320 or fw[0] != 0xE9:
                print(f"OTA 取消：{bin_path} 不是有效的 ESP-IDF 固件镜像（首字节 0x{fw[0]:02x} != 0xE9）")
                self.args._ota_done = True
                self.should_exit = True
                return
            ota_meta = self.info.get("ota", {})
            max_bytes = ota_meta.get("max_bytes", 1048576)
            if len(fw) > max_bytes:
                print(f"OTA 取消：固件大小 {len(fw)} B 超过目标 OTA 槽容量 {max_bytes} B")
                self.args._ota_done = True
                self.should_exit = True
                return

            # 上行优先：先等挂坠把老人尚未上传的录音传完再进入升级
            while self.upload_in_progress():
                await asyncio.sleep(0.5)

            fw_size = len(fw)
            fw_crc = crc32(fw)
            ota_id = int(time.time()) & 0xFFFFFFFF
            flags = OTA_FLAG_STRICT_VER if self.args.ota_strict_ver else 0
            total_sectors = (fw_size + OTA_SECTOR_SIZE - 1) // OTA_SECTOR_SIZE

            await self.client.start_notify(OTA_COMMAND_UUID, self.on_ota_cmd_ack)
            await self.client.start_notify(OTA_RECV_FW_UUID, self.on_ota_fw_ack)

            print(f"\n=== 开始 BLE OTA 升级：{bin_path.name}（{fw_size} 字节，{total_sectors} 扇区，"
                  f"CRC32=0x{fw_crc:08x}）===")
            res = await self.request(OP_OTA_BEGIN, object_id=ota_id, arg0=fw_size, arg1=fw_crc, arg2=flags)
            if res["status"] != 0:
                print(f"OTA_BEGIN 被拒绝：{status_name(res['status'])}")
                if res["status"] != 5:  # 非 BUSY 错误不再盲目重试
                    self.args._ota_done = True
                    self.should_exit = True
                return

            while not self.ota_cmd_acks.empty():
                self.ota_cmd_acks.get_nowait()
            while not self.ota_fw_acks.empty():
                self.ota_fw_acks.get_nowait()

            await self.client.write_gatt_char(OTA_COMMAND_UUID, encode_ota_cmd(OTA_CMD_START, fw_size),
                                              response=True)
            ack_st = await self.wait_ota_cmd_ack(OTA_CMD_START)
            if ack_st != 0:
                raise RuntimeError(f"0x8022 START_CMD 被拒绝 (status={ack_st})")

            mtu = self.client.mtu_size or 23
            t0 = time.monotonic()
            sec = 0
            retries = 0
            while sec < total_sectors:
                start = sec * OTA_SECTOR_SIZE
                sector_bytes = fw[start:min(fw_size, start + OTA_SECTOR_SIZE)]
                for pkt in split_ota_sector_packets(sec, sector_bytes, mtu):
                    await self.client.write_gatt_char(OTA_RECV_FW_UUID, pkt, response=False)

                try:
                    acked_sec, fw_st, exp_sec = await asyncio.wait_for(self.ota_fw_acks.get(), 5.0)
                except asyncio.TimeoutError:
                    retries += 1
                    if retries > 5:
                        raise RuntimeError(f"扇区 {sec} 连续 5 次等待 FW_ACK 超时")
                    print(f"\n  扇区 {sec} 超时未收到 ACK，第 {retries} 次重传……")
                    continue

                if fw_st == 0 and acked_sec == sec:
                    sec += 1
                    retries = 0
                    done_b = min(fw_size, sec * OTA_SECTOR_SIZE)
                    dt = max(0.001, time.monotonic() - t0)
                    rate = done_b / 1024.0 / dt
                    print(f"\r  [0x8020] 扇区 {sec}/{total_sectors} ({done_b * 100 // fw_size}%)"
                          f" {rate:.1f} KB/s", end="", flush=True)
                else:
                    retries += 1
                    if retries > 5:
                        raise RuntimeError(f"扇区 {sec} 校验连续失败 (status={fw_st}, expected={exp_sec})")
                    if fw_st == 2 and exp_sec <= total_sectors:
                        sec = exp_sec
                    print(f"\n  扇区 NACK (status={fw_st})，回退到扇区 {sec} 重传……")

            await self.client.write_gatt_char(OTA_COMMAND_UUID, encode_ota_cmd(OTA_CMD_STOP, 0),
                                              response=True)
            stop_st = await self.wait_ota_cmd_ack(OTA_CMD_STOP)
            if stop_st != 0:
                raise RuntimeError(f"0x8022 STOP_CMD 失败 (status={stop_st})")

            commit = await self.request(OP_OTA_COMMIT, object_id=ota_id, arg0=fw_size,
                                        arg1=fw_crc, arg2=800)
            if commit["status"] != 0:
                raise RuntimeError(f"OTA_COMMIT 校验未通过：{status_name(commit['status'])}")

            elapsed = time.monotonic() - t0
            print(f"\n>>> OTA 镜像提交成功（耗时 {elapsed:.1f}s，均速 {fw_size / 1024 / elapsed:.1f} KB/s），"
                  "等待挂坠重启并自动重连确认新固件……")
            self.args._ota_await_verify = True
        except Exception as error:
            print(f"\nOTA 升级异常中止：{error or type(error).__name__}")
            try:
                if self.client.is_connected:
                    await self.request(OP_OTA_ABORT, object_id=0)
            except Exception:
                pass

    # ---- 主循环 ----

    async def run(self, stop_at: float):
        await self.start()
        next_status = time.monotonic() + self.args.status_interval
        try:
            while self.client.is_connected and not self.should_exit and \
                    (not stop_at or time.monotonic() < stop_at):
                try:
                    event = await asyncio.wait_for(self.events.get(), 0.5)
                    await self.handle_event(event)
                except asyncio.TimeoutError:
                    pass
                now = time.monotonic()
                if self.list_clip_at and now >= self.list_clip_at:
                    self.list_clip_at = 0.0
                    await self.request(OP_LIST_CLIP)
                if self.args.status_interval and now >= next_status:
                    next_status = now + self.args.status_interval
                    if self.ota_task is None or self.ota_task.done():
                        await self.request(OP_GET_STATUS)
        finally:
            for task in (self.download_task, self.downlink_task, self.ota_task):
                if task and not task.done():
                    task.cancel()


async def find_device(args):
    from bleak import BleakScanner

    def match(device, adv):
        name = device.name or adv.local_name or ""
        if args.name:
            found = name == args.name
        else:
            found = SERVICE_UUID in [u.lower() for u in adv.service_uuids] or \
                name.startswith("LuckyLink-")
        data = adv.manufacturer_data.get(ADV_COMPANY_ID)
        if found and data and len(data) >= 2:
            paired = "已绑定" if data[1] & ADV_FLAG_PAIRED else "未绑定（配对广播中）"
            print(f"发现 {name}：{paired}，device_id 前缀 {bytes(data[2:10]).hex()}")
        return found

    return await BleakScanner.find_device_by_filter(match, timeout=args.scan_timeout)


async def main_async(args) -> int:
    try:
        from bleak import BleakClient
    except ModuleNotFoundError:
        print("缺少 bleak 库。请用 ESP-IDF 自带的 Python 运行本脚本，"
              "或者先执行: python -m pip install bleak")
        return 2
    from bleak.exc import BleakError

    stop_at = time.monotonic() + args.duration if args.duration else 0.0
    while (not stop_at or time.monotonic() < stop_at) and not getattr(args, "_ota_done", False) \
            and not getattr(args, "_finished", False):
        print("正在扫描 LuckyLink 设备……")
        device = await find_device(args)
        if device is None:
            print("  没有找到设备。首次配对时，按一下挂坠任一按键唤醒（RGB 灯蓝色闪烁）后再连接。")
            continue
        print(f"找到 {device.name or '(无名称)'}，正在连接……")
        try:
            async with BleakClient(device, timeout=20.0) as client:
                if args.unpair:
                    await client.unpair()
                    print("已删除电脑上保存的配对信息。")
                    return 0
                if not args.no_pair:
                    # 首次绑定需要先唤醒设备，进入 120 秒配对窗口。
                    await client.pair()
                await Session(client, args).run(stop_at)
        except (BleakError, TimeoutError, RuntimeError, OSError, asyncio.TimeoutError) as error:
            print(f"连接中断：{error or type(error).__name__}")
            print("  如果是第一次连接：按一下挂坠任一按键唤醒，RGB 灯蓝色闪烁后 120 秒内连接。")
            print("  如果设备恢复过出厂设置：用 --unpair 删除电脑上的旧配对后再连。")
        await asyncio.sleep(2.0)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="LuckyLink 电脑端演示程序（充当手机 APP）")
    parser.add_argument("--name", help="只连接指定名称的设备，如 LuckyLink-AB12")
    parser.add_argument("--out", default=DEFAULT_OUTPUT_DIR,
                        help="保存问候、录音和本地发件箱的目录（默认工程根目录下的 received）")
    parser.add_argument("--window", type=int, default=8, choices=range(1, 9),
                        help="上传窗口包数 1..8")
    parser.add_argument("--status-interval", type=float, default=10.0,
                        help="每隔多少秒查询一次设备状态，0 表示不查询")
    parser.add_argument("--scan-timeout", type=float, default=15.0)
    parser.add_argument("--duration", type=float, default=0.0, help="运行多少秒后退出，0 表示一直运行")
    parser.add_argument("--play", action="store_true", help="收到语音后自动播放（仅 Windows）")
    parser.add_argument("--no-pair", action="store_true", help="不主动发起配对")
    parser.add_argument("--unpair", action="store_true", help="删除电脑上保存的配对信息后退出")
    parser.add_argument("--drop-every", type=int, default=0,
                        help="故障注入：每 N 个音频包丢弃 1 个，用来测试重传")
    parser.add_argument("--selftest", action="store_true", help="只自检协议编解码")
    parser.add_argument("--app-hello", action="store_true", help="连接后向挂坠打招呼（黄色呼吸）")
    parser.add_argument("--send", action="append", metavar="WAV",
                        help="把 16 位 PCM WAV 作为留言下发到挂坠，可重复")
    parser.add_argument("--send-list", metavar="JSON",
                        help="按清单发送多条留言，例如 send/messages.json")
    parser.add_argument("--send-tone", action="append", type=int, metavar="MS",
                        help="下发一段 MS 毫秒的测试音留言，可重复")
    parser.add_argument("--rainbow", metavar="on|off|毫秒",
                        help="RGB 灯彩虹色循环测试：on 开（一圈 3 秒）、off 关，或给一圈的毫秒数 500..60000")
    parser.add_argument("--battery", action="store_true", help="连接后即时读一次电池电压（READ_BATTERY）")
    parser.add_argument("--factory-sleep", action="store_true",
                        help="恢复出厂并睡眠（装箱用，任一键唤醒）后退出：TEST_MODE 进入，再 arg0=2 退出")
    parser.add_argument("--show-light", metavar="效果[:RRGGBB[:毫秒]]",
                        help="展示版本灯效：auto/off/solid/breathe/blink/rainbow，如 breathe:FF8800:2000")
    parser.add_argument("--show-loop", choices=["on", "off"], help="展示版本循环播放模式")
    parser.add_argument("--show-voices", choices=["on", "off", "query"],
                        help="展示版本内置语音：没有留言时短按轮流播放固件里的语音")
    parser.add_argument("--play-mode", choices=["on", "off"],
                        help="设置挂坠按键2短按播放开关")
    parser.add_argument("--clear-list", action="store_true",
                        help="连接后清空挂坠的播放列表（删除全部留言）")
    parser.add_argument("--delete", action="append", type=int, metavar="ID",
                        help="连接后删除挂坠列表里的某条留言，可重复")
    parser.add_argument("--move", action="append", type=int, nargs=2, metavar=("ID", "POS"),
                        help="把留言 ID 移到播放列表第 POS 位（从 1 开始），可重复")
    parser.add_argument("--ota", metavar="BIN",
                        help="通过 BLE OTA 升级挂坠固件（如 build/luckylink.bin），重启后自动重连确认")
    parser.add_argument("--ota-strict-ver", action="store_true",
                        help="配合 --ota：拒绝刷入与当前运行版本号相同的固件")
    parser.add_argument("--ota-confirm", action="store_true",
                        help="显式确认当前新 OTA 固件有效（取消回滚）")
    parser.add_argument("--ota-rollback", action="store_true",
                        help="请求挂坠立即回滚到上一有效 OTA 槽位并重启")
    args = parser.parse_args()
    args.show_light_text = args.show_light
    if args.show_light:
        parts = args.show_light.split(":")
        try:
            effect = SHOW_LIGHTS[parts[0]]
            color = int(parts[1], 16) if len(parts) > 1 else 0xFFFFFF
            period = int(parts[2]) if len(parts) > 2 else 0
        except (KeyError, ValueError):
            parser.error("--show-light 格式：auto/off/solid/breathe/blink/rainbow[:RRGGBB[:毫秒]]")
        if len(parts) > 3 or color > 0xFFFFFF or (period and not 200 <= period <= 60000):
            parser.error("--show-light 颜色 000000..FFFFFF，周期 200..60000 毫秒")
        args.show_light = (effect, color, period)
    if args.rainbow and args.rainbow not in ("on", "off") and not (
            args.rainbow.isdigit() and 500 <= int(args.rainbow) <= 60000):
        parser.error("--rainbow 只能是 on、off 或 500..60000 的毫秒数")

    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="replace")

    if args.selftest:
        ok = selftest()
        print("协议自检：" + ("通过" if ok else "失败"))
        return 0 if ok else 1
    try:
        return asyncio.run(main_async(args))
    except KeyboardInterrupt:
        print("\n已退出")
        return 0


if __name__ == "__main__":
    sys.exit(main())
