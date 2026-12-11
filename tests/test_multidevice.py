import asyncio
import struct
import time

import pytest
from PySide6.QtWidgets import QApplication

from app import ble
from app.connection import AudioGate, DeviceConnection
from app.link import Link
from app.protocol import Kind, Op, crc32
from app.session import Session
from app.storage import COMPLETE, SENT, Store
from app.worker import Worker
from test_session import Board, PCM

KEY_A = "aa" * 16
KEY_B = "bb" * 16
KEY_C = "cc" * 16
ADDR_A = "AA:00:00:00:00:01"
ADDR_B = "BB:00:00:00:00:02"
ADDR_C = "CC:00:00:00:00:03"


class MultiBoard(Board):
    """支持 READ_BATTERY 三种状态、慢速传输与指定命令超时的模拟挂坠。"""

    def __init__(self, device_id, disconnected, *, battery_mv=3920, battery_status=0,
                 timeout_ops=(), slow_audio=0.0):
        super().__init__()
        self.client = self
        self.device_id = device_id
        self.disconnected = disconnected
        self.battery_mv = battery_mv
        self.battery_status = battery_status
        self.timeout_ops = set(timeout_ops)
        self.slow_audio = slow_audio
        self.tx_ids = []

    async def info(self, version):
        return dict(
            protocol=2, device_id=self.device_id, fw="0.2.0", rx_audio=True,
            inbox={"capacity_bytes": 960000, "max_msgs": 8},
        )

    async def disconnect(self):
        self.disconnected.set()

    async def write_control(self, frame):
        ver, op, tx, obj, a, b, c = struct.unpack("<BBHIIII", frame)
        self.tx_ids.append(tx)
        if op in self.timeout_ops:
            self.frames.append(frame)
            return
        if op == Op.READ_BATTERY:
            self.frames.append(frame)
            self.emit(Kind.RESULT, tx, op, self.battery_mv, self.battery_status)
            return
        if op == Op.MSG_BEGIN and self.slow_audio:
            await asyncio.sleep(self.slow_audio)
        await super().write_control(frame)

    async def write_audio(self, packet):
        if self.slow_audio:
            await asyncio.sleep(self.slow_audio)
        await super().write_audio(packet)


def _wait_sync(predicate, timeout=8.0):
    app = QApplication.instance()
    deadline = time.monotonic() + timeout
    while not predicate():
        assert time.monotonic() < deadline
        if app is not None:
            app.processEvents()
        time.sleep(0.02)


def _db_rows(worker, sql, *args):
    async def _q():
        return worker.db.rows(sql, *args)
    return asyncio.run_coroutine_threadsafe(_q(), worker.loop).result(timeout=5)


def test_read_battery_three_statuses(tmp_path):
    """READ_BATTERY 覆盖 OK / UNSUPPORTED(13) / IO_ERROR(10) 带超范围读数。"""
    async def scenario():
        db = Store(tmp_path)
        db.register(dict(protocol=2, device_id=KEY_A, fw="0.2.0", rx_audio=True,
                         inbox={"capacity_bytes": 960000, "max_msgs": 8}), ADDR_A, "LuckyLink-AAAA")
        board = MultiBoard(KEY_A, asyncio.Event(), battery_mv=3950, battery_status=0)
        s = Session(board, db, KEY_A, 2, lambda *_: None, lambda *_: None, lambda: None)
        await board.subscribe(s.link.notification, s.audio)
        s.status["bits"] = 1  # 空闲

        # 1) OK
        res_ok = await s.read_battery()
        assert res_ok["ok"] is True
        assert res_ok["status"] == 0
        assert res_ok["mv"] == 3950
        assert res_ok["main_state"] == "空闲"
        assert db.device(KEY_A)["last_battery_mv"] == 3950

        # 2) UNSUPPORTED (13)
        board.battery_status = 13
        board.battery_mv = 0
        res_unsup = await s.read_battery()
        assert res_unsup["ok"] is False
        assert res_unsup["status"] == 13
        assert res_unsup["mv"] == 0

        # 3) IO_ERROR (10) 带超范围读数
        board.battery_status = 10
        board.battery_mv = 4820
        res_io = await s.read_battery()
        assert res_io["ok"] is False
        assert res_io["status"] == 10
        assert res_io["mv"] == 4820

        db.db.close()

    asyncio.run(scenario())


