import asyncio
import struct
import sqlite3
import time
from pathlib import Path

import pytest

from app.link import Rejected
from app.protocol import Event, Kind, Op, audio, crc32, parse_audio, payload_limit
from app.session import Session
from app.storage import ABSENT, COMPLETE, DELETED, FAILED, PLAYED, PLAYING, QUEUED, SENT, WAIT_COMMIT, Store
from app.transfers import Busy, TransferError, download, send_message

KEY = "ca" * 16
PCM = bytes(range(240)) * 40


class Board:
    """协议对端保留 Flash 字节。重新绑定 Session 时丢弃连接级状态。"""
    def __init__(self, mtu=247, version=2):
        self.mtu, self.version = mtu, version
        self.frames, self.writes = [], []
        self.seq = 0
        self.flash = bytearray()
        self.stored = self.has_clip = False
        self.lost_results = self.bad_crc = self.reject = 0
        self.cut_after = self.interrupt_at = None
        self.suppress_receipt = self.double_hello = self.delay_first = False
        self.first_ack = False
        self.max_flight = 0
        self.last_up = None
        self.up_timer = None
        self.remote = {}
        self.list_version = 1
        self.up_from = []

    async def subscribe(self, on_event, on_audio):
        self.on_event, self.on_audio = on_event, on_audio

    def emit(self, kind, obj=0, a=0, b=0, status=0):
        self.seq += 1
        self.on_event(struct.pack("<BBBBIIII", self.version, kind, 0, status, self.seq, obj, a, b))

    def acknowledge(self, ident):
        self.first_ack = True
        self.flight = 0
        self.emit(Kind.RX_ACK, ident, len(self.flash))

    def push_playlist(self):
        position = 0
        for ident, state in self.remote.items():
            self.emit(Kind.INBOX_ITEM, ident, len(PCM), state | ((position if state else 255) << 8))
            if state:
                position += 1
        self.emit(Kind.PLAYLIST, self.list_version, 1, position)

    async def write_control(self, frame):
        self.frames.append(frame)
        ver, op, tx, obj, a, b, c = struct.unpack("<BBHIIII", frame)
        assert ver == self.version
        if self.lost_results:
            self.lost_results -= 1
            return
        status = self.reject if op == Op.MSG_BEGIN else 0
        if op == Op.MSG_MOVE and b != self.list_version:
            status = 16
        if op == Op.MSG_COMMIT and self.bad_crc:
            self.bad_crc -= 1
            self.flash.clear()
            status = 9
        self.emit(Kind.RESULT, tx, op, a if op == Op.PING else 0, status)
        if status:
            if status == 16:
                self.push_playlist()
            return
        if op in (Op.SESSION_HELLO, Op.GET_STATUS):
            self.emit(Kind.STATUS, 7 if self.has_clip else 0, 3800, 4 | 1 << 18 if self.has_clip else 1)
        if op == Op.SESSION_HELLO:
            if self.double_hello:
                self.emit(Kind.HELLO, 42, 321, 3720)
                self.emit(Kind.HELLO, 42, 321, 3720)
            if self.has_clip:
                self.emit(Kind.CLIP_META, 7, len(PCM), crc32(PCM))
            if ver == 2:
                self.push_playlist()
        elif op == Op.LIST_CLIP and self.has_clip:
            self.emit(Kind.CLIP_META, 7, len(PCM), crc32(PCM))
        elif op == Op.START_UPLOAD:
            self.up_from.append(a)
            self.up_window = b
            self.last_up = None
            self.send_up(a)
        elif op == Op.AUDIO_ACK:
            if self.cut_after and a >= self.cut_after:
                if self.up_timer:
                    self.up_timer.cancel()
                raise ConnectionError("模拟断线")
            if a == len(PCM) and self.up_timer:
                self.up_timer.cancel()
            if a < len(PCM) and a != self.last_up:
                self.send_up(a)
        elif op == Op.COMMIT_CLIP:
            self.has_clip = False
            if not self.suppress_receipt:
                self.emit(Kind.CLIP_COMMITTED, obj, a, b)
        elif op == Op.MSG_BEGIN:
            self.ident, self.size, self.crc, self.window = obj, a, b, c
            if self.stored:
                self.emit(Kind.MSG_STORED, obj, a, b)
            elif self.delay_first:
                asyncio.get_running_loop().call_later(.01, self.acknowledge, obj)
            else:
                self.acknowledge(obj)
        elif op == Op.MSG_COMMIT:
            assert (len(self.flash), crc32(self.flash)) == (a, b)
            self.stored = True
            self.emit(Kind.MSG_STORED, obj, a, b)
            self.remote[obj] = 1
            self.list_version += 1
            self.push_playlist()
        elif op in (Op.MSG_LIST, Op.SET_PLAY_MODE):
            self.push_playlist()
        elif op == Op.MSG_MOVE:
            ids = list(self.remote)
            ids.remove(obj)
            ids.insert(min(a, len(ids)), obj)
            self.remote = {ident: self.remote[ident] for ident in ids}
            self.list_version += 1
            self.push_playlist()
        elif op == Op.MSG_DELETE:
            if obj:
                self.remote.pop(obj, None)
            else:
                self.remote.clear()
            self.list_version += 1
            self.push_playlist()

    def send_up(self, start):
        # 固件对同偏移 ACK 幂等；窗口无进展时自行重发，而非为每个重复 ACK 发一整窗。
        if self.up_timer:
            self.up_timer.cancel()
        self.up_timer = asyncio.get_running_loop().call_later(.015, self.send_up, start)
        self.last_up = start
        step = payload_limit(self.mtu)
        for offset in range(start, min(len(PCM), start + self.up_window * step), step):
            self.on_audio(audio(7, offset, PCM[offset:offset + step], self.mtu))

    async def write_audio(self, packet):
        assert self.first_ack
        ident, offset, data = parse_audio(packet, self.mtu)
        self.writes.append(offset)
        self.flight += 1
        self.max_flight = max(self.max_flight, self.flight)
        if offset == len(self.flash):
            self.flash.extend(data)
        if self.interrupt_at and len(self.flash) >= self.interrupt_at:
            self.emit(Kind.RECORD_STARTED, 7)
            return
        if self.cut_after and len(self.flash) >= self.cut_after:
            raise ConnectionError("模拟断线")
        if self.flight >= self.window or len(self.flash) == self.size or offset + len(data) != len(self.flash):
            self.acknowledge(ident)
            self.emit(Kind.RX_ACK, ident, len(self.flash))  # 重复 ACK


