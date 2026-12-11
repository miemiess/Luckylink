import time

from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication

from app import ble
from app.connection import DeviceConnection
from app.protocol import Kind, Op
from app.ui import Window
from app.worker import Worker
from test_multidevice import ADDR_A, ADDR_B, KEY_A, KEY_B, MultiBoard


def test_exhibition_offline_simulation_and_language_toggle(tmp_path, monkeypatch):
    """离机模拟模式：不连接任何 Charm 也能双手机独立演示问候、确认、语音与中英文切换。"""
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    app = QApplication.instance() or QApplication([])
    worker = Worker(tmp_path)
    window = Window(worker)
    try:
        window.exhibition_btn.click()
        ex = window.exhibition
        assert ex.isVisible()
        assert ex.phone_left.bound_key == "" and ex.phone_right.bound_key == ""
        assert "Demo" in ex.phone_left.chip.text()

        # 左手机发送问候 -> 模拟老人确认；右手机模拟老人发来语音
        before_l = len(ex.phone_left.sim_items)
        ex.phone_left.hello_btn.click()
        assert len(ex.phone_left.sim_items) == before_l + 1
        assert ex.phone_left.sim_items[-1]["state"] == "waiting"
        ex.phone_left.sim_confirm_hello()
        assert ex.phone_left.sim_items[-1]["state"] == "seen"

        before_r = len(ex.phone_right.sim_items)
        ex.phone_right.sim_elder_voice()
        assert len(ex.phone_right.sim_items) == before_r + 1

        # 切换中文 & 隐藏/恢复控制栏
        ex.toggle_language()
        assert ex.phone_left.elder_lbl.text() == "奶奶"
        assert ex.phone_right.elder_lbl.text() == "爷爷"
        assert "打个招呼" in ex.phone_left.hello_btn.text()

        ex.set_chrome_visible(False)
        assert not ex.stage_bar.isVisible()
        assert ex.restore_btn.isVisible()
        ex.set_chrome_visible(True)
        assert ex.stage_bar.isVisible()
    finally:
        window.exhibition.close()
        window.close()
        worker.close()


def test_exhibition_dual_real_charms_realtime(tmp_path, monkeypatch):
    """双真实 Charm 模式：左机连 Charm A、右机连 Charm B，各自双向收发互不串扰。"""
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
        wait_until(lambda: "connected" in ex.phone_left.chip.text() and "connected" in ex.phone_right.chip.text())

        # 左手机发 APP_HELLO 给 Charm A
        ex.phone_left.hello_btn.click()
        wait_until(lambda: any(f[1] == Op.APP_HELLO for f in created[ADDR_A][0].frames))
        assert not any(f[1] == Op.APP_HELLO for f in created[ADDR_B][0].frames)

        # Charm B 按下问候键 -> 只出现在右手机
        worker.loop.call_soon_threadsafe(created[ADDR_B][0].emit, Kind.HELLO, 99, 1000, 0)
        wait_until(lambda: any(x["id"] == "h_99" for x in ex.phone_right._build_feed_items()))
        assert not any(x["id"] == "h_99" for x in ex.phone_left._build_feed_items())
    finally:
        window.exhibition.close()
        window.close()
        worker.close()