def test_multi_device_isolation_and_batch_timeout(tmp_path, monkeypatch):
    """2～3 台挂坠并发在线：
    1) 一台断线重连时，另一台的 clip 下载和留言下发不中断；
    2) 各台 tx_id 和 msg_id 互不干扰；
    3) 批量命令中一台超时，其他台照样返回结果；
    4) 连接上限超限时拒绝。
    """
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    _app = QApplication.instance() or QApplication([])
    monkeypatch.setattr(DeviceConnection, "BACKOFF", (0.15, 0.15, 0.15, 0.15))
    monkeypatch.setattr(Link, "timeout", 0.15)

    meta = {
        ADDR_A: dict(id=KEY_A, name="LuckyLink-AAAA", mv=4010, status=0, clip=True, timeout_ops=()),
        ADDR_B: dict(id=KEY_B, name="LuckyLink-BBBB", mv=3880, status=0, clip=False, timeout_ops=()),
        ADDR_C: dict(id=KEY_C, name="LuckyLink-CCCC", mv=0, status=13, clip=False, timeout_ops=(Op.PING,)),
    }
    created: dict[str, list[MultiBoard]] = {ADDR_A: [], ADDR_B: [], ADDR_C: []}

    class Factory(MultiBoard):
        def __init__(self, device, disconnected):
            cfg = meta[device]
            super().__init__(
                cfg["id"], disconnected,
                battery_mv=cfg["mv"], battery_status=cfg["status"],
                timeout_ops=cfg["timeout_ops"],
            )
            if cfg["clip"] and not created[device]:
                self.has_clip = True
            created[device].append(self)

    async def fake_scan():
        return {addr: (addr, cfg["name"]) for addr, cfg in meta.items()}

    monkeypatch.setattr(ble, "scan", fake_scan)
    monkeypatch.setattr(ble, "BleTransport", Factory)

    worker = Worker(tmp_path)
    bat_results = []
    batch_results = []
    worker.battery_batch.connect(bat_results.append)
    worker.batch_result.connect(lambda title, res: batch_results.append((title, res)))

    try:
        worker.call("scan").result(timeout=5)
        worker.call("connect", ADDR_A).result(timeout=5)
        worker.call("connect", ADDR_B).result(timeout=5)
        worker.call("connect", ADDR_C).result(timeout=5)

        _wait_sync(lambda: all(worker.conns.get(k) and worker.conns[k].ready for k in (KEY_A, KEY_B, KEY_C)))

        # 各台 tx_id 均从 1 独立开始
        for addr in (ADDR_A, ADDR_B, ADDR_C):
            assert created[addr][0].tx_ids[0] == 1

        # A 的 clip 自动下载完成
        _wait_sync(lambda: any(
            r["state"] == COMPLETE for r in _db_rows(worker, "SELECT state FROM clip WHERE device_id=?", KEY_A)
        ))

        # 给 B 下发留言，同时把 A 断线让 A 自动重连 -> B 的下发不中断
        fut_msg_b = asyncio.run_coroutine_threadsafe(
            _enqueue_and_wake(worker, KEY_B, PCM), worker.loop
        )
        msg_id_b = fut_msg_b.result(timeout=5)
        worker.loop.call_soon_threadsafe(created[ADDR_A][0].disconnected.set)

        _wait_sync(lambda: any(
            r["msg_id"] == msg_id_b and r["state"] == SENT
            for r in _db_rows(worker, "SELECT msg_id, state FROM message WHERE device_id=?", KEY_B)
        ))
        # A 断线后已自动重连恢复就绪，B 仍保持第一次连接未中断
        _wait_sync(lambda: len(created[ADDR_A]) >= 2 and worker.conns[KEY_A].ready)
        assert len(created[ADDR_B]) == 1

        # 分别给 A 和 B 分配留言编号，各自独立递增互不干扰
        id_a = asyncio.run_coroutine_threadsafe(_enqueue_and_wake(worker, KEY_A, PCM), worker.loop).result(timeout=5)
        id_b2 = asyncio.run_coroutine_threadsafe(_enqueue_and_wake(worker, KEY_B, PCM), worker.loop).result(timeout=5)
        assert id_b2 > msg_id_b
        assert _db_rows(worker, "SELECT count(*) n FROM message WHERE device_id=?", KEY_A)[0]["n"] >= 1
        assert _db_rows(worker, "SELECT count(*) n FROM message WHERE device_id=?", KEY_B)[0]["n"] >= 2

        # 批量读取电压：A/B 返回 OK mV，C 返回 UNSUPPORTED(13)，互不影响
        worker.call("batch_battery", [KEY_A, KEY_B, KEY_C]).result(timeout=5)
        _wait_sync(lambda: len(bat_results) == 1)
        by_id = {r["device_id"]: r for r in bat_results[0]}
        assert by_id[KEY_A]["ok"] and by_id[KEY_A]["mv"] == 4010
        assert by_id[KEY_B]["ok"] and by_id[KEY_B]["mv"] == 3880
        assert not by_id[KEY_C]["ok"] and by_id[KEY_C]["status_code"] == 13

        # 批量 PING：C 超时，A 和 B 照常返回 OK
        worker.call("batch_ping", [KEY_A, KEY_B, KEY_C]).result(timeout=8)
        _wait_sync(lambda: any(t == "PING" for t, _ in batch_results))
        ping_res = next(r for t, r in batch_results if t == "PING")
        ping_by_id = {r["device_id"]: r for r in ping_res}
        assert ping_by_id[KEY_A]["ok"] is True
        assert ping_by_id[KEY_B]["ok"] is True
        assert ping_by_id[KEY_C]["ok"] is False

        # 连接上限校验：设 max_connections=3 时再连第 4 台被拒绝
        worker.call("settings", 8, 0, 0, 3, 2, 0).result(timeout=5)
        worker.conns["DD:00:00:00:00:04"] = DeviceConnection(worker, "DD:00:00:00:00:04", name="LuckyLink-DDDD")
        with pytest.raises(ValueError, match="最大同时连接数上限"):
            worker.call("connect", "DD:00:00:00:00:04").result(timeout=5)
    finally:
        worker.close()


