import asyncio
import struct
import time
from pathlib import Path

import pytest
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication

from app import ble
from app.protocol import (
    BUILTIN_VOICE_BASE, MAX_MSG_ID, SHOW_QUERY, SHOW_RECORD_LIMIT, SHOW_RECORD_START,
    SHOW_RECORD_STOP, Kind, Op, builtin_voice_index, control, decode_show_light,
    decode_show_record, decode_show_voices, event, parse_device_profile,
)
from app.session import Session
from app.storage import COMPLETE, DELETED, FAILED, SENT, Store
from app.ui import Window
from app.worker import Worker
from test_session import Board, KEY, PCM


def test_parse_device_profile_pure_function():
    # 1) 缺字段（普通固件，即便 fw 带 -show 后缀也不能靠 fw 判断）
    p_missing = parse_device_profile({"protocol": 2, "fw": "0.2.1-show"})
    assert (p_missing.variant, p_missing.mic, p_missing.kind, p_missing.is_showcase, p_missing.proxy_mic) == (
        "std", True, "std", False, False
    )
    assert p_missing.label == "普通版"

    p_none = parse_device_profile(None)
    assert p_none.kind == "std" and not p_none.is_showcase and not p_none.proxy_mic

    # 2) 展示版有麦克风（variant="show", mic=true）
    p_show_mic = parse_device_profile({"protocol": 2, "fw": "0.2.1-show", "variant": "show", "mic": True})
    assert (p_show_mic.variant, p_show_mic.mic, p_show_mic.kind, p_show_mic.is_showcase, p_show_mic.proxy_mic) == (
        "show", True, "show_mic", True, False
    )
    assert p_show_mic.label == "展示版"

    # 3) 展会无麦克风版（variant="show", mic=false）
    p_no_mic = parse_device_profile({"protocol": 2, "fw": "0.2.1-show", "variant": "show", "mic": False})
    assert (p_no_mic.variant, p_no_mic.mic, p_no_mic.kind, p_no_mic.is_showcase, p_no_mic.proxy_mic) == (
        "show", False, "show_no_mic", True, True
    )
    assert p_no_mic.label == "展会无麦版"


def test_showcase_protocol_encode_and_decode():
    # SHOW_LIGHT 0x55 编码：呼吸 0xFF8800 周期 2000ms
    f_light = control(2, Op.SHOW_LIGHT, 5, 0, 3, 0xFF8800, 2000)
    assert struct.unpack("<BBHIIII", f_light) == (2, 0x55, 5, 0, 3, 0xFF8800, 2000)
    assert decode_show_light((3 << 24) | 0xFF8800) == (3, 0xFF8800)

    # SHOW_MODE 0x56 查询与设置
    f_mode_q = control(2, Op.SHOW_MODE, 6, 0, SHOW_QUERY)
    assert struct.unpack("<BBHIIII", f_mode_q) == (2, 0x56, 6, 0, 0xFF, 0, 0)
    f_mode_on = control(2, Op.SHOW_MODE, 7, 0, 1)
    assert struct.unpack("<BBHIIII", f_mode_on) == (2, 0x56, 7, 0, 1, 0, 0)

    # SHOW_VOICES 0x57 编码与 COMMAND_RESULT.arg1 解码
    f_voices_q = control(2, Op.SHOW_VOICES, 8, 0, SHOW_QUERY)
    assert struct.unpack("<BBHIIII", f_voices_q) == (2, 0x57, 8, 0, 0xFF, 0, 0)
    arg1 = 1 | (3 << 8) | (28 << 16)  # 开, 3 条, 2.8 秒
    assert decode_show_voices(arg1) == (True, 3, 2.8)
    assert builtin_voice_index(BUILTIN_VOICE_BASE) == 1
    assert builtin_voice_index(BUILTIN_VOICE_BASE + 2) == 3
    assert builtin_voice_index(MAX_MSG_ID) is None

    # SHOW_RECORD 0x94 事件解析（START / STOP / LIMIT）
    for seq, action, ms in ((1, SHOW_RECORD_START, 0), (1, SHOW_RECORD_STOP, 2450), (2, SHOW_RECORD_LIMIT, 30000)):
        raw = struct.pack("<BBBBIIII", 2, Kind.SHOW_RECORD, 0, 0, 10 + seq, seq, action, ms)
        ev = event(raw, 2)
        assert ev.kind == Kind.SHOW_RECORD
        assert decode_show_record(ev) == (seq, action, ms)


