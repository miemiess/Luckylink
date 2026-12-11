import pytest
from PySide6.QtWidgets import QApplication

from app.device_qr import ble_name, label_name, qr_payload, save_all_qr, save_qr
from app.qr_window import DeviceQr

UID_1 = "0123456789abcdef0123456789abcdef"
UID_2 = "fedcba9876543210fedcba9876543210"


def test_payload_label_and_ble_name():
    assert qr_payload(UID_1) == f"luckylink://pair?v=1&id={UID_1}"
    assert label_name(UID_1) == f"LuckyLink-{UID_1}.png"
    assert ble_name(UID_1) == "LuckyLink-CDEF"
    with pytest.raises(ValueError):
        qr_payload("not-a-valid-uid")


def test_save_qr_and_save_all(tmp_path):
    path = save_qr(UID_1, tmp_path / "labels")
    assert path.name == label_name(UID_1)
    assert path.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n"
    assert not list(path.parent.glob("*.tmp"))

    paths = save_all_qr([UID_1, UID_2, UID_1], tmp_path / "labels")
    assert [p.name for p in paths] == [label_name(UID_1), label_name(UID_2)]
    assert all(p.is_file() for p in paths)


def test_qr_window_single_and_batch_from_ble_devices(tmp_path, monkeypatch):
    monkeypatch.setenv("QT_QPA_PLATFORM", "offscreen")
    QApplication.instance() or QApplication([])
    dialog = DeviceQr(None, tmp_path / "labels")
    assert not dialog.generate_btn.isEnabled()
    assert not dialog.generate_all_btn.isEnabled()
    assert "INFO.device_id" in dialog.status.text()

    # 模拟蓝牙扫描到 1 台未读 INFO 的设备 + 2 台已知 device_id（其中 1 台已断开）
    summaries = [
        dict(key="AA:BB", device_id="", name="LuckyLink-0000", phase="扫描到"),
        dict(key=UID_1, device_id=UID_1, name="LuckyLink-CDEF", phase="就绪"),
        dict(key=UID_2, device_id=UID_2, name="LuckyLink-3210", phase="已断开"),
    ]
    dialog.update_devices(summaries, preferred_id=UID_2)
    assert dialog.device_combo.count() == 2
    assert dialog.uid.text() == UID_2
    assert dialog.ble_name.text() == "蓝牙名称：LuckyLink-3210"
    assert dialog.generate_btn.isEnabled() and dialog.generate_all_btn.isEnabled()

    # 单台生成并预览
    dialog.generate_current()
    assert (tmp_path / "labels" / label_name(UID_2)).is_file()
    assert not dialog.preview.pixmap().isNull()

    # 全部生成
    dialog.generate_all()
    assert (tmp_path / "labels" / label_name(UID_1)).is_file()
    assert (tmp_path / "labels" / label_name(UID_2)).is_file()
    assert "全部 2 台" in dialog.status.text()