def make(tmp, board):
    db = Store(tmp)
    db.register(dict(device_id=KEY, protocol=board.version, rx_audio=True,
                     inbox={"capacity_bytes": 1441792}), "AA", "test")
    s = Session(board, db, KEY, board.version, lambda *args: None, lambda *args: None, lambda: None)
    s.ack_timeout = .02
    s.link.timeout = .04
    board.on_event, board.on_audio = s.link.notification, s.audio
    return s


def message(s):
    ident = s.db.enqueue(KEY, PCM)
    return s.db.rows("SELECT * FROM message WHERE msg_id=?", ident)[0]


def test_command_retry_and_serialization(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        b.lost_results = 2
        await asyncio.gather(s.cmd(Op.PING, a=12), s.cmd(Op.PING, a=99))
        assert b.frames[:3] == [b.frames[0]] * 3
        assert [int.from_bytes(f[2:4], "little") for f in b.frames] == [1, 1, 1, 2]
        b.lost_results = 4
        with pytest.raises(ConnectionError):
            await s.cmd(Op.GET_STATUS)
        assert s.link.lost.is_set()
    asyncio.run(case())
def test_begin_reused_id_recovers_once_with_same_audio(tmp_path, monkeypatch):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        row = message(s)
        old_id = row["msg_id"]
        monkeypatch.setattr("app.storage.time.time", lambda: 1900000000)
        original = b.write_control

        async def reject_consumed_id(frame):
            _, op, tx, ident, a, crc, window = struct.unpack("<BBHIIII", frame)
            if op == Op.MSG_BEGIN and ident <= old_id:
                b.frames.append(frame)
                b.emit(Kind.RESULT, tx, op, 0, 3)
            else:
                await original(frame)
        b.write_control = reject_consumed_id
        before = s.db.available(KEY)
        assert await s.drain_one()
        rows = s.db.rows("SELECT * FROM message ORDER BY msg_id")
        assert rows[0]["state"] == "已重新编号"
        replacement = rows[1]
        assert replacement["msg_id"] == 1900000000
        assert replacement["replaces_id"] == old_id
        assert replacement["state"] == QUEUED
        assert Path(replacement["pcm_path"]).read_bytes() == PCM
        assert s.db.available(KEY) == before
        assert s.db.device(KEY)["next_msg_id"] == 1900000001
        assert await s.drain_one()
        assert b.flash == PCM and b.stored
        assert s.db.rows("SELECT state FROM message WHERE msg_id=?", replacement["msg_id"])[0]["state"] == SENT
        begins = [struct.unpack("<BBHIIII", f) for f in b.frames if f[1] == Op.MSG_BEGIN]
        assert [frame[3] for frame in begins] == [old_id, 1900000000]
        assert all(frame[4:6] == (len(PCM), crc32(PCM)) for frame in begins)
    asyncio.run(case())


@pytest.mark.parametrize("scenario", ["second_rejection", "existing_remote", "has_progress", "commit_rejected"])
def test_argument_failure_cannot_blindly_renumber(tmp_path, scenario):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        row = message(s)
        if scenario == "second_rejection":
            b.reject = 3
            assert await s.drain_one()
        elif scenario == "existing_remote":
            b.remote = {row["msg_id"]: 1}
            b.reject = 3
        elif scenario == "has_progress":
            s.db.message_state(KEY, row["msg_id"], FAILED, 236)
            s.db.message_state(KEY, row["msg_id"], QUEUED)
            b.reject = 3
        else:
            original = b.write_control
            async def reject_commit(frame):
                if frame[1] == Op.MSG_COMMIT:
                    b.emit(Kind.RESULT, int.from_bytes(frame[2:4], "little"), Op.MSG_COMMIT, 0, 3)
                else:
                    await original(frame)
            b.write_control = reject_commit
        assert not await s.drain_one()
        rows = s.db.rows("SELECT * FROM message WHERE state=?", FAILED)
        assert len(rows) == 1
        assert len(s.db.rows("SELECT * FROM message")) == (2 if scenario == "second_rejection" else 1)
    asyncio.run(case())


def test_message_floor_is_persisted_and_never_moves_backwards(tmp_path):
    db = make(tmp_path, Board()).db
    first = db.enqueue(KEY, PCM, minimum_id=1900000000)
    second = db.enqueue(KEY, PCM, minimum_id=1800000000)
    assert (first, second) == (1900000000, 1900000001)
    assert db.device(KEY)["next_msg_id"] == 1900000002
    db.db.close()
    db = Store(tmp_path)
    assert db.device(KEY)["next_msg_id"] == 1900000002
    db.db.close()
def test_unsolicited_playlist_replaces_atomically_and_survives_restart(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        b.remote = {9: 1, 3: 2, 14: 0}
        b.push_playlist()
        assert [r["msg_id"] for r in s.db.rows("SELECT * FROM playlist ORDER BY position")] == [9, 3, 14]
        assert s.db.device(KEY)["list_version"] == 1
        b.emit(Kind.INBOX_ITEM, 3, len(PCM), 1)
        # 部分新列表到达时，界面继续显示上一组完整结果。
        assert len(s.db.rows("SELECT * FROM playlist")) == 3
        b.emit(Kind.PLAYLIST, 2, 0, 1)
        assert [r["msg_id"] for r in s.db.rows("SELECT * FROM playlist")] == [3]
        assert s.status["remote_play"] == 0
        assert s.db.rows("SELECT state FROM message WHERE msg_id=9")[0]["state"] == ABSENT
        s.db.db.close()
        s = make(tmp_path, b)
        assert s.db.device(KEY)["list_version"] == 2
        assert s.db.rows("SELECT msg_id FROM playlist") == [{"msg_id": 3}]
    asyncio.run(case())


@pytest.mark.parametrize("reason,state", [(0, PLAYED), (1, SENT), (2, SENT), (3, SENT), (4, DELETED)])
def test_playback_completion_is_distinct_from_interruptions(tmp_path, reason, state):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        b.remote = {3: 1}
        b.push_playlist()
        b.emit(Kind.PLAYBACK_STARTED, 3, 300, 1)
        assert s.db.rows("SELECT state FROM message")[0]["state"] == PLAYING
        # 列表在完整推送时才更新。
        assert s.db.rows("SELECT remote_state FROM playlist")[0]["remote_state"] == 1
        b.remote = {3: 2}
        b.push_playlist()
        b.emit(Kind.PLAYBACK_FINISHED, 3, 300, reason)
        b.remote = {} if reason in (0, 4) else {3: 1}
        b.list_version += 1
        b.push_playlist()
        assert s.db.rows("SELECT state FROM message")[0]["state"] == state
        assert bool(s.db.rows("SELECT * FROM playlist")) == (reason in (1, 2, 3))
    asyncio.run(case())


def test_move_latest_version_stale_refresh_and_clear(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        b.remote = {9: 1, 3: 1, 7: 1}
        b.push_playlist()
        await s.move(7, 0, 1)
        assert list(b.remote) == [7, 9, 3]
        assert s.db.device(KEY)["list_version"] == 2
        await s.move(3, 0, 1)
        assert list(b.remote) == [7, 9, 3]  # 旧版本不会执行操作
        assert not s.link.lost.is_set()
        await s.move(3, 0, 2)
        assert list(b.remote) == [3, 7, 9]
        await s.cmd(Op.MSG_DELETE, 0)
        assert s.db.rows("SELECT * FROM playlist") == []
    asyncio.run(case())


def test_tombstone_begin_does_not_requeue_delivered_message(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        message(s)
        b.stored = True
        assert await s.drain_one()
        assert b.writes == []
        assert s.db.rows("SELECT state FROM message")[0]["state"] == ABSENT
        assert not await s.drain_one()
    asyncio.run(case())


def test_playlist_gap_or_invalid_positions_keeps_previous_snapshot(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        b.remote = {1: 1}
        b.push_playlist()
        saved = s.db.rows("SELECT * FROM playlist")
        # 被动推送期间丢失事件也必须保护现有列表。
        b.seq += 1
        b.emit(Kind.PLAYLIST, 2, 1, 0)
        assert s.link.lost.is_set()
        assert s.db.rows("SELECT * FROM playlist") == saved
        s = make(tmp_path, b)
        b.emit(Kind.INBOX_ITEM, 2, len(PCM), 1 | (2 << 8))
        b.emit(Kind.PLAYLIST, 2, 1, 1)
        assert s.link.lost.is_set()
        assert s.db.rows("SELECT * FROM playlist") == saved
    asyncio.run(case())


def test_playlist_capacity_has_no_automatic_reclaim(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        s.db.execute("UPDATE device SET capacity=?,slots=2", len(PCM) * 2)
        b.remote = {1: 1, 2: 2}
        b.push_playlist()
        assert s.db.available(KEY) == (0, 0)
        with pytest.raises(ValueError, match="NO_SPACE"):
            s.db.enqueue(KEY, PCM)
        assert s.db.rows("SELECT count(*) n FROM playlist")[0]["n"] == 2
        b.emit(Kind.PLAYBACK_FINISHED, 2, 300, 0)
        b.remote = {1: 1}
        b.push_playlist()
        assert s.db.available(KEY) == (len(PCM), 1)
        s.db.enqueue(KEY, PCM)
        assert s.db.available(KEY) == (0, 0)
    asyncio.run(case())
@pytest.mark.parametrize("result,expected", [(0, "已确认"), (1, "超时")])
def test_hello_result_persist_before_ack_and_replay(tmp_path, result, expected):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        logs = []
        s.log = logs.append
        s.db.queue_hello(KEY)
        s.db.queue_hello(KEY)
        s.db.execute("UPDATE app_hello SET state='待确认'")
        e = Event(2, Kind.APP_HELLO_RESULT, 0, 0, 1, 2, result, 120)
        original = b.write_control

        async def verify_ack(frame):
            if frame[1] == Op.ACK_HELLO_RESULT:
                # 独立连接读到结果，证明 ACK 前事务已提交。
                with sqlite3.connect(s.db.root / "luckylink.db") as check:
                    assert check.execute("SELECT state,waited_s FROM app_hello WHERE app_hello_id=2").fetchone() == (expected, 120)
            await original(frame)

        b.write_control = verify_ack
        for _ in range(2):
            s.event(e)
        task = asyncio.create_task(s.greetings())
        try:
            async with asyncio.timeout(1):
                while sum(f[1] == Op.ACK_HELLO_RESULT for f in b.frames) < 2:
                    await asyncio.sleep(.001)
            assert len(logs) == 1
            rows = s.db.rows("SELECT * FROM app_hello ORDER BY app_hello_id")
            assert rows[0]["state"] == "已结束（后续问候已有结果）"
            assert rows[0]["waited_s"] is None
        finally:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
        s.db.db.close()
        s = make(tmp_path, b)
        s.event(e)
        assert not s.link.lost.is_set() and len(s.hello_results) == 1
        assert s.db.rows("SELECT waited_s FROM app_hello WHERE app_hello_id=2")[0]["waited_s"] == 120
        with pytest.raises(ValueError, match="不一致"):
            s.event(e._replace(b=121))
    asyncio.run(case())


def test_hello_result_during_handshake_and_send(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        s.db.queue_hello(KEY)
        original = b.emit

        def result_before_playmode(kind, *args, **kwargs):
            if kind == Kind.PLAYLIST:
                original(Kind.APP_HELLO_RESULT, 88, 1, 43200)
            original(kind, *args, **kwargs)

        b.emit = result_before_playmode
        task = asyncio.create_task(s.run())
        try:
            async with asyncio.timeout(1):
                while not s.synced or not any(f[1] == Op.ACK_HELLO_RESULT for f in b.frames):
                    if task.done():
                        task.result()
                    await asyncio.sleep(.001)
            assert not s.link.lost.is_set()
            row = s.db.rows("SELECT * FROM app_hello WHERE app_hello_id=88")[0]
            assert row["state"] == "超时" and row["created_at"] is None
            assert s.db.device(KEY)["next_app_hello_id"] == 89
        finally:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
        # APP_HELLO 写返回之前结果就到达，后续成功处理不能覆盖最终状态。
        b = Board()
        s = make(tmp_path, b)
        s.db.queue_hello(KEY)
        ident = s.db.device(KEY)["next_app_hello_id"] - 1
        original_write = b.write_control

        async def result_on_send(frame):
            await original_write(frame)
            if frame[1] == Op.APP_HELLO:
                b.emit(Kind.APP_HELLO_RESULT, ident, 0, 0)

        b.write_control = result_on_send
        task = asyncio.create_task(s.greetings())
        try:
            async with asyncio.timeout(1):
                while not any(f[1] == Op.ACK_HELLO_RESULT for f in b.frames):
                    await asyncio.sleep(.001)
            assert s.db.rows("SELECT state FROM app_hello WHERE app_hello_id=?", ident)[0]["state"] == "已确认"
        finally:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
    asyncio.run(case())


def test_old_database_migration(tmp_path):
    path = tmp_path / "luckylink.db"
    with sqlite3.connect(path) as db:
        db.execute("""CREATE TABLE app_hello(device_id TEXT, app_hello_id INTEGER,
                      created_at REAL, state TEXT, PRIMARY KEY(device_id,app_hello_id))""")
        db.execute("INSERT INTO app_hello VALUES(?,?,?,?)", (KEY, 5, 123., "已提示"))
    for _ in range(2):
        db = Store(tmp_path)
        row = db.rows("SELECT * FROM app_hello")[0]
        assert (row["state"], row["waited_s"], row["created_at"]) == ("待确认", None, 123.)
        db.db.close()


@pytest.mark.parametrize("window", [1, 3, 8])
def test_half_window_ack_flushes_before_remaining_packets(tmp_path, window):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        s.window = window
        b.on_audio = lambda packet: None
        original = b.write_control
        step = payload_limit(b.mtu)
        first_ack = (window + 1) // 2 * step

        async def paced_upload(frame):
            await original(frame)
            if frame[1] == Op.START_UPLOAD:
                for offset in range(0, first_ack, step):
                    s.audio(audio(7, offset, PCM[offset:offset + step], b.mtu))
            elif frame[1] == Op.AUDIO_ACK:
                offset = int.from_bytes(frame[8:12], "little")
                row = s.db.rows("SELECT * FROM clip")[0]
                assert row["next_offset"] == offset
                assert Path(row["part_path"]).read_bytes() == PCM[:offset]
                if offset == first_ack:
                    # 对端直到收到半窗口 ACK 才继续，等待全窗口的实现会卡住。
                    for pos in range(offset, len(PCM), step):
                        s.audio(audio(7, pos, PCM[pos:pos + step], b.mtu))
        b.write_control = paced_upload
        await asyncio.wait_for(download(s, (7, len(PCM), crc32(PCM))), 1)
        if b.up_timer:
            b.up_timer.cancel()
        assert s.db.rows("SELECT state FROM clip")[0]["state"] == COMPLETE
    asyncio.run(case())


@pytest.mark.parametrize("window", [1, 3, 8])
def test_half_window_downlink_fast_loss_recovery(tmp_path, window):
    async def case():
        class HalfWindowBoard(Board):
            async def write_audio(self, packet):
                ident, offset, data = parse_audio(packet, self.mtu)
                self.writes.append(offset)
                if offset == len(self.flash):
                    self.flash.extend(data)
                    self.flight += 1
                if self.flight >= (self.window + 1) // 2 or offset + len(data) != len(self.flash) or len(self.flash) == self.size:
                    self.acknowledge(ident)
                await asyncio.sleep(0)

        b = HalfWindowBoard()
        s = make(tmp_path, b)
        s.window = window
        # 丢一个包，由重复的连续点触发立即恢复，测试期限小于 2 秒重传定时器。
        drop = [False]
        normal = b.write_audio

        async def lose_once(packet):
            offset = int.from_bytes(packet[4:8], "little")
            if offset == 236 and not drop[0]:
                drop[0] = True
                if window == 1:
                    b.emit(Kind.RX_ACK, 1, 236)
                return
            await normal(packet)
        b.write_audio = lose_once
        s.ack_timeout = 2
        await asyncio.wait_for(send_message(s, message(s)), 1)
        assert drop[0] and b.flash == PCM
    asyncio.run(case())


@pytest.mark.parametrize("mtu", [23, 247])
def test_downlink_loss_and_crc_restart(tmp_path, mtu):
    async def case():
        b = Board(mtu)
        s = make(tmp_path, b)
        row = message(s)
        s.window = 4
        s.loss["down"] = 13
        s.ack_timeout = .002
        b.delay_first = True
        b.bad_crc = 1
        await asyncio.wait_for(send_message(s, row), 12)
        assert b.stored and b.flash == PCM
        assert b.writes.count(0) == 2
        before = len(b.writes)
        await send_message(s, row)
        assert len(b.writes) == before
    asyncio.run(case())


def test_downlink_window_resume_preemption(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        row = message(s)
        b.interrupt_at = 472
        with pytest.raises(Busy):
            await send_message(s, row)
        assert len(b.flash) == 472
        b.interrupt_at = None
        s.db.db.close()
        s = make(tmp_path, b)
        b.cut_after = 1416
        with pytest.raises(ConnectionError):
            await send_message(s, row)
        b.cut_after = None
        s.db.db.close()
        s = make(tmp_path, b)
        n, offset = len(b.writes), len(b.flash)
        await send_message(s, row)
        assert b.writes[n] == offset and b.max_flight <= 8
        assert b.flash == PCM
    asyncio.run(case())


@pytest.mark.parametrize("mtu", [23, 247])
def test_uplink_resume_loss_and_commit_tombstone(tmp_path, mtu):
    async def case():
        b = Board(mtu)
        s = make(tmp_path, b)
        b.cut_after = 288
        meta = (7, len(PCM), crc32(PCM))
        with pytest.raises(ConnectionError):
            await download(s, meta)
        offset = s.db.rows("SELECT next_offset FROM clip")[0]["next_offset"]
        assert 0 < offset < len(PCM)
        s.db.db.close()
        s = make(tmp_path, b)
        b.cut_after = None
        s.loss["up"] = 17
        b.suppress_receipt = True
        with pytest.raises(ConnectionError):
            await download(s, meta)
        assert b.up_from == [0, offset]
        row = s.db.rows("SELECT * FROM clip")[0]
        assert row["state"] == WAIT_COMMIT and Path(row["part_path"]).exists()
        s.db.db.close()
        s = make(tmp_path, b)
        b.suppress_receipt = False
        await s.recover_commits()
        assert s.db.rows("SELECT state FROM clip")[0]["state"] == COMPLETE
        assert not Path(row["part_path"]).exists()
        assert Path(row["wav_path"]).read_bytes()[44:] == PCM
    asyncio.run(case())


def test_connection_order_and_hello_idempotency(tmp_path):
    async def case():
        ver = 2
        b = Board()
        s = make(tmp_path, b)
        b.has_clip = b.double_hello = True
        if ver == 2:
            message(s)
            b.remote = {9: 2}
            s.db.queue_hello(KEY)
        task = asyncio.create_task(s.run())
        try:
            async with asyncio.timeout(4):
                while not s.synced or ver == 2 and Op.SET_PLAY_MODE not in [f[1] for f in b.frames]:
                    if task.done():
                        task.result()
                    await asyncio.sleep(.005)
            ops = [Op(f[1]) for f in b.frames]
            assert ops.count(Op.ACK_HELLO) == 2 and len(s.db.rows("SELECT * FROM hello")) == 1
            assert Op.COMMIT_CLIP in ops
            if ver == 2:
                assert ops.index(Op.COMMIT_CLIP) < ops.index(Op.MSG_LIST) < ops.index(Op.MSG_BEGIN) < ops.index(Op.SET_PLAY_MODE)
                assert s.db.rows("SELECT state FROM message WHERE msg_id=9")[0]["state"] == PLAYING
                assert s.db.device(KEY)["next_msg_id"] == 10
            else:
                assert all(op.value < 0x20 for op in ops)
        finally:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
    asyncio.run(case())


def test_capacity_and_reconciliation(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        row = message(s)
        b.reject = 6
        await s.drain_one()
        assert s.db.rows("SELECT state FROM message")[0]["state"] == FAILED
        s.db.message_state(KEY, row["msg_id"], QUEUED)
        b.reject = 5
        await s.drain_one()
        assert s.down_blocked
        s.db.message_state(KEY, 1, SENT)
        s.db.reconcile(KEY, {1: (9600, 2, 0)}, 1)
        assert s.db.rows("SELECT state FROM message")[0]["state"] == PLAYING
        s.db.reconcile(KEY, {}, 2)
        assert s.db.rows("SELECT state FROM message")[0]["state"] == ABSENT
        s.db.execute("UPDATE device SET capacity=5000")
        with pytest.raises(ValueError, match="NO_SPACE"):
            s.db.enqueue(KEY, PCM)
        s.db.queue_hello(KEY)
        s.db.queue_hello(KEY)
        assert s.db.latest_hello(KEY) == 2
        s.db.execute("UPDATE app_hello SET created_at=?", time.time() - 601)
        assert s.db.latest_hello(KEY) is None
    asyncio.run(case())


def test_uplink_corrupt_data_and_duplicates(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        normal = s.audio
        duplicates = []

        def faulty(packet):
            if len(b.up_from) == 1 and packet[4:8] == bytes(4):
                packet = packet[:-1] + bytes([packet[-1] ^ 255])
            normal(packet)
            if packet[4:8] == bytes(4):
                normal(packet)
                duplicates.append(packet)

        b.on_audio = faulty
        await download(s, (7, len(PCM), crc32(PCM)))
        assert b.up_from == [0, 0] and len(duplicates) == 2
        row = s.db.rows("SELECT * FROM clip")[0]
        assert Path(row["wav_path"]).read_bytes()[44:] == PCM

    asyncio.run(case())


def test_no_progress_preserves_pcm(tmp_path):
    async def case():
        s = make(tmp_path, Board())
        row = message(s)
        s.loss["down"] = 1
        s.ack_timeout = .005
        assert not await s.drain_one()
        assert s.db.rows("SELECT state FROM message")[0]["state"] == FAILED
        assert Path(row["pcm_path"]).read_bytes() == PCM

    asyncio.run(case())


def test_incomplete_inbox_never_marks_messages_deleted(tmp_path):
    async def case():
        b = Board()
        s = make(tmp_path, b)
        row = message(s)
        s.db.message_state(KEY, row["msg_id"], SENT)
        await s.cmd(Op.PING)
        original = b.emit

        def skip_item(kind, *args, **kwargs):
            if kind == Kind.INBOX_ITEM:
                b.seq += 1
            else:
                original(kind, *args, **kwargs)

        b.remote = {row["msg_id"]: 2}
        b.emit = skip_item
        with pytest.raises(ConnectionError):
            await s.inbox()
        assert s.db.rows("SELECT state FROM message")[0]["state"] == SENT

    asyncio.run(case())
