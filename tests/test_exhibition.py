import time

from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication

from app import ble
from app.connection import DeviceConnection
from app.protocol import Kind, Op
from app.ui import Window
from app.worker import Worker
from test_multidevice import ADDR_A, ADDR_B, KEY_A, KEY_B, MultiBoard


def test_exhibition_two_way_offline_family_sync(tmp_path, monkeypatch):
    """离机模拟：左（奶奶）⇄ 右（孩子）消息实时互通，镜像显示，状态同步，中英文切换。"""
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    QApplication.instance() or QApplication([])
    worker = Worker(tmp_path)
    window = Window(worker)
    try:
        window.exhibition_btn.click()
        ex = window.exhibition
        assert ex.isVisible()
        assert ex.phone_left.person_name() == "奶奶"
        assert ex.phone_right.person_name() == "孩子"
        # AppBar 显示对方的名字（符合 FamilyHome 逻辑）
        assert ex.phone_left.peer_title.text() == "孩子"
        assert ex.phone_right.peer_title.text() == "奶奶"

        # 左机（奶奶）发问候 -> 共享消息增加，右机（孩子）点“挂坠按确认”后双方同步变为 seen
        before = len(ex.shared_messages)
        ex.phone_left.hello_btn.click()
        assert len(ex.shared_messages) == before + 1
        assert ex.shared_messages[-1]["sender"] == "left"
        assert ex.shared_messages[-1]["state"] == "waiting"

        ex._on_sim_confirm("right")
        assert ex.shared_messages[-1]["state"] == "seen"

        # 右机（孩子）发送一条语音 -> 生成可播放 WAV，两边气泡均支持点击播放
        ex._on_talk_finished("right", 1.2, False)
        voice_msg = ex.shared_messages[-1]
        assert voice_msg["kind"] == "voice"
        assert voice_msg["wav_path"] and open(voice_msg["wav_path"], "rb").read(4) == b"RIFF"

        # 切换英文 -> Grandma / Child
        ex.toggle_language()
        assert ex.phone_left.person_name() == "Grandma"
        assert ex.phone_right.person_name() == "Child"
        assert ex.phone_left.peer_title.text() == "Child"
        assert ex.phone_right.peer_title.text() == "Grandma"

        # 隐藏/显示展台控制栏
        ex.set_chrome_visible(False)
        assert not ex.stage_bar.isVisible()
        assert ex.restore_btn.isVisible()
        ex.set_chrome_visible(True)
        assert ex.stage_bar.isVisible()
    finally:
        window.exhibition.close()
        window.close()
        worker.close()


def test_exhibition_dual_real_charms_two_way_relay(tmp_path, monkeypatch):
    """双真机互通：左连 Charm A（奶奶），右连 Charm B（孩子）：
    1) 右机（孩子）点打个招呼 -> 自动向 Charm A（奶奶挂坠）发送 APP_HELLO；
    2) Charm A（奶奶挂坠）按问候键发 HELLO -> 写入共享流并自动转发 APP_HELLO 给 Charm B（孩子挂坠）。
    """
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    app = QApplication.instance() or QApplication([])
    monkeypatch.setattr(DeviceConnection, "BACKOFF", (0.15, 0.15, 0.15, 0.15))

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
    window = Window(worker)

    def wait_until(pred, timeout=6.0):
        deadline = time.monotonic() + timeout
        while not pred():
            assert time.monotonic() < deadline
            QTest.qWait(20)
            app.processEvents()

    try:
        worker.call("scan").result(timeout=5)
        worker.call("connect", ADDR_A).result(timeout=5)
        worker.call("connect", ADDR_B).result(timeout=5)
        wait_until(lambda: worker.conns.get(KEY_A) and worker.conns[KEY_A].ready
                   and worker.conns.get(KEY_B) and worker.conns[KEY_B].ready
                   and len(window.summaries) == 2 and all(s["ready"] for s in window.summaries))

        window.exhibition_btn.click()
        ex = window.exhibition
        ex.phone_left.bind_key(KEY_A)
        ex.phone_right.bind_key(KEY_B)
        wait_until(lambda: "已连接" in ex.phone_left.chip.text() and "已连接" in ex.phone_right.chip.text())
        assert "%" in ex.phone_left.chip.text() and "%" in ex.phone_right.chip.text()

        # 1) 右机（孩子）点打个招呼 -> 发往 Charm A（奶奶）
        ex.phone_right.hello_btn.click()
        wait_until(lambda: any(f[1] == Op.APP_HELLO for f in created[ADDR_A][0].frames))
        assert not any(f[1] == Op.APP_HELLO for f in created[ADDR_B][0].frames)

        # 2) Charm A（奶奶挂坠）按按键 1 发 HELLO -> 进入互通流，并自动转发 APP_HELLO 给 Charm B（孩子挂坠）
        worker.loop.call_soon_threadsafe(created[ADDR_A][0].emit, Kind.HELLO, 88, 1000, 0)
        wait_until(lambda: any(m["id"] == f"hw_h_{KEY_A}_88" for m in ex.shared_messages))
        wait_until(lambda: any(f[1] == Op.APP_HELLO for f in created[ADDR_B][0].frames))
    finally:
        window.exhibition.close()
        window.close()
        worker.close()