class ShowcaseBoard(Board):
    """模拟展示版固件，支持 SHOW_LIGHT / SHOW_MODE / 模拟 NO_SPACE 与删除腾空间。"""

    def __init__(self, variant="show", mic=False, fw="0.2.1-show",
                 light_mode=3, light_color=0x112233, loop_mode=1,
                 voices_on=1, voices_count=3, voices_tenths=28):
        super().__init__()
        self.variant = variant
        self.mic = mic
        self.fw = fw
        self.light_mode = light_mode
        self.light_color = light_color
        self.loop_mode = loop_mode
        self.voices_on = voices_on
        self.voices_count = voices_count
        self.voices_tenths = voices_tenths
        self.max_remote_msgs = 8
        self.deleted_ids = []

    async def write_control(self, frame):
        ver, op, tx, obj, a, b, c = struct.unpack("<BBHIIII", frame)
        if op == Op.SHOW_LIGHT:
            self.frames.append(frame)
            if self.variant != "show":
                self.emit(Kind.RESULT, tx, op, 0, 13)
                return
            if a != SHOW_QUERY:
                if a > 5 or b > 0xFFFFFF or (c != 0 and not 200 <= c <= 60000):
                    self.emit(Kind.RESULT, tx, op, 0, 3)
                    return
                self.light_mode, self.light_color = a, b
            self.emit(Kind.RESULT, tx, op, (self.light_mode << 24) | self.light_color, 0)
            return
        if op == Op.SHOW_MODE:
            self.frames.append(frame)
            if self.variant != "show":
                self.emit(Kind.RESULT, tx, op, 0, 13)
                return
            if a != SHOW_QUERY:
                if a not in (0, 1):
                    self.emit(Kind.RESULT, tx, op, 0, 3)
                    return
                self.loop_mode = a
            self.emit(Kind.RESULT, tx, op, self.loop_mode, 0)
            return
        if op == Op.SHOW_VOICES:
            self.frames.append(frame)
            if self.variant != "show":
                self.emit(Kind.RESULT, tx, op, 0, 13)
                return
            if a != SHOW_QUERY:
                if a not in (0, 1):
                    self.emit(Kind.RESULT, tx, op, 0, 3)
                    return
                self.voices_on = a
            packed = (self.voices_on & 0xFF) | ((self.voices_count & 0xFF) << 8) | ((self.voices_tenths & 0xFFFF) << 16)
            self.emit(Kind.RESULT, tx, op, packed, 0)
            return
        if op == Op.MSG_BEGIN and len(self.remote) >= self.max_remote_msgs:
            self.frames.append(frame)
            self.emit(Kind.RESULT, tx, op, 0, 6)  # NO_SPACE
            return
        if op == Op.MSG_DELETE:
            self.frames.append(frame)
            self.deleted_ids.append(obj)
            if obj == 0:
                self.remote.clear()
            else:
                self.remote.pop(obj, None)
            self.list_version += 1
            self.emit(Kind.RESULT, tx, op, 0, 0)
            self.push_playlist()
            return
        await super().write_control(frame)


