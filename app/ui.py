import csv
import time
from collections import deque
from datetime import datetime
from pathlib import Path

from PySide6.QtCore import QSignalBlocker, Qt, QTimer, QUrl
from PySide6.QtGui import QColor, QDesktopServices, QFont
from PySide6.QtMultimedia import QAudioOutput, QMediaPlayer
from PySide6.QtWidgets import (
    QAbstractItemView, QCheckBox, QComboBox, QDialog, QDialogButtonBox,
    QFileDialog, QFormLayout, QGroupBox, QHBoxLayout, QHeaderView, QLabel,
    QLineEdit, QMainWindow, QMessageBox, QPlainTextEdit, QPushButton,
    QSpinBox, QSplitter, QTabWidget, QTableWidget, QTableWidgetItem,
    QVBoxLayout, QWidget,
)

from .function_tests import FunctionTests
from .production_window import ProductionTest
from .protocol import Op, main_state_name
from .storage import COMPLETE, FAILED, QUEUED


STYLE = """
QMainWindow, QDialog { background: #f4f6f8; color: #1c3041; }
QLabel, QCheckBox { color: #243c4d; }
QGroupBox { background: white; color: #243c4d; border: 1px solid #ced9df; border-radius: 7px;
            margin-top: 12px; padding: 10px 5px 4px; font-weight: 600; }
QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 5px; color: #243c4d; background: #f4f6f8; }
QGroupBox#uplink, QGroupBox#downlink { border-width: 2px; margin-top: 14px; padding-top: 16px; }
QGroupBox#uplink { border-color: #278478; }
QGroupBox#downlink { border-color: #4778a8; }
QGroupBox#uplink::title, QGroupBox#downlink::title { color: white; border-radius: 4px; padding: 2px 10px; }
QGroupBox#uplink::title { background: #14665d; }
QGroupBox#downlink::title { background: #315e8b; }
QPushButton, QComboBox, QLineEdit, QSpinBox { background: white; border: 1px solid #b9c8d0;
    border-radius: 4px; padding: 4px 8px; color: #193748; }
QPushButton:hover { background: #e6f2f1; border-color: #41938c; }
QPushButton:disabled, QComboBox:disabled { background: #f2f5f6; color: #88959c; border-color: #dfe5e8; }
QPushButton[primary="true"]:enabled { color: white; background: #096e68; border-color: #096e68; }
QTabWidget::pane { border: 1px solid #d8e0e4; background: white; }
QTabBar::tab { background: #edf2f4; color: #324959; padding: 6px 14px; }
QGroupBox#uplink QTabBar::tab:selected { background: #14665d; color: white; }
QGroupBox#downlink QTabBar::tab:selected { background: #315e8b; color: white; }
QTableWidget { background: white; color: #182d3b; alternate-background-color: #f2f6f8;
    border: 0; gridline-color: #e2e8eb; selection-background-color: #294e68; selection-color: white; }
QHeaderView::section { background: #edf2f4; border: 0; padding: 6px; color: #3e5563; }
QGroupBox#uplink QHeaderView::section { background: #d7ede8; color: #124d46; }
QGroupBox#downlink QHeaderView::section { background: #dfebf6; color: #234b73; }
QPlainTextEdit { background: #172932; color: #dce8e9; border: 0; border-radius: 4px; padding: 4px; }
QSplitter::handle { background: #e3e9eb; }
"""


def button(label, fn, layout, primary=False):
    item = QPushButton(label)
    item.setProperty("primary", primary)
    item.clicked.connect(lambda checked=False: fn())
    layout.addWidget(item)
    return item


def toolbar(layout):
    row = QHBoxLayout()
    row.setSpacing(6)
    layout.addLayout(row)
    return row


def panel(title):
    box = QGroupBox(title)
    layout = QVBoxLayout(box)
    layout.setSpacing(8)
    return box, layout


def stamp(value):
    return datetime.fromtimestamp(value).strftime("%m-%d %H:%M:%S") if value is not None else "未知"


def time_only(value):
    return datetime.fromtimestamp(value).strftime("%Y-%m-%d %H:%M:%S") if value else ""


class Records(QTableWidget):
    def __init__(self, headers):
        super().__init__(0, len(headers))
        self.setHorizontalHeaderLabels(headers)
        self.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        self.setAlternatingRowColors(True)
        self.setShowGrid(False)
        self.verticalHeader().hide()
        self.verticalHeader().setDefaultSectionSize(28)
        self.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.ResizeToContents)
        self.horizontalHeader().setStretchLastSection(True)
        self.values = []

    def selected_id(self):
        cell = self.item(self.currentRow(), 0)
        return int(cell.text()) if cell else None

    def update_rows(self, rows):
        if rows == self.values:
            return
        selected = self.selected_id()
        self.values = rows
        self.setRowCount(len(rows))
        for i, row in enumerate(rows):
            for j, value in enumerate(row):
                if not self.item(i, j) or self.item(i, j).text() != str(value):
                    self.setItem(i, j, QTableWidgetItem(str(value)))
            if row[0] == selected:
                self.selectRow(i)


