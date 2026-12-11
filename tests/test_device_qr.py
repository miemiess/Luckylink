import time

import pytest
from PySide6.QtWidgets import QApplication

from app import device_qr, qr_window
from app.device_qr import label_name, qr_payload, read_device_id, save_qr
from app.qr_window import DeviceQr

UID = "0123456789abcdef0123456789abcdef"


class FakeSerial:
    """模拟挂坠调试串口：先吐一些日志，收到 uid 后回 LUCKYLINK_UID=…"""

    def __init__(self, reply=True, **kwargs):
        self.reply = reply
        self.buffer = b"I (123) app: boot\r\npartial-line-without-newline"
        self.written = []

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False

    def reset_input_buffer(self):
        pass

    def write(self, data):
        self.written.append(data)
        if self.reply:
            self.buffer += b"\r\nuid\r\nLUCKYLINK_UID=" + UID.encode() + b"\r\n"

    def read(self, size):
        data, self.buffer = self.buffer[:size], self.buffer[size:]
        return data


def test_payload_and_label_name():
    assert qr_payload(UID) == f"luckylink://pair?v=1&id={UID}"
    assert label_name(UID) == f"LuckyLink-{UID}.png"


def test_read_device_id_parses_reply_and_keeps_control_lines_low():
    made = []

    def factory(**kwargs):
        made.append(FakeSerial(**kwargs))
        return made[-1]

    assert read_device_id("COM9", serial_factory=factory) == UID
    port = made[0]
    assert port.written[0] == b"uid\r"
    assert port.dtr is False and port.rts is False and port.port == "COM9"


def test_read_device_id_times_out_without_reply():
    with pytest.raises(RuntimeError, match="没有返回 UID"):
        read_device_id("COM9", timeout_s=0.3, serial_factory=lambda **kw: FakeSerial(reply=False))


def test_save_qr_writes_png(tmp_path):
    path = save_qr(UID, tmp_path / "labels")
    assert path.name == label_name(UID)
    assert path.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n"
    assert not list(path.parent.glob("*.tmp"))


def test_window_reads_and_previews(tmp_path, monkeypatch):
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    app = QApplication.instance() or QApplication([])
    monkeypatch.setattr(qr_window, "list_device_ports", lambda: ["COM9"])
    monkeypatch.setattr(qr_window, "read_device_id", lambda port: UID)
    dialog = DeviceQr(None, tmp_path / "labels")
    assert dialog.port.currentText() == "COM9"
    assert dialog.generate_btn.isEnabled()
    dialog.generate()
    deadline = time.monotonic() + 5
    while dialog.busy and time.monotonic() < deadline:
        app.processEvents()
        time.sleep(0.01)
    assert not dialog.busy
    assert dialog.uid.text() == UID
    assert dialog.ble_name.text().endswith("LuckyLink-CDEF")
    assert not dialog.preview.pixmap().isNull()
    assert (tmp_path / "labels" / label_name(UID)).is_file()


def test_window_without_ports_disables_generate(tmp_path, monkeypatch):
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    QApplication.instance() or QApplication([])
    monkeypatch.setattr(qr_window, "list_device_ports", lambda: [])
    dialog = DeviceQr(None, tmp_path / "labels")
    assert not dialog.generate_btn.isEnabled()
    assert "没有找到挂坠串口" in dialog.status.text()
    assert device_qr.USB_SERIAL_JTAG_ID == (0x303A, 0x1001)