def test_no_space_evicts_oldest_non_default_then_stops_when_only_defaults_left(tmp_path):
    """NO_SPACE 时优先删除最早的非默认留言再重试；若只剩默认音频仍放不下则失败提示。"""
    async def scenario():
        db = Store(tmp_path)
        db.register(dict(protocol=2, device_id=KEY, fw="0.2.1-show", variant="show", mic=False, rx_audio=True,
                         inbox={"capacity_bytes": 960000, "max_msgs": 8}), "AA:BB", "LuckyLink-CACA")
        board = ShowcaseBoard()
        board.max_remote_msgs = 2
        board.remote = {10: 1, 20: 1}  # 10 是默认音频，20 是非默认留言

        errors = []
        s = Session(board, db, KEY, 2, lambda *_: None, lambda *_: None, lambda: None,
                    on_error=errors.append)
        s.info = {"fw": "0.2.1-show", "variant": "show", "mic": False}
        await board.subscribe(s.link.notification, s.audio)
        db.execute("INSERT INTO message VALUES(?,?,?,0,NULL,?,?,NULL,NULL,1)", KEY, 10, len(PCM), len(PCM), SENT)
        db.execute("INSERT INTO message VALUES(?,?,?,0,NULL,?,?,NULL,NULL,0)", KEY, 20, len(PCM), len(PCM), SENT)
        db.reconcile(KEY, {10: (len(PCM), 1, 0), 20: (len(PCM), 1, 1)}, 1)

        id_30 = db.enqueue(KEY, PCM, minimum_id=30, is_default=True, allow_evict=True)
        assert await s.drain_one() is True
        assert board.deleted_ids == [20]
        assert db.rows("SELECT state FROM message WHERE device_id=? AND msg_id=?", KEY, 20)[0]["state"] == DELETED
        assert db.rows("SELECT state, is_default FROM message WHERE device_id=? AND msg_id=?", KEY, id_30)[0] == {
            "state": SENT, "is_default": 1
        }

        id_40 = db.enqueue(KEY, PCM, minimum_id=40, is_default=False, allow_evict=True)
        assert await s.drain_one() is False
        assert board.deleted_ids == [20]
        assert db.rows("SELECT state FROM message WHERE device_id=? AND msg_id=?", KEY, id_40)[0]["state"] == FAILED
        assert any("仅剩默认音频" in e for e in errors)

        s.show_loop = True
        board.emit(Kind.PLAYBACK_FINISHED, 10, 1000, 0)
        assert db.rows("SELECT state FROM message WHERE device_id=? AND msg_id=?", KEY, 10)[0]["state"] == SENT
        db.db.close()

    asyncio.run(scenario())


