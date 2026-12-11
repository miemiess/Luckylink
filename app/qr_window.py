"""设备二维码窗口：经 Type-C 串口读挂坠设备 ID，生成并预览配对二维码标签。

串口读取在后台线程里进行（最长约 5 秒），结果通过 Qt 信号回到界面线程。与 BLE 无关，不影响已连接的挂坠。
"""
import threading
from pathlib import Path

from PySide6.QtCore import QObject, Qt, QUrl, Signal
from PySide6.QtGui import QDesktopServices, QFont, QGuiApplication, QPixmap
from PySide6.QtWidgets import (
    QComboBox, QDialog, QHBoxLayout, QLabel, QLineEdit, QPushButton, QVBoxLayout,
)

from .device_qr import INSTALL_COMMAND, list_device_ports, read_device_id, save_qr

PREVIEW_PX = 240


class _Relay(QObject):
    done = Signal(object)       # (device_id, Path) 或 Exception


class DeviceQr(QDialog):
    def __init__(self, parent, label_dir):
        super().__init__(parent)
        self.label_dir = Path(label_dir)
        self.busy = False
        self.relay = _Relay(self)
        self.relay.done.connect(self._on_done)
        self.setWindowTitle("设备二维码")
        self.setModal(False)
        self.setFixedWidth(460)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(20, 16, 20, 16)
        layout.setSpacing(10)

        row = QHBoxLayout()
        row.addWidget(QLabel("串口"))
        self.port = QComboBox()
        self.port.setMinimumWidth(180)
        self.port.currentIndexChanged.connect(self._clear)
        row.addWidget(self.port, 1)
        self.refresh_btn = QPushButton("刷新")
        self.refresh_btn.clicked.connect(self.refresh_ports)
        row.addWidget(self.refresh_btn)
        layout.addLayout(row)

        self.generate_btn = QPushButton("读取并生成二维码")
        self.generate_btn.setProperty("primary", True)
        self.generate_btn.clicked.connect(self.generate)
        layout.addWidget(self.generate_btn)

        self.preview = QLabel("读取后显示二维码")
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
        self.folder_btn.clicked.connect(
            lambda: QDesktopServices.openUrl(QUrl.fromLocalFile(str(self.label_dir))))
        layout.addWidget(self.folder_btn)

        self.status = QLabel("")
        self.status.setWordWrap(True)
        self.status.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        layout.addWidget(self.status)

        self._clear()
        self.refresh_ports()

    # ---------------- 串口 ----------------

    def refresh_ports(self):
        if self.busy:
            return
        current = self.port.currentText()
        try:
            ports = list_device_ports()
            message = "" if ports else "没有找到挂坠串口：用数据线插上挂坠的 Type-C 口（睡眠中的挂坠先按一下按键唤醒），再点「刷新」。"
        except ImportError:
            ports, message = [], f"缺少依赖，请在上位机环境里执行：{INSTALL_COMMAND}"
        except OSError as error:
            ports, message = [], f"读取串口列表失败：{error}"
        self.port.blockSignals(True)
        self.port.clear()
        self.port.addItems(ports)
        if current in ports:
            self.port.setCurrentText(current)
        self.port.blockSignals(False)
        self._clear()
        self.status.setText(message or "标签保存到上位机数据目录的 labels 文件夹（「打开标签目录」）。")
        self.status.setToolTip(str(self.label_dir))

    def generate(self):
        port = self.port.currentText()
        if not port or self.busy:
            return
        self._clear()
        self.busy = True
        self._update_buttons()
        self.status.setText(f"正在从 {port} 读取设备 ID…（串口不能被 idf.py monitor 等程序占用）")
        threading.Thread(target=self._read_and_save, args=(port,), daemon=True).start()

    def _read_and_save(self, port):
        try:
            device_id = read_device_id(port)
            self.relay.done.emit((device_id, save_qr(device_id, self.label_dir)))
        except Exception as error:      # 交回界面线程显示
            self.relay.done.emit(error)

    def _on_done(self, result):
        self.busy = False
        if isinstance(result, ImportError):
            self.status.setText(f"缺少依赖，请在上位机环境里执行：{INSTALL_COMMAND}")
        elif isinstance(result, Exception):
            self.status.setText(str(result))
        else:
            device_id, path = result
            self.uid.setText(device_id)
            self.ble_name.setText(f"蓝牙名称：LuckyLink-{device_id[-4:].upper()}")
            pixmap = QPixmap(str(path))
            if pixmap.isNull():
                self.preview.setText("PNG 已保存，可在标签目录查看")
            else:
                self.preview.setPixmap(pixmap.scaled(
                    PREVIEW_PX - 10, PREVIEW_PX - 10, Qt.AspectRatioMode.KeepAspectRatio,
                    Qt.TransformationMode.FastTransformation))
            self.status.setText(f"已保存 {path.name}")
            self.status.setToolTip(str(path))
        self._update_buttons()

    # ---------------- 界面状态 ----------------

    def _clear(self, *_):
        self.preview.clear()
        self.preview.setText("读取后显示二维码")
        self.uid.clear()
        self.ble_name.setText("")
        self._update_buttons()

    def _update_buttons(self):
        self.port.setEnabled(not self.busy)
        self.refresh_btn.setEnabled(not self.busy)
        self.generate_btn.setEnabled(not self.busy and bool(self.port.currentText()))
        self.copy_btn.setEnabled(bool(self.uid.text()))
        self.folder_btn.setEnabled(self.label_dir.is_dir())

    def closeEvent(self, event):
        if self.busy:               # 读取中不关窗口：后台线程最多约 5 秒
            self.status.setText("正在读取，请稍候…")
            event.ignore()
            return
        super().closeEvent(event)