async def _enqueue_and_wake(worker, key, pcm):
    conn = worker.conns[key]
    return worker.queue_pcm(conn, pcm)


def test_audio_gate_limits_concurrent_transfers():
    """验证“最多 N 台同时传音频”的排队生效，且小命令不受阻塞。"""
    async def scenario():
        gate = AudioGate(limit=2)
        in_flight = 0
        peak = 0
        waited = []

        async def transfer(name):
            nonlocal in_flight, peak
            async with gate.acquire(on_wait=lambda w: waited.append((name, w))):
                in_flight += 1
                peak = max(peak, in_flight)
                await asyncio.sleep(0.06)
                in_flight -= 1

        await asyncio.gather(transfer("A"), transfer("B"), transfer("C"))
        assert peak == 2
        assert any(w is True for _, w in waited)
        assert any(w is False for _, w in waited)

    asyncio.run(scenario())


def test_factory_reset_stops_only_that_device(tmp_path, monkeypatch):
    """挂坠 A 收到 FACTORY_RESET (0x90) 后停止自动重连并提示删配对，挂坠 B 完全不受影响。"""
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    _app = QApplication.instance() or QApplication([])
    monkeypatch.setattr(DeviceConnection, "BACKOFF", (0.1, 0.1, 0.1, 0.1))

    meta = {
        ADDR_A: dict(id=KEY_A, name="LuckyLink-AAAA"),
        ADDR_B: dict(id=KEY_B, name="LuckyLink-BBBB"),
    }
    created: dict[str, list[MultiBoard]] = {ADDR_A: [], ADDR_B: []}

    class Factory(MultiBoard):
        def __init__(self, device, disconnected):
            super().__init__(meta[device]["id"], disconnected)
            created[device].append(self)

    async def fake_scan():
        return {addr: (addr, cfg["name"]) for addr, cfg in meta.items()}

    monkeypatch.setattr(ble, "scan", fake_scan)
    monkeypatch.setattr(ble, "BleTransport", Factory)

    worker = Worker(tmp_path)
    problems = []
    worker.problem.connect(lambda key, text: problems.append((key, text)))
    try:
        worker.call("scan").result(timeout=5)
        worker.call("connect", ADDR_A).result(timeout=5)
        worker.call("connect", ADDR_B).result(timeout=5)
        _wait_sync(lambda: worker.conns.get(KEY_A) and worker.conns[KEY_A].ready
                   and worker.conns.get(KEY_B) and worker.conns[KEY_B].ready)

        # 挂坠 A 发送 FACTORY_RESET (0x90)
        worker.loop.call_soon_threadsafe(created[ADDR_A][0].emit, Kind.FACTORY_RESET, 0, 0, 0)
        _wait_sync(lambda: worker.conns[KEY_A].phase == "已断开")
        _wait_sync(lambda: any(k == KEY_A and "恢复出厂" in t and "删配对" in t for k, t in problems))

        # 确认 A 不会自动重连，且 B 仍然保持原连接就绪并能正常读电压
        time.sleep(0.25)
        assert len(created[ADDR_A]) == 1
        assert worker.conns[KEY_B].ready and len(created[ADDR_B]) == 1
        worker.call("read_battery", KEY_B).result(timeout=5)
        assert worker.conns[KEY_B].battery.get("ok") is True
    finally:
        worker.close()