def test_proxy_recording_only_enabled_when_mic_false(tmp_path):
    """mic=True 的展示版不启用电脑代录；只有 variant='show' 且 mic=False 才启用代录。"""
    class FakeRecorder:
        def __init__(self, pcm_bytes):
            self.pcm = pcm_bytes
            self.closed = False

        def finish(self):
            self.closed = True
            return self.pcm

        def close(self):
            self.closed = True

    async def scenario():
        db = Store(tmp_path)
        db.register(dict(protocol=2, device_id=KEY, fw="0.2.1-show", variant="show", mic=True, rx_audio=True,
                         inbox={"capacity_bytes": 960000, "max_msgs": 8}), "AA:BB", "LuckyLink-CACA")
        board = ShowcaseBoard(variant="show", mic=True)
        recorder_calls = []
        raw_pcm = bytes(range(256)) * 250  # 64000 bytes = 2.0s

        def make_rec():
            recorder_calls.append(1)
            return FakeRecorder(raw_pcm)

        errors = []
        s = Session(board, db, KEY, 2, lambda *_: None, lambda *_: None, lambda: None,
                    on_error=errors.append, recorder_factory=make_rec)
        # 1) variant="show" + mic=True -> 不监听电脑麦克风，忽略 SHOW_RECORD
        s.info = {"fw": "0.2.1-show", "variant": "show", "mic": True}
        s.proxy_fake_speed = 0.0
        await board.subscribe(s.link.notification, s.audio)
        board.emit(Kind.SHOW_RECORD, 1, SHOW_RECORD_START, 0)
        board.emit(Kind.SHOW_RECORD, 1, SHOW_RECORD_STOP, 1000)
        assert recorder_calls == []
        assert db.rows("SELECT * FROM clip WHERE device_id=?", KEY) == []

        # 2) variant="show" + mic=False -> 启用代录，按 arg1 裁剪并保存 WAV
        s.info = {"fw": "0.2.1-show", "variant": "show", "mic": False}
        board.emit(Kind.SHOW_RECORD, 2, SHOW_RECORD_START, 0)
        assert len(recorder_calls) == 1
        assert (s.status["bits"] & 255) == 2
        board.emit(Kind.SHOW_RECORD, 2, SHOW_RECORD_STOP, 1000)
        assert s._proxy_task is not None
        await s._proxy_task
        clips = db.rows("SELECT * FROM clip WHERE device_id=?", KEY)
        assert len(clips) == 1
        c = clips[0]
        assert c["clip_id"] >= 1000001
        assert c["is_proxy"] == 1
        assert c["state"] == COMPLETE
        assert c["total_bytes"] == 32000
        assert Path(c["wav_path"]).is_file() and Path(c["wav_path"]).stat().st_size == 32000 + 44

        # 3) < 300ms 丢弃
        board.emit(Kind.SHOW_RECORD, 3, SHOW_RECORD_START, 0)
        board.emit(Kind.SHOW_RECORD, 3, SHOW_RECORD_STOP, 200)
        assert len(db.rows("SELECT * FROM clip WHERE device_id=?", KEY)) == 1

        # 4) 假上传期间断线 -> 丢弃不保存
        s.proxy_fake_speed = 1.0
        board.emit(Kind.SHOW_RECORD, 4, SHOW_RECORD_START, 0)
        board.emit(Kind.SHOW_RECORD, 4, SHOW_RECORD_STOP, 1000)
        await asyncio.sleep(0.05)
        s.cleanup_proxy()
        with pytest.raises(asyncio.CancelledError):
            await s._proxy_task
        assert len(db.rows("SELECT * FROM clip WHERE device_id=?", KEY)) == 1

        # 5) 麦克风不可用时明确报错
        s._recorder_factory = lambda: (_ for _ in ()).throw(RuntimeError("No microphone"))
        board.emit(Kind.SHOW_RECORD, 5, SHOW_RECORD_START, 0)
        assert any("麦克风不可用" in e for e in errors)
        db.db.close()

    asyncio.run(scenario())


def test_showcase_ui_visibility_and_handshake_query(tmp_path, monkeypatch):
    """variant=='show' 时握手查询 0x55/0x56、显示展示 Tab 并在设备信息处显示类型。"""
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    app = QApplication.instance() or QApplication([])

    boards = []

    class ShowTransport(ShowcaseBoard):
        def __init__(self, device, disconnected):
            super().__init__(variant="show", mic=False, fw="0.2.1-show",
                             light_mode=3, light_color=0x00FF88, loop_mode=1)
            self.client = self
            self.disconnected = disconnected
            boards.append(self)

        async def info(self, version):
            return dict(protocol=2, device_id=KEY, fw=self.fw, variant=self.variant, mic=self.mic,
                        rx_audio=True, inbox={"capacity_bytes": 960000, "max_msgs": 8})

        async def disconnect(self):
            self.disconnected.set()

    async def fake_scan():
        return {"11:22:33:44:55:66": ("11:22:33:44:55:66", "LuckyLink-CACA")}

    monkeypatch.setattr(ble, "scan", fake_scan)
    monkeypatch.setattr(ble, "BleTransport", ShowTransport)

    worker = Worker(tmp_path)
    window = Window(worker)

    def wait_until(pred, timeout=6.0):
        deadline = time.monotonic() + timeout
        while not pred():
            assert time.monotonic() < deadline
            QTest.qWait(20)
            app.processEvents()

    try:
        assert not window.tabs.isTabVisible(window.showcase_tab_idx)
        worker.call("scan").result(timeout=5)
        worker.call("connect", "11:22:33:44:55:66").result(timeout=5)
        wait_until(lambda: window.snap.get("ready") and window.tabs.isTabVisible(window.showcase_tab_idx))

        assert "展会无麦版" in window.identity.text()
        assert window.show_light_mode.currentData() == 3
        assert window.show_color == 0x00FF88
        assert window.show_loop_chk.isChecked() is True
        assert window.show_voices_chk.isChecked() is True
        assert "内置语音 开（3 条，2.8 秒）" in window.show_voices_chk.text()

        window.show_light_mode.setCurrentIndex(4)  # BLINK
        wait_until(lambda: boards[0].light_mode == 4)
        window.show_voices_chk.setChecked(False)
        wait_until(lambda: boards[0].voices_on == 0 and "内置语音 关（3 条，2.8 秒）" in window.show_voices_chk.text())
    finally:
        window.close()
        worker.close()