class BatteryBatchDialog(QDialog):
    """批量读取电压汇总弹窗，支持导出 CSV。"""

    def __init__(self, parent, rows):
        super().__init__(parent)
        self.rows = rows
        self.setWindowTitle("批量读取电池电压结果")
        self.resize(780, 360)
        layout = QVBoxLayout(self)
        table = QTableWidget(len(rows), 6)
        table.setHorizontalHeaderLabels(["名称", "device_id", "电压 (mV)", "状态码", "主状态", "时间"])
        table.verticalHeader().hide()
        table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        table.setAlternatingRowColors(True)
        table.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.ResizeToContents)
        table.horizontalHeader().setStretchLastSection(True)
        for i, r in enumerate(rows):
            vals = (
                r["name"],
                r["device_id"] or "—",
                f"{r['mv']} mV ({r['mv']/1000:.2f} V)" if r["mv"] else "0",
                f"{r['status_code']} · {r['status_text']}",
                r["main_state"],
                time_only(r["read_at"]),
            )
            color = QColor("#13594f" if r["ok"] else "#b3261e")
            for j, val in enumerate(vals):
                item = QTableWidgetItem(str(val))
                if j in (2, 3):
                    item.setForeground(color)
                table.setItem(i, j, item)
        layout.addWidget(table, 1)
        bar = toolbar(layout)
        button("导出 CSV…", self.export_csv, bar, True)
        bar.addStretch()
        button("关闭", self.accept, bar)

    def export_csv(self):
        default_name = f"battery_{datetime.now():%Y%m%d_%H%M%S}.csv"
        path, _ = QFileDialog.getSaveFileName(self, "导出电压汇总 CSV", default_name, "CSV 文件 (*.csv)")
        if not path:
            return
        with open(path, "w", encoding="utf-8-sig", newline="") as f:
            writer = csv.writer(f)
            writer.writerow(["device_id", "名称", "mV", "状态码", "主状态", "时间"])
            for r in self.rows:
                writer.writerow([
                    r["device_id"], r["name"], r["mv"],
                    f"{r['status_code']} ({r['status_text']})",
                    r["main_state"], time_only(r["read_at"]),
                ])
        QMessageBox.information(self, "导出完成", f"已保存至：\n{path}")


class BatchResultDialog(QDialog):
    """通用批量命令逐台结果弹窗。"""

    def __init__(self, parent, title, results):
        super().__init__(parent)
        self.setWindowTitle(f"批量操作结果 · {title}")
        self.resize(680, 320)
        layout = QVBoxLayout(self)
        table = QTableWidget(len(results), 4)
        table.setHorizontalHeaderLabels(["名称", "device_id", "结果", "说明"])
        table.verticalHeader().hide()
        table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        table.setAlternatingRowColors(True)
        table.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.ResizeToContents)
        table.horizontalHeader().setStretchLastSection(True)
        for i, r in enumerate(results):
            color = QColor("#13594f" if r["ok"] else "#b3261e")
            for j, val in enumerate((r["name"], r["device_id"][-4:].upper() if r["device_id"] else "—",
                                     r["status"], r["detail"])):
                item = QTableWidgetItem(str(val))
                if j == 2:
                    item.setForeground(color)
                table.setItem(i, j, item)
        layout.addWidget(table, 1)
        bar = toolbar(layout)
        bar.addStretch()
        button("关闭", self.accept, bar)


DEVICE_COLS = ["", "名称", "ID", "连接状态", "主状态", "电压与读取时间", "MTU", "传输进度", "列表", "操作"]


