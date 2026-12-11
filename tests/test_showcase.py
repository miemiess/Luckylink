import asyncio
import struct
import time
from pathlib import Path

import pytest
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication

from app import ble
from app.protocol import (
    SHOW_QUERY, SHOW_RECORD_LIMIT, SHOW_RECORD_START, SHOW_RECORD_STOP,
    Kind, Op, control, decode_show_light, decode_show_record, event, is_showcase_fw,
)
from app.session import Session
from app.storage import COMPLETE, DELETED, FAILED, SENT, Store
from app.ui import Window
from app.worker import Worker
from test_session import Board, KEY, PCM


def test_showcase_protocol_encode_and_decode():
    assert is_showcase_fw("0.2.1-show") is True
    assert is_showcase_fw("0.2.1") is False
    assert is_showcase_fw(None) is False

    # SHOW_LIGHT 0x55 编码：呼吸 0xFF8800 周期 2000ms
    f_light = control(2, Op.SHOW_LIGHT, 5, 0, 3, 0xFF8800, 2000)
    assert struct.unpack("<BBHIIII", f_light) == (2, 0x55, 5, 0, 3, 0xFF8800, 2000)
    assert decode_show_light((3 << 24) | 0xFF8800) == (3, 0xFF8800)

    # SHOW_MODE 0x56 查询与设置
    f_mode_q = control(2, Op.SHOW_MODE, 6, 0, SHOW_QUERY)
    assert struct.unpack("<BBHIIII", f_mode_q) == (2, 0x56, 6, 0, 0xFF, 0, 0)
    f_mode_on = control(2, Op.SHOW_MODE, 7, 0, 1)
    assert struct.unpack("<BBHIIII", f_mode_on) == (2, 0x56, 7, 0, 1, 0, 0)

    # SHOW_RECORD 0x94 事件解析（START / STOP / LIMIT）
    for seq, action, ms in ((1, SHOW_RECORD_START, 0), (1, SHOW_RECORD_STOP, 2450), (2, SHOW_RECORD_LIMIT, 30000)):
        raw = struct.pack("<BBBBIIII", 2, Kind.SHOW_RECORD, 0, 0, 10 + seq, seq, action, ms)
        ev = event(raw, 2)
        assert ev.kind == Kind.SHOW_RECORD
        assert decode_show_record(ev) == (seq, action, ms)


class ShowcaseBoard(Board):
    """模拟 0.2.1-show 固件，支持 SHOW_LIGHT / SHOW_MODE / 模拟 NO_SPACE 与删除腾空间。"""

    def __init__(self, fw="0.2.1-show", light_mode=3, light_color=0x112233, loop_mode=1):
        super().__init__()
        self.fw = fw
        self.light_mode = light_mode
        self.light_color = light_color
        self.loop_mode = loop_mode
        self.max_remote_msgs = 8
        self.deleted_ids = []

    async def write_control(self, frame):
        ver, op, tx, obj, a, b, c = struct.unpack("<BBHIIII", frame)
        if op == Op.SHOW_LIGHT:
            self.frames.append(frame)
            if not is_showcase_fw(self.fw):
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
            if not is_showcase_fw(self.fw):
                self.emit(Kind.RESULT, tx, op, 0, 13)
                return
            if a != SHOW_QUERY:
                if a not in (0, 1):
                    self.emit(Kind.RESULT, tx, op, 0, 3)
                    return
                self.loop_mode = a
            self.emit(Kind.RESULT, tx, op, self.loop_mode, 0)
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
        db.register(dict(protocol=2, device_id=KEY, fw="0.2.1-show", rx_audio=True,
                         inbox={"capacity_bytes": 960000, "max_msgs": 8}), "AA:BB", "LuckyLink-CACA")
        board = ShowcaseBoard()
        board.max_remote_msgs = 2
        board.remote = {10: 1, 20: 1}  # 10 是默认音频，20 是非默认留言

        errors = []
        s = Session(board, db, KEY, 2, lambda *_: None, lambda *_: None, lambda: None,
                    on_error=errors.append)
        s.info = {"fw": "0.2.1-show"}
        await board.subscribe(s.link.notification, s.audio)
        # 先把 10 标为默认音频、20 标为普通留言并同步 playlist
        db.execute("INSERT INTO message VALUES(?,?,?,0,NULL,?,?,NULL,NULL,1)", KEY, 10, len(PCM), len(PCM), SENT)
        db.execute("INSERT INTO message VALUES(?,?,?,0,NULL,?,?,NULL,NULL,0)", KEY, 20, len(PCM), len(PCM), SENT)
        db.reconcile(KEY, {10: (len(PCM), 1, 0), 20: (len(PCM), 1, 1)}, 1)

        # 下发一条新的默认音频 #30：挂坠满(2/2) -> 自动删非默认 #20 -> 重试成功！
        id_30 = db.enqueue(KEY, PCM, minimum_id=30, is_default=True, allow_evict=True)
        assert await s.drain_one() is True
        assert board.deleted_ids == [20]
        assert db.rows("SELECT state FROM message WHERE device_id=? AND msg_id=?", KEY, 20)[0]["state"] == DELETED
        assert db.rows("SELECT state, is_default FROM message WHERE device_id=? AND msg_id=?", KEY, id_30)[0] == {
            "state": SENT, "is_default": 1
        }

        # 现在挂坠里只剩默认音频 #10 和 #30（2/2 满），再下发新留言 #40 -> 不得删除默认音频，报错 FAILED
        id_40 = db.enqueue(KEY, PCM, minimum_id=40, is_default=False, allow_evict=True)
        assert await s.drain_one() is False
        assert board.deleted_ids == [20]  # 没有删 10 或 30
        assert db.rows("SELECT state FROM message WHERE device_id=? AND msg_id=?", KEY, id_40)[0]["state"] == FAILED
        assert any("仅剩默认音频" in e for e in errors)

        # 循环模式下 PLAYBACK_FINISHED(COMPLETE=0) 不把 #10 标为已播放/已删除
        s.show_loop = True
        board.emit(Kind.PLAYBACK_FINISHED, 10, 1000, 0)
        assert db.rows("SELECT state FROM message WHERE device_id=? AND msg_id=?", KEY, 10)[0]["state"] == SENT
        db.db.close()

    asyncio.run(scenario())


