"""设备二维码窗口：按 BLE 读到的 INFO.device_id 生成并预览配对二维码标签。

挂坠通过蓝牙连接过一次（读取 INFO.device_id 并写入本地数据库）后，即使当前已断开，
也可以在列表中选中单台生成或点击「全部生成」，标签保存到 `data/labels/LuckyLink-<device_id>.png`。
"""
from pathlib import Path

from PySide6.QtCore import QSignalBlocker, Qt, QUrl
from PySide6.QtGui import QDesktopServices, QFont, QGuiApplication, QPixmap
from PySide6.QtWidgets import (
    QComboBox, QDialog, QHBoxLayout, QLabel, QLineEdit, QPushButton, QVBoxLayout,
)

from .device_qr import INSTALL_COMMAND, ble_name, label_name, save_all_qr, save_qr

PREVIEW_PX = 240


class DeviceQr(QDialog):
    def __init__(self, parent, label_dir):
        super().__init__(parent)
        self.label_dir = Path(label_dir)
        self.known_devices = []     # [{"device_id": ..., "name": ..., "phase": ...}, ...]
        self.setWindowTitle("设备二维码")
        self.setModal(False)
        self.setFixedWidth(480)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(20, 16, 20, 16)
        layout.setSpacing(10)

        note = QLabel("使用蓝牙读取并保存在本地的 INFO.device_id 生成标签（断开后也可用；设备 ID 恢复出厂不变）。")
        note.setWordWrap(True)
        note.setStyleSheet("color: #516674; font-size: 12px;")
        layout.addWidget(note)

        row = QHBoxLayout()
        row.addWidget(QLabel("挂坠"))
        self.device_combo = QComboBox()
        self.device_combo.setMinimumWidth(260)
        self.device_combo.currentIndexChanged.connect(self._on_device_changed)
        row.addWidget(self.device_combo, 1)
        layout.addLayout(row)

        btn_row = QHBoxLayout()
        self.generate_btn = QPushButton("生成二维码")
        self.generate_btn.setProperty("primary", True)
        self.generate_btn.clicked.connect(self.generate_current)
        btn_row.addWidget(self.generate_btn, 1)
        self.generate_all_btn = QPushButton("全部生成")
        self.generate_all_btn.clicked.connect(self.generate_all)
        btn_row.addWidget(self.generate_all_btn)
        layout.addLayout(btn_row)

        self.preview = QLabel("选择已知挂坠后点击「生成二维码」")
        self.preview.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.preview.setFixedSize(PREVIEW_PX, PREVIEW_PX)
        self.preview.setStyleSheet("background: white; border: 1px solid #cbd5e1; color: #475569;")
        layout.addWidget(self.preview, 0, Qt.AlignmentFlag.AlignHCenter)

        uid_row = QHBoxLayout()
        uid_row.addWidget(QLabel("设备 ID"))
        self.uid = QLineEdit()
        self.uid.setReadOnly(True)
        self.uid.setFont(QFont("Consolas", 10))
        uid_row.addWidget(self.uid, 1)
        self.copy_btn = QPushButton("复制")
        self.copy_btn.clicked.connect(lambda: QGuiApplication.clipboard().setText(self.uid.text()))
        uid_row.addWidget(self.copy_btn)
        layout.addLayout(uid_row)

        self.ble_name = QLabel("")
        layout.addWidget(self.ble_name)

        self.folder_btn = QPushButton("打开标签目录")
        self.folder_btn.clicked.connect(self._open_folder)
        layout.addWidget(self.folder_btn)

        self.status = QLabel("")
        self.status.setWordWrap(True)
        self.status.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        layout.addWidget(self.status)

        self.update_devices([])

    def update_devices(self, summaries, preferred_id=""):
        """同步所有已知 INFO.device_id 的挂坠（含已断开的历史设备）。"""
        known = []
        seen = set()
        for item in summaries:
            ident = item.get("device_id") or ""
            if ident and ident not in seen:
                seen.add(ident)
                known.append(dict(
                    device_id=ident,
                    name=item.get("name") or ble_name(ident),
                    phase=item.get("phase") or "已断开",
                ))
        self.known_devices = known
        current = self.device_combo.currentData() or preferred_id
        with QSignalBlocker(self.device_combo):
            self.device_combo.clear()
            for dev in known:
                label = f"{dev['name']}  [{dev['device_id'][-4:].upper()}]  ·  {dev['phase']}"
                self.device_combo.addItem(label, dev["device_id"])
            idx = self.device_combo.findData(current)
            if idx < 0 and preferred_id:
                idx = self.device_combo.findData(preferred_id)
            if idx < 0 and known:
                idx = 0
            self.device_combo.setCurrentIndex(idx)
        self._on_device_changed()

    def select_device(self, device_id):
        if not device_id:
            return
        idx = self.device_combo.findData(device_id)
        if idx >= 0:
            self.device_combo.setCurrentIndex(idx)

    def _on_device_changed(self):
        ident = self.device_combo.currentData() or ""
        if not ident:
            self.uid.clear()
            self.ble_name.setText("")
            self.preview.clear()
            self.preview.setText("暂无已知设备 ID")
            self.status.setText("请先通过蓝牙连接挂坠一次（读取 INFO.device_id），断开后也可在此生成标签。")
            self._update_buttons()
            return
        self.uid.setText(ident)
        self.ble_name.setText(f"蓝牙名称：{ble_name(ident)}")
        existing = self.label_dir / label_name(ident)
        if existing.is_file():
            self._show_pixmap(existing)
            self.status.setText(f"已有标签 {existing.name}（可重新生成覆盖）")
            self.status.setToolTip(str(existing))
        else:
            self.preview.clear()
            self.preview.setText("点击「生成二维码」生成标签")
            self.status.setText(f"将保存到 {self.label_dir / label_name(ident)}")
            self.status.setToolTip(str(self.label_dir))
        self._update_buttons()

    def _show_pixmap(self, path: Path):
        pixmap = QPixmap(str(path))
        if pixmap.isNull():
            self.preview.setText("PNG 已保存，可在标签目录查看")
        else:
            self.preview.setPixmap(pixmap.scaled(
                PREVIEW_PX - 10, PREVIEW_PX - 10, Qt.AspectRatioMode.KeepAspectRatio,
                Qt.TransformationMode.FastTransformation,
            ))

    def generate_current(self):
        ident = self.device_combo.currentData() or ""
        if not ident:
            return
        try:
            path = save_qr(ident, self.label_dir)
        except ImportError:
            self.status.setText(f"缺少依赖，请在上位机环境里执行：{INSTALL_COMMAND}")
            return
        except Exception as error:
            self.status.setText(f"生成失败：{error}")
            return
        self._show_pixmap(path)
        self.status.setText(f"已保存 {path.name}")
        self.status.setToolTip(str(path))
        self._update_buttons()

    def generate_all(self):
        ids = [d["device_id"] for d in self.known_devices]
        if not ids:
            return
        try:
            paths = save_all_qr(ids, self.label_dir)
        except ImportError:
            self.status.setText(f"缺少依赖，请在上位机环境里执行：{INSTALL_COMMAND}")
            return
        except Exception as error:
            self.status.setText(f"批量生成失败：{error}")
            return
        current = self.device_combo.currentData() or ""
        if current:
            existing = self.label_dir / label_name(current)
            if existing.is_file():
                self._show_pixmap(existing)
        self.status.setText(f"已为全部 {len(paths)} 台已知挂坠生成标签，保存在 labels 目录。")
        self.status.setToolTip(str(self.label_dir))
        self._update_buttons()

    def _open_folder(self):
        self.label_dir.mkdir(parents=True, exist_ok=True)
        QDesktopServices.openUrl(QUrl.fromLocalFile(str(self.label_dir)))

    def _update_buttons(self):
        has_dev = bool(self.device_combo.currentData())
        self.generate_btn.setEnabled(has_dev)
        self.generate_all_btn.setEnabled(len(self.known_devices) > 0)
        self.copy_btn.setEnabled(bool(self.uid.text()))
        self.folder_btn.setEnabled(self.label_dir.is_dir())
