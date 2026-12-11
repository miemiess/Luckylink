import struct
import time

from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication, QMessageBox

from app import ble
from app.connection import DeviceConnection
from app.protocol import Kind, Op
from app.ui import Window
from app.worker import Worker
from test_session import Board, KEY


def test_window_scan_connect_reconnect_and_offline_queue(tmp_path, monkeypatch):
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    app = QApplication.instance() or QApplication([])
    address = "11:22:33:44:55:66"
    connections = []

    class TestTransport(Board):
        def __init__(self, device, disconnected):
            super().__init__()
            self.client = self
            self.disconnected = disconnected
            self.remote = {9: 1, 3: 1}
            self.battery_mv = 3950
            self.battery_status = 0
            connections.append(self)

        async def info(self, version):
            return dict(protocol=2, device_id=KEY, fw="test", rx_audio=True,
                        inbox={"capacity_bytes": 960000, "max_msgs": 8})

        async def write_control(self, frame):
            ver, op, tx, obj, a, b, c = struct.unpack("<BBHIIII", frame)
            if op == Op.READ_BATTERY:
                self.frames.append(frame)
                self.emit(Kind.RESULT, tx, op, self.battery_mv, self.battery_status)
                return
            await super().write_control(frame)

        async def disconnect(self):
            self.disconnected.set()

    async def scan():
        return {address: (address, "LuckyLink-CAFE")}

    monkeypatch.setattr(ble, "scan", scan)
    monkeypatch.setattr(ble, "BleTransport", TestTransport)
    monkeypatch.setattr(DeviceConnection, "BACKOFF", (0.2, 0.2, 0.2, 0.2))
    worker = Worker(tmp_path)
    window = Window(worker)

    def wait_until(predicate):
        deadline = time.monotonic() + 8
        while not predicate():
            assert time.monotonic() < deadline, (window.phase.text(), window.console.toPlainText())
            QTest.qWait(20)
            app.processEvents()

    try:
        wait_until(lambda: window.snap.get("phase") == "未连接")
        window.scan.click()
        wait_until(lambda: window.device_table.rowCount() == 1 and window.device_table.cellWidget(0, 9) is not None)
        assert "未读取" in window.metrics.text()
        assert "0 V" not in window.metrics.text()

        # 点击行内“连接”按钮
        window.device_table.cellWidget(0, 9).click()
        wait_until(lambda: window.snap.get("ready"))
        assert window.refresh.isEnabled() and window.greet.isEnabled()
        assert [row[0] for row in window.playlist.values] == [9, 3]
        assert "未读取" in window.metrics.text()

        # 点击设备栏“读取电压”按钮
        window.read_battery_btn.click()
        wait_until(lambda: "3.95 V" in window.metrics.text())
        assert "空闲" in window.metrics.text()

        # 播放列表调序
        window.playlist.selectRow(0)
        assert not window.move_up.isEnabled() and window.move_down.isEnabled()
        window.move_down.click()
        wait_until(lambda: [row[0] for row in window.playlist.values] == [3, 9])
        assert "版本 2" in window.space.text()

        # 功能测试窗口：RGB + BatteryTest
        rgb = window.tests.sections["rgb"]
        bat = window.tests.sections["battery"]
        assert rgb.start.isEnabled() and rgb.stop.isEnabled() and bat.read_btn.isEnabled()
        window.tests_btn.click()
        assert window.tests.isVisible()

        bat.read_btn.click()
        wait_until(lambda: "3950 mV" in bat.result.text() and "OK(0)" in bat.result.text())

        def rgb_frames():
            return [struct.unpack("<BBHIIII", f)[4:6] for f in connections[0].frames if f[1] == Op.RGB_TEST]

        rgb.start.click()
        wait_until(lambda: rgb_frames() == [(1, 3000)] and "已开始" in rgb.result.text())
        assert "一圈 3000 ms" in rgb.result.text()
        rgb.period.setValue(1500)
        rgb.start.click()
        wait_until(lambda: rgb_frames()[-1:] == [(1, 1500)] and "1500 ms" in rgb.result.text())
        rgb.stop.click()
        wait_until(lambda: rgb_frames()[-1:] == [(0, 0)] and "已停止" in rgb.result.text())
        worker.call("rgb_test", window.current_key, True, 100)
        wait_until(lambda: "500～60000" in rgb.result.text())
        assert len(rgb_frames()) == 3

        # 模拟意外断线自动重连
        worker.loop.call_soon_threadsafe(connections[0].disconnected.set)
        wait_until(lambda: window.snap.get("phase") == "重连中")
        wait_until(lambda: len(connections) == 2 and window.snap["ready"])

        # 点击行内“断开”按钮（手动断开不再重连）
        window.device_table.cellWidget(0, 9).click()
        wait_until(lambda: window.snap.get("phase") == "已断开")
        assert not window.refresh.isEnabled()
        assert not rgb.start.isEnabled() and not rgb.period.isEnabled()

        # 离线打个招呼，重连后发送并收到确认结果
        window.greet.click()
        wait_until(lambda: window.app_hellos.rowCount() == 1)
        assert window.app_hellos.item(0, 2).text() == "排队"
        window.device_table.cellWidget(0, 9).click()
        wait_until(lambda: window.app_hellos.item(0, 2).text() == "待确认")
        board = connections[-1]
        worker.loop.call_soon_threadsafe(board.emit, Kind.APP_HELLO_RESULT, 1, 0, 120)
        wait_until(lambda: window.app_hellos.item(0, 2).text() == "对方已看到你的问候")
        assert window.app_hellos.item(0, 3).text() == "120 秒"
        assert window.snap["ready"]

        # 清空当前挂坠播放列表
        monkeypatch.setattr(QMessageBox, "question", lambda *args: QMessageBox.StandardButton.Yes)
        window.clear_list.trigger()
        wait_until(lambda: window.playlist.rowCount() == 0)
        assert all(row["state"] == "已删除" for row in window.snap["message"])
    finally:
        window.close()
        worker.close()