def test_proxy_recording_crop_fake_upload_and_disconnect_discard(tmp_path):
    """电脑代录：正常按 arg1 裁剪保存 WAV（带 proxy 标记和独立编号）；<300ms 丢弃；断线丢弃；麦克风失败报错。"""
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
        db.register(dict(protocol=2, device_id=KEY, fw="0.2.1-show", rx_audio=True,
                         inbox={"capacity_bytes": 960000, "max_msgs": 8}), "AA:BB", "LuckyLink-CACA")
        board = ShowcaseBoard()
        errors = []
        raw_pcm = bytes(range(256)) * 250  # 64000 bytes = 2.0s
        s = Session(board, db, KEY, 2, lambda *_: None, lambda *_: None, lambda: None,
                    on_error=errors.append, recorder_factory=lambda: FakeRecorder(raw_pcm))
        s.info = {"fw": "0.2.1-show"}
        s.proxy_fake_speed = 0.0  # 测试跳过等待
        await board.subscribe(s.link.notification, s.audio)

        # 1) START -> 主状态变为 RECORDING(2) -> STOP(1000ms = 32000B) -> 裁剪保存 WAV
        board.emit(Kind.SHOW_RECORD, 1, SHOW_RECORD_START, 0)
        assert (s.status["bits"] & 255) == 2
        board.emit(Kind.SHOW_RECORD, 1, SHOW_RECORD_STOP, 1000)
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

        # 2) < 300ms 丢弃
        board.emit(Kind.SHOW_RECORD, 2, SHOW_RECORD_START, 0)
        board.emit(Kind.SHOW_RECORD, 2, SHOW_RECORD_STOP, 200)
        assert len(db.rows("SELECT * FROM clip WHERE device_id=?", KEY)) == 1

        # 3) 假上传期间断线 -> 丢弃不保存
        s.proxy_fake_speed = 1.0
        board.emit(Kind.SHOW_RECORD, 3, SHOW_RECORD_START, 0)
        board.emit(Kind.SHOW_RECORD, 3, SHOW_RECORD_STOP, 1000)
        await asyncio.sleep(0.05)
        s.cleanup_proxy()
        with pytest.raises(asyncio.CancelledError):
            await s._proxy_task
        assert len(db.rows("SELECT * FROM clip WHERE device_id=?", KEY)) == 1

        # 4) 麦克风不可用时明确报错
        s._recorder_factory = lambda: (_ for _ in ()).throw(RuntimeError("No microphone"))
        board.emit(Kind.SHOW_RECORD, 4, SHOW_RECORD_START, 0)
        assert any("麦克风不可用" in e for e in errors)
        db.db.close()

    asyncio.run(scenario())


def test_showcase_ui_visibility_and_handshake_query(tmp_path, monkeypatch):
    """fw='-show' 时握手查询 0x55/0x56 并显示展示 Tab；普通固件隐藏展示 Tab 且不发查询。"""
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    app = QApplication.instance() or QApplication([])

    boards = []

    class ShowTransport(ShowcaseBoard):
        def __init__(self, device, disconnected):
            super().__init__(fw="0.2.1-show", light_mode=3, light_color=0x00FF88, loop_mode=1)
            self.client = self
            self.disconnected = disconnected
            boards.append(self)

        async def info(self, version):
            return dict(protocol=2, device_id=KEY, fw=self.fw, rx_audio=True,
                        inbox={"capacity_bytes": 960000, "max_msgs": 8})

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

        # 握手后自动查询并回填灯效与循环模式
        assert window.show_light_mode.currentData() == 3
        assert window.show_color == 0x00FF88
        assert window.show_loop_chk.isChecked() is True

        # 改动灯效立即发送 SHOW_LIGHT
        window.show_light_mode.setCurrentIndex(4)  # BLINK
        wait_until(lambda: boards[0].light_mode == 4)
    finally:
        window.close()
        worker.close()