def test_factory_sleep_single_and_batch(tmp_path, monkeypatch):
    """验证出货睡眠（TEST_MODE 1 -> 2）单台与批量：发送正确帧、停止重连、不影响未选中挂坠。"""
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    _app = QApplication.instance() or QApplication([])
    monkeypatch.setattr(DeviceConnection, "BACKOFF", (0.1, 0.1, 0.1, 0.1))

    meta = {
        ADDR_A: dict(id=KEY_A, name="LuckyLink-AAAA"),
        ADDR_B: dict(id=KEY_B, name="LuckyLink-BBBB"),
    }
    created: dict[str, list[MultiBoard]] = {ADDR_A: [], ADDR_B: []}

    class Factory(MultiBoard):
        def __init__(self, device, disconnected):
            super().__init__(meta[device]["id"], disconnected)
            created[device].append(self)

    async def fake_scan():
        return {addr: (addr, cfg["name"]) for addr, cfg in meta.items()}

    unpaired = []

    class DummyClient:
        def __init__(self, addr):
            self.addr = addr

        async def unpair(self):
            unpaired.append(self.addr)

    monkeypatch.setattr(ble, "scan", fake_scan)
    monkeypatch.setattr(ble, "BleTransport", Factory)
    import app.worker as worker_mod
    monkeypatch.setattr(worker_mod, "BleakClient", DummyClient)

    worker = Worker(tmp_path)
    batch_results = []
    worker.batch_result.connect(lambda title, res: batch_results.append((title, res)))
    try:
        worker.call("scan").result(timeout=5)
        worker.call("connect", ADDR_A).result(timeout=5)
        worker.call("connect", ADDR_B).result(timeout=5)
        _wait_sync(lambda: worker.conns.get(KEY_A) and worker.conns[KEY_A].ready
                   and worker.conns.get(KEY_B) and worker.conns[KEY_B].ready)

        # 对 A 执行单台恢复出厂并睡眠，B 保持在线不受影响
        worker.call("factory_sleep", KEY_A).result(timeout=5)
        _wait_sync(lambda: worker.conns[KEY_A].phase == "已断开")
        test_modes_a = [
            struct.unpack("<BBHIIII", f)[4]
            for f in created[ADDR_A][0].frames if f[1] == Op.TEST_MODE
        ]
        assert test_modes_a == [1, 2]
        assert ADDR_A in unpaired
        time.sleep(0.2)
        assert len(created[ADDR_A]) == 1  # 不再重连
        assert worker.conns[KEY_B].ready

        # 对 B 执行批量恢复出厂并睡眠
        worker.call("batch_factory_sleep", [KEY_B]).result(timeout=5)
        _wait_sync(lambda: worker.conns[KEY_B].phase == "已断开")
        _wait_sync(lambda: any("睡眠" in t for t, _ in batch_results))
        assert ADDR_B in unpaired
    finally:
        worker.close()