class Window(QMainWindow):
    def __init__(self, worker):
        super().__init__()
        self.worker = worker
        self.summaries = []
        self.summary_map = {}
        self.snap = {}
        self.current_key = ""
        self.checked_keys = set()
        self.scanning_now = False
        self.recording_now = False
        self.record_targets = []
        self.logs = deque(maxlen=3000)  # (key, prefix, raw, line)
        self.log_filter_key = ""        # "" = 全部设备
        self.window_size, self.up_loss, self.down_loss = 8, 0, 0
        self.max_connections, self.max_audio, self.battery_poll_s = 5, 2, 0

        self.setWindowTitle("LuckyLink · 多设备挂坠测试上位机")
        self.resize(1280, 860)
        self.setMinimumSize(960, 640)
        self.setStyleSheet(STYLE)

        base = QWidget()
        self.setCentralWidget(base)
        layout = QVBoxLayout(base)
        layout.setContentsMargins(14, 8, 14, 8)
        layout.setSpacing(6)

        # 标题栏
        title = toolbar(layout)
        name = QLabel("LuckyLink")
        name.setStyleSheet("font-size:22px; font-weight:700; color:#075f59")
        title.addWidget(name)
        title.addWidget(QLabel("多设备挂坠测试上位机"))
        title.addStretch()
        self.tests_btn = button("功能测试", self.open_tests, title)
        self.production_btn = button("生产测试", self.open_production, title)
        self.phase = QLabel("在线 0 / 共 0 台")
        self.phase.setStyleSheet("background:#dfedea; color:#13594f; border-radius:4px; padding:4px 12px")
        title.addWidget(self.phase)

        # 主垂直分割：设备表 / 当前设备详情 / 通信日志
        vertical = QSplitter(Qt.Orientation.Vertical)
        layout.addWidget(vertical, 1)

        # ---- 上部：多设备表格 + 批量操作 ----
        dev_box, dev_layout = panel("蓝牙设备（单击切换当前查看设备，勾选用于批量操作）")
        vertical.addWidget(dev_box)

        top_bar = toolbar(dev_layout)
        self.scan = button("扫描设备", lambda: self.call("scan"), top_bar, True)
        self.unpair = button("删除当前配对", self.remove_pair, top_bar)
        self.select_all_ready = button("全选就绪", self.check_all_ready, top_bar)
        self.clear_checks = button("取消全选", self.uncheck_all, top_bar)
        top_bar.addSpacing(12)
        self.auto_bat = QCheckBox("空闲定时读电压")
        self.auto_bat.toggled.connect(self.toggle_battery_poll)
        top_bar.addWidget(self.auto_bat)
        self.auto_bat_sec = QSpinBox()
        self.auto_bat_sec.setRange(30, 3600)
        self.auto_bat_sec.setSingleStep(30)
        self.auto_bat_sec.setValue(60)
        self.auto_bat_sec.setSuffix(" s")
        self.auto_bat_sec.valueChanged.connect(lambda _: self.apply_battery_poll())
        top_bar.addWidget(self.auto_bat_sec)
        top_bar.addStretch()
        tip = QLabel("首次绑定：长按 BOOT 5 秒看到 PAIRING 后 60 秒内逐台连接")
        tip.setStyleSheet("color:#526675")
        top_bar.addWidget(tip)

        self.device_table = QTableWidget(0, len(DEVICE_COLS))
        self.device_table.setHorizontalHeaderLabels(DEVICE_COLS)
        self.device_table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.device_table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.device_table.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        self.device_table.setAlternatingRowColors(True)
        self.device_table.setShowGrid(False)
        self.device_table.verticalHeader().hide()
        self.device_table.verticalHeader().setDefaultSectionSize(30)
        header = self.device_table.horizontalHeader()
        for col in range(len(DEVICE_COLS)):
            header.setSectionResizeMode(col, QHeaderView.ResizeMode.ResizeToContents)
        header.setSectionResizeMode(5, QHeaderView.ResizeMode.Stretch)
        self.device_table.itemChanged.connect(self.on_device_check_changed)
        self.device_table.currentCellChanged.connect(self.on_device_row_changed)
        dev_layout.addWidget(self.device_table, 1)

        batch_bar = toolbar(dev_layout)
        batch_lbl = QLabel("批量操作（勾选且就绪）：")
        batch_lbl.setStyleSheet("color:#315e8b; font-weight:600")
        batch_bar.addWidget(batch_lbl)
        self.b_battery = button("读取电压", lambda: self.run_batch("batch_battery"), batch_bar, True)
        self.b_status = button("GET_STATUS", lambda: self.run_batch("batch_status"), batch_bar)
        self.b_ping = button("PING", lambda: self.run_batch("batch_ping"), batch_bar)
        self.b_rgb_on = button("RGB 开", lambda: self.run_batch("batch_rgb", True, 3000), batch_bar)
        self.b_rgb_off = button("RGB 停", lambda: self.run_batch("batch_rgb", False, 0), batch_bar)
        self.b_hello = button("打个招呼", lambda: self.run_batch("batch_hello"), batch_bar)
        self.b_mode_on = button("短按开", lambda: self.run_batch("batch_mode", True), batch_bar)
        self.b_mode_off = button("短按关", lambda: self.run_batch("batch_mode", False), batch_bar)
        self.b_record = button("批量录音", self.batch_record, batch_bar)
        self.b_wav = button("批量导入 WAV", self.batch_import_wav, batch_bar)
        self.b_clear = button("清空列表", self.batch_clear_playlist, batch_bar)
        batch_bar.addStretch()

        # ---- 中部：当前设备信息 + 左右收发面板 ----
        detail_holder = QWidget()
        detail_layout = QVBoxLayout(detail_holder)
        detail_layout.setContentsMargins(0, 0, 0, 0)
        detail_layout.setSpacing(4)
        vertical.addWidget(detail_holder)

        info_bar = toolbar(detail_layout)
        self.identity = QLabel("当前设备：未选择")
        self.identity.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        info_bar.addWidget(self.identity, 1)
        self.metrics = QLabel("电压：未读取    主状态：—")
        info_bar.addWidget(self.metrics)
        self.read_battery_btn = button("读取电压", lambda: self.call("read_battery", self.current_key), info_bar, True)

        middle = QSplitter(Qt.Orientation.Horizontal)
        detail_layout.addWidget(middle, 1)

        up, left = panel("挂坠 → 电脑")
        up.setObjectName("uplink")
        middle.addWidget(up)
        tabs = QTabWidget()
        left.addWidget(tabs)
        self.clips = Records(["编号", "时长", "进度", "接收状态"])
        self.hellos = Records(["编号", "接收时间", "电池", "问候"])
        tabs.addTab(self.clips, "录音")
        tabs.addTab(self.hellos, "问候记录")
        up_controls = toolbar(left)
        self.play = button("播放", self.play_clip, up_controls)
        self.folder = button("打开目录", self.open_folder, up_controls)
        self.pause = button("暂停", lambda: self.call("pause", self.current_key), up_controls)
        self.resume = button("继续接收", lambda: self.call("resume", self.current_key), up_controls)
        up_controls.addStretch()

        right_box, right = panel("电脑 → 挂坠")
        right_box.setObjectName("downlink")
        middle.addWidget(right_box)
        send = toolbar(right)
        self.greet = button("打个招呼", lambda: self.call("hello", self.current_key), send, True)
        self.record = button("录音留言", lambda: self.call("record", self.current_key), send)
        self.wav = button("导入 WAV", self.import_file, send)
        send.addStretch()
        self.mode = QCheckBox("挂坠短按按键2播放留言")
        self.mode.setChecked(True)
        self.mode.toggled.connect(lambda value: self.call("mode", self.current_key, value))
        right.addWidget(self.mode)
        self.space = QLabel("播放列表 —     可用容量 —")
        right.addWidget(self.space)
        out = self.out_tabs = QTabWidget()
        self.playlist = Records(["编号", "时长", "列表状态"])
        self.messages = Records(["编号", "时长", "进度", "留言状态"])
        self.app_hellos = Records(["编号", "创建时间", "问候结果", "等待时长"])
        out.addTab(self.playlist, "挂坠播放列表")
        out.addTab(self.messages, "发送记录")
        out.addTab(self.app_hellos, "家人问候")
        right.addWidget(out, 1)
        actions = toolbar(right)
        self.refresh = button("刷新", lambda: self.call("inbox", self.current_key), actions)
        self.move_up = button("上移", lambda: self.move_selected(-1), actions)
        self.move_down = button("下移", lambda: self.move_selected(1), actions)
        self.retry = button("重试", lambda: self.for_message("retry"), actions)
        self.delete = button("删除", lambda: self.for_message("delete"), actions)
        actions.addStretch()
        middle.setSizes([520, 680])

        # ---- 下部：通信日志（支持按设备过滤） ----
        logbox, loglayout = panel("通信日志")
        vertical.addWidget(logbox)
        logbar = toolbar(loglayout)
        logbar.addWidget(QLabel("过滤设备"))
        self.log_filter = QComboBox()
        self.log_filter.setMinimumWidth(180)
        self.log_filter.addItem("全部设备", "")
        self.log_filter.currentIndexChanged.connect(self.on_log_filter_changed)
        logbar.addWidget(self.log_filter)
        self.hex = QCheckBox("显示原始报文")
        self.hex.toggled.connect(self.toggle_raw)
        logbar.addWidget(self.hex)
        logbar.addStretch()
        button("清空日志", self.clear_log, logbar)
        self.console = QPlainTextEdit()
        self.console.setReadOnly(True)
        self.console.setFont(QFont("Consolas", 9))
        self.console.setMaximumBlockCount(2500)
        loglayout.addWidget(self.console)
        vertical.setSizes([210, 390, 170])

        # 独立测试窗口
        self.tests = FunctionTests(self, self.call)
        self.production = ProductionTest(self, self.call, Path(worker.root) / "test_reports")
        self.debug_menu()

        self.audio = QAudioOutput(self)
        self.player = QMediaPlayer(self)
        self.player.setAudioOutput(self.audio)
        self.player.errorOccurred.connect(lambda _, text: self.error("", f"播放失败 · {text}"))
        self.record_clock = QTimer(self, interval=200)
        self.record_clock.timeout.connect(self.record_tick)

        # 连接后台信号
        worker.devices_snapshot.connect(self.update_devices)
        worker.device_detail.connect(self.update_detail)
        worker.lines.connect(self.append_logs)
        worker.problem.connect(self.error)
        worker.recording.connect(self.set_recording)
        worker.tested.connect(self.tests.show_result)
        worker.battery_batch.connect(self.show_battery_batch)
        worker.batch_result.connect(self.show_batch_result)
        worker.ptest.connect(self.production.on_event)
        worker.scanning_changed.connect(self.set_scanning)

        self.clips.itemSelectionChanged.connect(self.enable_actions)
        self.messages.itemSelectionChanged.connect(self.enable_actions)
        self.playlist.itemSelectionChanged.connect(self.enable_actions)
        self.out_tabs.currentChanged.connect(self.enable_actions)
        self.call("init")

    def call(self, action, *args):
        return self.worker.call(action, *args)

    def open_tests(self):
        self.tests.show()
        self.tests.raise_()
        self.tests.activateWindow()

    def open_production(self):
        self.production.select_device(self.current_key)
        self.production.show()
        self.production.raise_()
        self.production.activateWindow()

    def debug_menu(self):
        tests = self.menuBar().addMenu("功能测试")
        tests.addAction("打开功能测试窗口…", self.open_tests)
        tests.addAction("打开生产测试窗口…", self.open_production)
        menu = self.menuBar().addMenu("调试")
        menu.addAction("传输窗口、丢包与并发设置…", self.settings)
        self.manual = menu.addAction("手动发送命令…", self.manual_command)
        self.get_status = menu.addAction("读取状态（GET_STATUS）", lambda: self.call("command", self.current_key, Op.GET_STATUS))
        self.read_bat_act = menu.addAction("读取电压（READ_BATTERY）", lambda: self.call("read_battery", self.current_key))
        self.ping = menu.addAction("PING", lambda: self.call("command", self.current_key, Op.PING, 0, int(time.time()) & 0xffffffff))
        self.clear_list = menu.addAction("清空当前挂坠播放列表…", self.clear_playlist)

    # ---------------- 设备表格与多选 ----------------

    def set_scanning(self, active):
        self.scanning_now = active
        self.scan.setText("正在扫描…" if active else "扫描设备")
        self.enable_actions()

    def checked_ready_keys(self):
        return [item["key"] for item in self.summaries
                if item["key"] in self.checked_keys and item["ready"]]

    def check_all_ready(self):
        for item in self.summaries:
            if item["ready"]:
                self.checked_keys.add(item["key"])
        self.update_devices(self.summaries)

    def uncheck_all(self):
        self.checked_keys.clear()
        self.update_devices(self.summaries)

    def on_device_check_changed(self, item):
        if item.column() != 0:
            return
        key = item.data(Qt.ItemDataRole.UserRole)
        if not key:
            return
        if item.checkState() == Qt.CheckState.Checked:
            self.checked_keys.add(key)
        else:
            self.checked_keys.discard(key)
        self.enable_actions()

    def on_device_row_changed(self, row, _col, _prev_row, _prev_col):
        if row < 0 or row >= len(self.summaries):
            return
        key = self.summaries[row]["key"]
        if key != self.current_key:
            self.current_key = key
            self.call("select", key)
            self.enable_actions()

    def _toggle_row_connection(self, key):
        item = self.summary_map.get(key)
        if not item:
            return
        if item["active"]:
            self.call("disconnect", key)
        else:
            self.call("connect", key)

    def update_devices(self, summaries):
        # 键可能从临时 address 迁移为 device_id，保留勾选状态
        addr_to_key = {item["address"]: item["key"] for item in summaries}
        migrated = set()
        for k in self.checked_keys:
            if k in addr_to_key:
                migrated.add(addr_to_key[k])
            elif any(item["key"] == k for item in summaries):
                migrated.add(k)
        self.checked_keys = migrated

        self.summaries = list(summaries)
        self.summary_map = {item["key"]: item for item in summaries}
        ready_n = sum(1 for item in summaries if item["ready"])
        self.phase.setText(f"在线 {ready_n} / 共 {len(summaries)} 台")

        with QSignalBlocker(self.device_table):
            self.device_table.setRowCount(len(summaries))
            selected_row = -1
            for row, item in enumerate(summaries):
                key = item["key"]
                if key == self.current_key:
                    selected_row = row
                chk = self.device_table.item(row, 0)
                if chk is None:
                    chk = QTableWidgetItem()
                    chk.setFlags(Qt.ItemFlag.ItemIsUserCheckable | Qt.ItemFlag.ItemIsEnabled | Qt.ItemFlag.ItemIsSelectable)
                    self.device_table.setItem(row, 0, chk)
                chk.setData(Qt.ItemDataRole.UserRole, key)
                chk.setCheckState(Qt.CheckState.Checked if key in self.checked_keys else Qt.CheckState.Unchecked)

                vals = (
                    item["name"],
                    item["short_id"],
                    item["phase"],
                    item["main_state"],
                    item["battery_text"],
                    str(item["mtu"]) if item["mtu"] else "—",
                    item["transfer"],
                    str(item["list_count"]),
                )
                for col, text in enumerate(vals, 1):
                    cell = self.device_table.item(row, col)
                    if cell is None:
                        cell = QTableWidgetItem(text)
                        self.device_table.setItem(row, col, cell)
                    elif cell.text() != text:
                        cell.setText(text)
                    if col == 3:
                        color = ("#13594f" if item["ready"] else
                                 "#9a5b00" if item["active"] else "#526675")
                        cell.setForeground(QColor(color))

                btn = self.device_table.cellWidget(row, 9)
                label = "断开" if item["active"] else "连接"
                if btn is None or btn.property("dev_key") != key:
                    btn = QPushButton(label)
                    btn.setProperty("dev_key", key)
                    btn.setProperty("primary", not item["active"])
                    btn.clicked.connect(lambda checked=False, k=key: self._toggle_row_connection(k))
                    self.device_table.setCellWidget(row, 9, btn)
                else:
                    if btn.text() != label:
                        btn.setText(label)
                        btn.setProperty("primary", not item["active"])
                        btn.style().unpolish(btn)
                        btn.style().polish(btn)
            if selected_row >= 0:
                self.device_table.selectRow(selected_row)
            elif summaries and not self.current_key:
                self.current_key = summaries[0]["key"]
                self.device_table.selectRow(0)

        # 更新日志过滤器选项
        with QSignalBlocker(self.log_filter):
            prev = self.log_filter.currentData() or ""
            self.log_filter.clear()
            self.log_filter.addItem("全部设备", "")
            for item in summaries:
                self.log_filter.addItem(f"[{item['short_id']}] {item['name']}", item["key"])
            idx = self.log_filter.findData(prev)
            self.log_filter.setCurrentIndex(idx if idx >= 0 else 0)
            self.log_filter_key = self.log_filter.currentData() or ""

        self.production.update_devices(summaries, self.current_key)
        self.enable_actions()

    # ---------------- 当前设备详情 ----------------

    def update_detail(self, key, snap):
        self.current_key = key
        self.snap = snap
        dev = snap.get("device", {})
        if not key:
            self.identity.setText("当前设备：未选择")
            self.metrics.setText("电压：未读取    主状态：—")
        else:
            self.identity.setText(
                f"当前：{dev.get('name') or self.summary_map.get(key, {}).get('name', '—')}    "
                f"ID {dev.get('device_id', '—')}    固件 {dev.get('fw', '—')}    "
                f"协议 v{snap['version']}    MTU {snap['mtu'] or '—'}    状态：{snap['phase']}"
            )
            bits = snap["status"].get("bits")
            self.metrics.setText(
                f"电压：{snap.get('battery_text', '未读取')}      主状态：{main_state_name(bits)}"
            )
        with QSignalBlocker(self.mode):
            self.mode.setChecked(bool(dev.get("play_enabled", 1)))
        free, slots = snap["free"]
        remote = snap["status"].get("remote_play")
        mode = {0: "关", 1: "开"}.get(remote, "—")
        version = dev.get("list_version")
        self.space.setText(
            f"挂坠开关 {mode}    列表 {snap['status'].get('list_count', '—')} 条 · "
            f"版本 {version if version is not None else '—'}    可用 {free / 32000:.1f} 秒 / {slots} 条"
        )
        self.playlist.update_rows([
            (r["msg_id"], f"{r['total_bytes']/32000:.2f} s",
             "接收中" if r["remote_state"] == 0 else
             "正在播放" if r["remote_state"] == 2 else f"排队中（第{r['position'] + 1}位）")
            for r in snap.get("playlist", [])
        ])
        self.hellos.update_rows([
            (r["event_id"], stamp(r["received_at"]),
             f"{r['battery_mv']} mV" if r["battery_mv"] else "未读取",
             "挂坠向你打招呼")
            for r in snap.get("hello", [])
        ])
        result_text = {"已确认": "对方已看到你的问候", "超时": "12小时内未确认"}
        self.app_hellos.update_rows([
            (r["app_hello_id"], stamp(r["created_at"]), result_text.get(r["state"], r["state"]),
             f"{r['waited_s']} 秒" if r.get("waited_s") is not None else "—")
            for r in snap.get("app_hello", [])
        ])
        for table, rows, ident, offset in (
            (self.clips, snap.get("clip", []), "clip_id", "next_offset"),
            (self.messages, snap.get("message", []), "msg_id", "acked_offset"),
        ):
            values = []
            for r in rows:
                state = r["state"]
                if not snap.get("handshake") and state in ("传输中", "正在接收"):
                    state = "等待续传"
                values.append((r[ident], f"{r['total_bytes']/32000:.2f} s",
                               f"{100*r[offset]//max(1,r['total_bytes'])}%", state))
            table.update_rows(values)
        self.enable_actions()

    def enable_actions(self):
        s = self.snap
        ready = bool(s.get("ready", False))
        dev = s.get("device", {})
        v2 = bool(dev and dev.get("protocol") == 2 and s.get("version") == 2)
        cur_item = self.summary_map.get(self.current_key)

        self.scan.setEnabled(not self.scanning_now and not self.recording_now)
        self.unpair.setEnabled(bool(cur_item))
        self.read_battery_btn.setEnabled(ready)
        for obj in (self.manual, self.get_status, self.read_bat_act, self.ping):
            obj.setEnabled(ready)
        self.tests.set_ready(ready, self.current_key, dev.get("name") or (cur_item["name"] if cur_item else ""))

        # 批量按钮：勾选且就绪 >= 1 台时可用
        batch_ready = len(self.checked_ready_keys()) > 0
        for obj in (self.b_battery, self.b_status, self.b_ping, self.b_rgb_on, self.b_rgb_off,
                    self.b_hello, self.b_mode_on, self.b_mode_off, self.b_wav, self.b_clear):
            obj.setEnabled(batch_ready)
        self.b_record.setEnabled(batch_ready or (self.recording_now and len(self.record_targets) > 1))

        for obj in (self.greet, self.wav, self.mode):
            obj.setEnabled(v2)
        self.record.setEnabled(v2 or self.recording_now)
        self.refresh.setEnabled(v2 and ready)
        self.clear_list.setEnabled(v2 and ready)

        table = self.playlist if self.out_tabs.currentIndex() == 0 else self.messages
        selected = table.selected_id()
        row = next((r for r in s.get("message", []) if r["msg_id"] == selected), {})
        state = row.get("state")
        remote = next((r for r in s.get("playlist", []) if r["msg_id"] == selected), {})
        count = sum(r["remote_state"] != 0 for r in s.get("playlist", []))
        movable = v2 and ready and table is self.playlist and remote.get("remote_state") in (1, 2)
        self.move_up.setEnabled(bool(movable and remote["position"] > 0))
        self.move_down.setEnabled(bool(movable and remote["position"] < count - 1))
        self.retry.setEnabled(v2 and table is self.messages and state == FAILED)
        self.delete.setEnabled(
            v2 and bool(state) and (
                (bool(remote) and ready)
                or (table is self.messages and state in (QUEUED, FAILED) and (ready or state == QUEUED))
            )
        )
        clip = self.chosen_clip()
        self.play.setEnabled(bool(clip and clip["state"] == COMPLETE))
        self.folder.setEnabled(bool(s.get("clip")))
        self.pause.setEnabled(bool(s.get("handshake")) and any(r["state"] == "正在接收" for r in s.get("clip", [])))
        self.resume.setEnabled(bool(s.get("handshake")) and any(r["state"] == "已暂停" for r in s.get("clip", [])))

    # ---------------- 批量操作 ----------------

    def run_batch(self, action, *args):
        keys = self.checked_ready_keys()
        if not keys:
            self.error("", "请先勾选至少一台已就绪的挂坠")
            return
        self.call(action, keys, *args)

    def batch_record(self):
        if self.recording_now:
            self.call("record")
            return
        keys = self.checked_ready_keys()
        if not keys:
            self.error("", "请先勾选至少一台已就绪的挂坠")
            return
        self.call("record", keys)

    def batch_import_wav(self):
        keys = self.checked_ready_keys()
        if not keys:
            self.error("", "请先勾选至少一台已就绪的挂坠")
            return
        path, _ = QFileDialog.getOpenFileName(self, "批量导入留言 · 0.3 至 30 秒", "", "WAV 音频 (*.wav)")
        if path:
            self.call("batch_import", keys, path)

    def batch_clear_playlist(self):
        keys = self.checked_ready_keys()
        if not keys:
            self.error("", "请先勾选至少一台已就绪的挂坠")
            return
        if QMessageBox.question(
            self, "批量清空播放列表",
            f"确定清空已勾选的 {len(keys)} 台挂坠播放列表中的全部留言和音频？",
        ) == QMessageBox.StandardButton.Yes:
            self.call("batch_clear_playlist", keys)

    def show_battery_batch(self, rows):
        dialog = BatteryBatchDialog(self, rows)
        dialog.exec()

    def show_batch_result(self, title, results):
        dialog = BatchResultDialog(self, title, results)
        dialog.exec()

    # ---------------- 定时读取电压 ----------------

    def toggle_battery_poll(self, checked):
        self.battery_poll_s = self.auto_bat_sec.value() if checked else 0
        self._push_settings()

    def apply_battery_poll(self):
        if self.auto_bat.isChecked():
            self.battery_poll_s = self.auto_bat_sec.value()
            self._push_settings()

    def _push_settings(self):
        self.call("settings", self.window_size, self.up_loss, self.down_loss,
                  self.max_connections, self.max_audio, self.battery_poll_s)

    # ---------------- 音频播放与日志过滤 ----------------

    def chosen_clip(self):
        return next((r for r in self.snap.get("clip", []) if r["clip_id"] == self.clips.selected_id()), None)

    def play_clip(self):
        row = self.chosen_clip()
        if row:
            self.player.setSource(QUrl.fromLocalFile(row["wav_path"]))
            self.player.play()

    def open_folder(self):
        row = self.chosen_clip() or self.snap["clip"][0]
        QDesktopServices.openUrl(QUrl.fromLocalFile(str(Path(row["wav_path"]).parent)))

    def _log_visible(self, key, raw):
        if raw and not self.hex.isChecked():
            return False
        if self.log_filter_key and key != self.log_filter_key:
            return False
        return True

    def _render_logs(self):
        lines = [line for key, _prefix, raw, line in self.logs if self._log_visible(key, raw)]
        self.console.setPlainText("\n".join(lines))
        self.console.verticalScrollBar().setValue(self.console.verticalScrollBar().maximum())

    def on_log_filter_changed(self):
        self.log_filter_key = self.log_filter.currentData() or ""
        self._render_logs()

    def toggle_raw(self, value):
        self.call("raw", value)
        self._render_logs()

    def clear_log(self):
        self.logs.clear()
        self.console.clear()

    def append_logs(self, entries):
        self.logs.extend(entries)
        text = "\n".join(line for key, _prefix, raw, line in entries if self._log_visible(key, raw))
        if text:
            self.console.appendPlainText(text)

    def error(self, key, text):
        prefix = f"[{self.summary_map[key]['short_id']}]" if key in self.summary_map else "[全局]"
        line = f"{datetime.now():%H:%M:%S}  {prefix}  {text}"
        self.append_logs([(key, prefix, False, line)])
        self.statusBar().showMessage(text, 15000)
        self.enable_actions()

    def import_file(self):
        path, _ = QFileDialog.getOpenFileName(self, "导入留言 · 0.3 至 30 秒", "", "WAV 音频 (*.wav)")
        if path:
            self.call("import", self.current_key, path)

    def set_recording(self, active, targets):
        self.recording_now = active
        self.record_targets = list(targets)
        if active:
            self.record_start = time.monotonic()
            self.record_tick()
            self.record_clock.start()
        else:
            self.record_clock.stop()
            self.record.setText("录音留言")
            self.b_record.setText("批量录音")
        self.enable_actions()

    def record_tick(self):
        elapsed = f"{int(time.monotonic() - self.record_start):02d}s"
        if len(self.record_targets) > 1:
            self.b_record.setText(f"结束批量录音 {elapsed}")
        else:
            self.record.setText(f"结束录音  {elapsed}")

    def remove_pair(self):
        item = self.summary_map.get(self.current_key)
        if not item:
            return
        if QMessageBox.question(
            self, "删除配对", f"删除 Windows 与 {item['name']}（{item['address']}）的配对？"
        ) == QMessageBox.StandardButton.Yes:
            self.call("unpair", self.current_key)

    def for_message(self, action):
        if self.out_tabs.currentIndex() not in (0, 1):
            return
        table = self.playlist if self.out_tabs.currentIndex() == 0 else self.messages
        ident = table.selected_id()
        if ident is None:
            return
        if action == "delete" and QMessageBox.question(self, "删除留言", f"删除留言 #{ident}？") != QMessageBox.StandardButton.Yes:
            return
        self.call(action, self.current_key, ident)

    def clear_playlist(self):
        if QMessageBox.question(self, "清空播放列表", "删除当前挂坠播放列表中的全部留言和音频？") == QMessageBox.StandardButton.Yes:
            self.call("delete", self.current_key, 0)

    def move_selected(self, delta):
        ident = self.playlist.selected_id()
        row = next((r for r in self.snap.get("playlist", []) if r["msg_id"] == ident), None)
        version = self.snap.get("device", {}).get("list_version")
        if row and row["remote_state"] != 0 and version is not None:
            self.call("move", self.current_key, ident, row["position"] + delta, version)

    def settings(self):
        dialog = QDialog(self)
        dialog.setWindowTitle("传输窗口、丢包与并发设置")
        layout = QFormLayout(dialog)
        specs = (
            ("窗口包数", 1, 8, self.window_size, None),
            ("上行每 N 包丢 1 包", 0, 65535, self.up_loss, "关闭"),
            ("下行每 N 包丢 1 包", 0, 65535, self.down_loss, "关闭"),
            ("最大同时连接挂坠数", 1, 20, self.max_connections, None),
            ("最多同时传音频台数", 1, 10, self.max_audio, None),
            ("空闲定时读电压间隔（秒）", 0, 3600, self.battery_poll_s, "关闭"),
        )
        fields = []
        for label, low, high, value, special in specs:
            field = QSpinBox()
            field.setRange(low, high)
            if special:
                field.setSpecialValueText(special)
            field.setValue(value)
            layout.addRow(label, field)
            fields.append(field)
        if self.accept(dialog, layout):
            (self.window_size, self.up_loss, self.down_loss,
             self.max_connections, self.max_audio, poll) = [f.value() for f in fields]
            self.battery_poll_s = 0 if poll <= 0 else max(30, poll)
            with QSignalBlocker(self.auto_bat), QSignalBlocker(self.auto_bat_sec):
                self.auto_bat.setChecked(self.battery_poll_s >= 30)
                if self.battery_poll_s >= 30:
                    self.auto_bat_sec.setValue(self.battery_poll_s)
            self._push_settings()

    def manual_command(self):
        dialog = QDialog(self)
        dialog.setWindowTitle("手动发送 CONTROL 命令")
        layout = QFormLayout(dialog)
        ops = QComboBox()
        ops.setEditable(True)
        for op in Op:
            ops.addItem(f"0x{op:02x}  {op.name}")
        ops.setCurrentText("0x54  READ_BATTERY")
        layout.addRow("opcode", ops)
        fields = []
        for label in ("object_id", "arg0", "arg1", "arg2"):
            field = QLineEdit("0")
            layout.addRow(label, field)
            fields.append(field)
        if self.accept(dialog, layout):
            try:
                op = int(ops.currentText().split()[0], 0)
                args = [int(field.text(), 0) for field in fields]
                if not 0 <= op <= 255 or any(not 0 <= n <= 0xffffffff for n in args):
                    raise ValueError
            except (IndexError, ValueError):
                self.error(self.current_key, "请输入范围内的十进制整数或 0x 十六进制整数")
                return
            self.call("command", self.current_key, op, *args)

    @staticmethod
    def accept(dialog, layout):
        buttons = QDialogButtonBox(QDialogButtonBox.StandardButton.Ok | QDialogButtonBox.StandardButton.Cancel)
        buttons.accepted.connect(dialog.accept)
        buttons.rejected.connect(dialog.reject)
        layout.addRow(buttons)
        return dialog.exec() == QDialog.DialogCode.Accepted