def test_builtin_voice_playback_events_and_msg_id_limit(tmp_path):
    """object_id >= 0xFFFF0000 视为内置语音：只记日志不碰本地留言库/不刷列表；msg_id 避开该区间。"""
    async def scenario():
        db = Store(tmp_path)
        db.register(dict(protocol=2, device_id=KEY, fw="0.2.1-show", variant="show", mic=True, rx_audio=True,
                         inbox={"capacity_bytes": 960000, "max_msgs": 8}), "AA:BB", "LuckyLink-CACA")
        # msg_id 必须避开 >= 0xFFFF0000
        assert db.reserve(KEY, "next_msg_id", MAX_MSG_ID) == MAX_MSG_ID
        with pytest.raises(ValueError):
            db.reserve(KEY, "next_msg_id", BUILTIN_VOICE_BASE)
        with pytest.raises(ValueError):
            db.reserve(KEY, "next_msg_id", 1)  # next_msg_id 已越过 MAX_MSG_ID

        board = ShowcaseBoard(variant="show", mic=True)
        logs = []
        s = Session(board, db, KEY, 2, logs.append, lambda *_: None, lambda: None)
        s.info = {"fw": "0.2.1-show", "variant": "show", "mic": True}
        await board.subscribe(s.link.notification, s.audio)
        frames_before = len(board.frames)

        board.emit(Kind.PLAYBACK_STARTED, BUILTIN_VOICE_BASE + 1, 800, 0)
        board.emit(Kind.PLAYBACK_FINISHED, BUILTIN_VOICE_BASE + 1, 800, 0)

        assert any("播放内置语音 2" in line for line in logs)
        assert any("播放内置语音 2 结束" in line for line in logs)
        assert db.rows("SELECT * FROM message WHERE device_id=?", KEY) == []
        assert len(board.frames) == frames_before  # 未触发 MSG_LIST 刷新
        db.db.close()

    asyncio.run(scenario())


def test_query_showcase_tolerates_unsupported_show_voices(tmp_path):
    """旧版 showcase 固件不支持 SHOW_VOICES(0x57) 时不应断开连接，自动标记 supported=False。"""
    async def scenario():
        db = Store(tmp_path)
        db.register(dict(protocol=2, device_id=KEY, fw="0.2.1-show", variant="show", mic=False, rx_audio=True,
                         inbox={"capacity_bytes": 960000, "max_msgs": 8}), "AA:BB", "LuckyLink-CACA")
        board = ShowcaseBoard(variant="show", mic=False, light_mode=2, light_color=0xFF0000, loop_mode=1)
        orig_write = board.write_control

        async def reject_voices(frame):
            ver, op, tx, obj, a, b, c = struct.unpack("<BBHIIII", frame)
            if op == Op.SHOW_VOICES:
                board.emit(Kind.RESULT, tx, op, 0, 13)  # UNSUPPORTED
                return
            await orig_write(frame)

        board.write_control = reject_voices
        s = Session(board, db, KEY, 2, lambda *_: None, lambda *_: None, lambda: None)
        s.info = {"fw": "0.2.1-show", "variant": "show", "mic": False}
        await board.subscribe(s.link.notification, s.audio)
        await s.query_showcase()
        assert s.show_light["mode"] == 2 and s.show_light["color"] == 0xFF0000
        assert s.show_loop is True
        assert s.show_voices["supported"] is False
        db.db.close()

    asyncio.run(scenario())
