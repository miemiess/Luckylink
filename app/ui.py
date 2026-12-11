import csv
import time
from collections import deque
from datetime import datetime
from pathlib import Path

from PySide6.QtCore import QSignalBlocker, Qt, QTimer, QUrl
from PySide6.QtGui import QColor, QDesktopServices, QFont
from PySide6.QtMultimedia import QAudioOutput, QMediaPlayer
from PySide6.QtWidgets import (
    QAbstractItemView, QCheckBox, QColorDialog, QComboBox, QDialog, QDialogButtonBox,
    QFileDialog, QFormLayout, QFrame, QHBoxLayout, QHeaderView, QLabel,
    QLineEdit, QMainWindow, QMenu, QMessageBox, QPlainTextEdit, QPushButton,
    QSpinBox, QSplitter, QTabWidget, QTableWidget, QTableWidgetItem,
    QVBoxLayout, QWidget,
)

from .exhibition import ExhibitionWindow
from .function_tests import FunctionTests
from .production_window import ProductionTest
from .qr_window import DeviceQr
from .protocol import SHOW_LIGHT_MODES, Op, main_state_name
from .storage import COMPLETE, FAILED, QUEUED


STYLE = """
QMainWindow, QDialog { background: #f3f6f9; color: #1a2c38; font-family: "Microsoft YaHei UI"; }
QMenuBar { background: #ffffff; color: #1a2c38; border-bottom: 1px solid #dde4ea; font-size: 13px; }
QMenuBar::item { background: transparent; color: #1a2c38; padding: 5px 12px; }
QMenuBar::item:selected { background: #e6f4f1; color: #0b6e68; }
QStatusBar { background: #ffffff; color: #1a2c38; border-top: 1px solid #dde4ea; }
QLabel, QCheckBox { color: #1a2c38; background: transparent; }
QFrame#card { background: #ffffff; border: 1px solid #dde4ea; border-radius: 8px; }
QFrame#topbar { background: #ffffff; border-bottom: 1px solid #dde4ea; }
QLabel#brand { font-size: 18px; font-weight: 700; color: #0b6e68; }
QLabel#sectionTitle { font-size: 13px; font-weight: 600; color: #1a2c38; }
QLabel#deviceTitle { font-size: 16px; font-weight: 700; color: #162936; }
QLabel#muted { color: #3d5260; font-size: 12px; }
QLabel#badge { background: #e6f4f1; color: #0c635d; border-radius: 10px; padding: 3px 10px; font-weight: 600; }
QLabel#badgeOff { background: #e4ebf0; color: #2f4350; border-radius: 10px; padding: 3px 10px; font-weight: 600; }
QPushButton { background: #ffffff; border: 1px solid #b9c7d2; border-radius: 5px;
    padding: 5px 11px; color: #162936; font-size: 13px; }
QPushButton:hover { background: #eef6f5; border-color: #3f9690; color: #0b6e68; }
QPushButton:disabled { background: #f4f7f9; color: #8c9ca8; border-color: #e2e8ed; }
QPushButton[primary="true"]:enabled { color: #ffffff; background: #0b726c; border-color: #0b726c; font-weight: 600; }
QPushButton[primary="true"]:hover { background: #085c57; border-color: #085c57; color: #ffffff; }
QPushButton[ghost="true"] { border: none; background: transparent; color: #0b726c; padding: 2px 6px; }
QPushButton[ghost="true"]:hover { background: #e8f3f2; }
QComboBox, QLineEdit, QSpinBox { background: #ffffff; border: 1px solid #b9c7d2;
    border-radius: 5px; padding: 4px 8px; color: #162936; }
QTabWidget::pane { border: 1px solid #dde4ea; border-radius: 6px; background: #ffffff; top: -1px; }
QTabBar::tab { background: #eaf0f4; color: #324959; padding: 7px 16px; margin-right: 3px;
    border-top-left-radius: 6px; border-top-right-radius: 6px; }
QTabBar::tab:selected { background: #ffffff; color: #0b6e68; font-weight: 600; border: 1px solid #dde4ea; border-bottom: none; }
QTableWidget { background: #ffffff; color: #1a2c38; alternate-background-color: #f8fafc;
    border: 1px solid #e6ecf0; border-radius: 5px; gridline-color: #edf2f5;
    selection-background-color: #e2f1ef; selection-color: #103b37; }
QHeaderView::section { background: #f5f8fa; border: none; border-bottom: 1px solid #e2e8ed;
    padding: 6px 8px; color: #3b4f5c; font-weight: 600; }
QPlainTextEdit { background: #14222b; color: #d6e4e8; border: none; border-radius: 5px; padding: 6px; }
QSplitter::handle { background: #e2e8ed; }
QMenu { background: #ffffff; color: #1a2c38; border: 1px solid #cfd9e0; padding: 4px; }
QMenu::item { color: #1a2c38; padding: 6px 20px; border-radius: 4px; }
QMenu::item:selected { background: #e6f4f1; color: #0b6e68; }
"""


def button(label, fn, layout, primary=False, ghost=False):
    item = QPushButton(label)
    if primary:
        item.setProperty("primary", True)
    if ghost:
        item.setProperty("ghost", True)
    item.clicked.connect(lambda checked=False: fn())
    layout.addWidget(item)
    return item


def hbox(parent_layout=None, spacing=6):
    row = QHBoxLayout()
    row.setSpacing(spacing)
    if parent_layout is not None:
        parent_layout.addLayout(row)
    return row


def card(margins=(12, 10, 12, 10), spacing=8):
    frame = QFrame()
    frame.setObjectName("card")
    layout = QVBoxLayout(frame)
    layout.setContentsMargins(*margins)
    layout.setSpacing(spacing)
    return frame, layout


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
            color = QColor("#0c635d" if r["ok"] else "#b3261e")
            for j, val in enumerate(vals):
                item = QTableWidgetItem(str(val))
                if j in (2, 3):
                    item.setForeground(color)
                table.setItem(i, j, item)
        layout.addWidget(table, 1)
        bar = hbox(layout)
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
        table.setHorizontalHeaderLabels(["名称", "ID", "结果", "说明"])
        table.verticalHeader().hide()
        table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        table.setAlternatingRowColors(True)
        table.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.ResizeToContents)
        table.horizontalHeader().setStretchLastSection(True)
        for i, r in enumerate(results):
            color = QColor("#0c635d" if r["ok"] else "#b3261e")
            for j, val in enumerate((r["name"], r["device_id"][-4:].upper() if r["device_id"] else "—",
                                     r["status"], r["detail"])):
                item = QTableWidgetItem(str(val))
                if j == 2:
                    item.setForeground(color)
                table.setItem(i, j, item)
        layout.addWidget(table, 1)
        bar = hbox(layout)
        bar.addStretch()
        button("关闭", self.accept, bar)


SIDEBAR_COLS = ["", "设备", "状态", "电压", "操作"]
OVERVIEW_COLS = ["名称", "ID", "连接状态", "主状态", "电压与读取时间", "MTU", "传输进度", "列表", "操作"]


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
        self.logs = deque(maxlen=3000)
        self.log_filter_key = ""
        self.window_size, self.up_loss, self.down_loss = 8, 0, 0
        self.max_connections, self.max_audio, self.battery_poll_s = 5, 2, 0

        self.setWindowTitle("LuckyLink 上位机")
        self.resize(1220, 800)
        self.setMinimumSize(940, 620)
        self.setStyleSheet(STYLE)

        root = QWidget()
        self.setCentralWidget(root)
        outer = QVBoxLayout(root)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(0)

        # ---- 1. 顶部精简栏 ----
        topbar = QFrame()
        topbar.setObjectName("topbar")
        top_row = QHBoxLayout(topbar)
        top_row.setContentsMargins(16, 10, 16, 10)
        top_row.setSpacing(10)
        brand = QLabel("LuckyLink")
        brand.setObjectName("brand")
        top_row.addWidget(brand)
        self.phase = QLabel("在线 0 / 0")
        self.phase.setObjectName("badgeOff")
        top_row.addWidget(self.phase)
        top_row.addStretch()
        self.scan = button("扫描设备", lambda: self.call("scan"), top_row, primary=True)
        self.exhibition_btn = button("展会展示", self.open_exhibition, top_row)
        self.tests_btn = button("功能测试", self.open_tests, top_row)
        self.production_btn = button("生产测试", self.open_production, top_row)
        self.qr_btn = button("设备二维码", self.open_qr, top_row)
        self.settings_btn = button("设置", self.settings, top_row)
        outer.addWidget(topbar)

        # ---- 2. 主内容区（左设备侧栏 + 右工作区） ----
        body = QWidget()
        body_layout = QVBoxLayout(body)
        body_layout.setContentsMargins(12, 10, 12, 10)
        body_layout.setSpacing(8)
        outer.addWidget(body, 1)

        main_split = QSplitter(Qt.Orientation.Horizontal)
        body_layout.addWidget(main_split, 1)

        # ==== 左侧：设备侧栏 ====
        side_card, side = card((10, 10, 10, 10), 8)
        side_card.setMinimumWidth(330)
        main_split.addWidget(side_card)

        side_head = hbox(side)
        t_lbl = QLabel("挂坠列表")
        t_lbl.setObjectName("sectionTitle")
        side_head.addWidget(t_lbl)
        side_head.addStretch()
        button("全选就绪", self.check_all_ready, side_head, ghost=True)
        button("清空勾选", self.uncheck_all, side_head, ghost=True)

        self.device_table = QTableWidget(0, len(SIDEBAR_COLS))
        self.device_table.setHorizontalHeaderLabels(SIDEBAR_COLS)
        self.device_table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.device_table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.device_table.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        self.device_table.setAlternatingRowColors(True)
        self.device_table.setShowGrid(False)
        self.device_table.verticalHeader().hide()
        self.device_table.verticalHeader().setDefaultSectionSize(32)
        hdr = self.device_table.horizontalHeader()
        hdr.setSectionResizeMode(0, QHeaderView.ResizeMode.ResizeToContents)
        hdr.setSectionResizeMode(1, QHeaderView.ResizeMode.Stretch)
        hdr.setSectionResizeMode(2, QHeaderView.ResizeMode.ResizeToContents)
        hdr.setSectionResizeMode(3, QHeaderView.ResizeMode.ResizeToContents)
        hdr.setSectionResizeMode(4, QHeaderView.ResizeMode.ResizeToContents)
        self.device_table.itemChanged.connect(self.on_device_check_changed)
        self.device_table.currentCellChanged.connect(self.on_device_row_changed)
        side.addWidget(self.device_table, 1)

        # 精简批量操作区（仅 3 个按钮，告别满屏按钮）
        batch_row = hbox(side, 6)
        self.b_battery = button("批量读电压", lambda: self.run_batch("batch_battery"), batch_row, primary=True)
        self.batch_menu_btn = QPushButton("批量命令 ▾")
        self.batch_menu = QMenu(self)
        self.batch_menu.addAction("读取状态（GET_STATUS）", lambda: self.run_batch("batch_status"))
        self.batch_menu.addAction("PING", lambda: self.run_batch("batch_ping"))
        self.batch_menu.addSeparator()
        self.batch_menu.addAction("RGB 彩虹开始", lambda: self.run_batch("batch_rgb", True, 3000))
        self.batch_menu.addAction("RGB 彩虹停止", lambda: self.run_batch("batch_rgb", False, 0))
        self.batch_menu.addSeparator()
        self.batch_menu.addAction("打个招呼（APP_HELLO）", lambda: self.run_batch("batch_hello"))
        self.batch_menu.addAction("短按播放：开", lambda: self.run_batch("batch_mode", True))
        self.batch_menu.addAction("短按播放：关", lambda: self.run_batch("batch_mode", False))
        self.batch_menu.addSeparator()
        self.b_record_act = self.batch_menu.addAction("批量录音留言…", self.batch_record)
        self.batch_menu.addAction("批量导入 WAV…", self.batch_import_wav)
        self.batch_menu.addSeparator()
        self.batch_menu.addAction("清空播放列表…", self.batch_clear_playlist)
        self.batch_menu_btn.setMenu(self.batch_menu)
        batch_row.addWidget(self.batch_menu_btn)
        self.unpair = button("删配对", self.remove_pair, batch_row)

        tip = QLabel("未绑定开机即蓝灯闪烁（120秒窗口，到期自动重开）；两键按满8秒恢复出厂并深睡，按任一键唤醒。")
        tip.setObjectName("muted")
        tip.setWordWrap(True)
        side.addWidget(tip)

        # ==== 右侧：聚焦工作区 + 底部日志 ====
        right_split = QSplitter(Qt.Orientation.Vertical)
        main_split.addWidget(right_split)

        work_holder = QWidget()
        work = QVBoxLayout(work_holder)
        work.setContentsMargins(0, 0, 0, 0)
        work.setSpacing(8)
        right_split.addWidget(work_holder)

        # 当前设备摘要卡片（2 行，清爽明了）
        head_card, head_col = card((14, 10, 14, 10), 6)
        work.addWidget(head_card)

        r1 = hbox(head_col, 10)
        self.dev_title = QLabel("未选择设备")
        self.dev_title.setObjectName("deviceTitle")
        r1.addWidget(self.dev_title)
        self.dev_phase = QLabel("未连接")
        self.dev_phase.setObjectName("badgeOff")
        r1.addWidget(self.dev_phase)
        self.identity = QLabel("点击左上角「扫描设备」发现挂坠")
        self.identity.setObjectName("muted")
        self.identity.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        r1.addWidget(self.identity, 1)
        self.read_battery_btn = button("读取电压", lambda: self.call("read_battery", self.current_key), r1, primary=True)

        r2 = hbox(head_col, 14)
        self.metrics = QLabel("电压：未读取    主状态：—")
        r2.addWidget(self.metrics)
        self.space = QLabel("播放列表：—    可用：—")
        self.space.setObjectName("muted")
        r2.addWidget(self.space, 1)
        self.mode = QCheckBox("短按按键2播放留言")
        self.mode.setChecked(True)
        self.mode.toggled.connect(lambda value: self.call("mode", self.current_key, value))
        r2.addWidget(self.mode)

        # 3 个扁平一级 Tab（不再嵌套 GroupBox + TabWidget）
        self.tabs = QTabWidget()
        work.addWidget(self.tabs, 1)

        # Tab 1: 播放列表与留言（下行）
        tab_down = QWidget()
        down_lay = QVBoxLayout(tab_down)
        down_lay.setContentsMargins(10, 10, 10, 10)
        down_lay.setSpacing(8)
        down_bar = hbox(down_lay)
        self.greet = button("打个招呼", lambda: self.call("hello", self.current_key), down_bar, primary=True)
        self.record = button("录音留言", lambda: self.call("record", self.current_key), down_bar)
        self.wav = button("导入 WAV", self.import_file, down_bar)
        down_bar.addStretch()
        self.refresh = button("刷新", lambda: self.call("inbox", self.current_key), down_bar)
        self.move_up = button("上移", lambda: self.move_selected(-1), down_bar)
        self.move_down = button("下移", lambda: self.move_selected(1), down_bar)
        self.retry = button("重试", lambda: self.for_message("retry"), down_bar)
        self.delete = button("删除", lambda: self.for_message("delete"), down_bar)

        self.out_tabs = QTabWidget()
        self.playlist = Records(["编号", "时长", "列表状态"])
        self.messages = Records(["编号", "时长", "进度", "留言状态"])
        self.app_hellos = Records(["编号", "创建时间", "问候结果", "等待时长"])
        self.out_tabs.addTab(self.playlist, "挂坠播放列表")
        self.out_tabs.addTab(self.messages, "发送记录")
        self.out_tabs.addTab(self.app_hellos, "家人问候")
        down_lay.addWidget(self.out_tabs, 1)
        self.tabs.addTab(tab_down, "发留言与播放列表")

        # Tab 2: 挂坠录音与问候（上行）
        tab_up = QWidget()
        up_lay = QVBoxLayout(tab_up)
        up_lay.setContentsMargins(10, 10, 10, 10)
        up_lay.setSpacing(8)
        up_bar = hbox(up_lay)
        self.play = button("播放录音", self.play_clip, up_bar, primary=True)
        self.folder = button("打开目录", self.open_folder, up_bar)
        self.pause = button("暂停接收", lambda: self.call("pause", self.current_key), up_bar)
        self.resume = button("继续接收", lambda: self.call("resume", self.current_key), up_bar)
        up_bar.addStretch()

        up_split = QSplitter(Qt.Orientation.Horizontal)
        self.clips = Records(["编号", "时长", "进度", "接收状态"])
        self.hellos = Records(["编号", "接收时间", "电池", "问候"])
        up_split.addWidget(self.clips)
        up_split.addWidget(self.hellos)
        up_split.setSizes([420, 340])
        up_lay.addWidget(up_split, 1)
        self.tabs.addTab(tab_up, "挂坠录音与问候")

        # Tab 3: 多设备总览（监控多台传输进度、MTU、电压与读取时间）
        tab_all = QWidget()
        all_lay = QVBoxLayout(tab_all)
        all_lay.setContentsMargins(10, 10, 10, 10)
        self.overview_table = QTableWidget(0, len(OVERVIEW_COLS))
        self.overview_table.setHorizontalHeaderLabels(OVERVIEW_COLS)
        self.overview_table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.overview_table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.overview_table.setAlternatingRowColors(True)
        self.overview_table.setShowGrid(False)
        self.overview_table.verticalHeader().hide()
        self.overview_table.verticalHeader().setDefaultSectionSize(30)
        ov_hdr = self.overview_table.horizontalHeader()
        for c in range(len(OVERVIEW_COLS)):
            ov_hdr.setSectionResizeMode(c, QHeaderView.ResizeMode.ResizeToContents)
        ov_hdr.setSectionResizeMode(4, QHeaderView.ResizeMode.Stretch)
        all_lay.addWidget(self.overview_table, 1)
        self.tabs.addTab(tab_all, "多设备总览")

        # Tab 4: 展示版本功能区（仅 fw 以 "-show" 结尾时显示，普通固件完全隐藏）
        tab_show = QWidget()
        show_lay = QVBoxLayout(tab_show)
        show_lay.setContentsMargins(12, 12, 12, 12)
        show_lay.setSpacing(10)

        light_card, light_col = card((12, 10, 12, 10), 8)
        lt_title = QLabel("灯效控制（SHOW_LIGHT 0x55）")
        lt_title.setObjectName("sectionTitle")
        light_col.addWidget(lt_title)
        lt_row = hbox(light_col, 10)
        lt_row.addWidget(QLabel("效果"))
        self.show_light_mode = QComboBox()
        for idx, name in enumerate(SHOW_LIGHT_MODES):
            self.show_light_mode.addItem(f"{idx} · {name}", idx)
        self.show_light_mode.currentIndexChanged.connect(self._send_show_light)
        lt_row.addWidget(self.show_light_mode)

        lt_row.addWidget(QLabel("颜色"))
        self.show_color = 0xFF8800
        self.show_color_btn = QPushButton("#FF8800")
        self.show_color_btn.setMinimumWidth(100)
        self.show_color_btn.clicked.connect(self._pick_show_color)
        lt_row.addWidget(self.show_color_btn)

        lt_row.addWidget(QLabel("周期"))
        self.show_period = QSpinBox()
        self.show_period.setRange(0, 60000)
        self.show_period.setSingleStep(200)
        self.show_period.setSpecialValueText("默认 (0)")
        self.show_period.setSuffix(" ms")
        self.show_period.valueChanged.connect(self._send_show_light)
        lt_row.addWidget(self.show_period)
        lt_row.addStretch()
        show_lay.addWidget(light_card)

        mode_card, mode_col = card((12, 10, 12, 10), 8)
        md_title = QLabel("循环播放与默认音频（SHOW_MODE 0x56）")
        md_title.setObjectName("sectionTitle")
        mode_col.addWidget(md_title)
        md_row = hbox(mode_col, 12)
        self.show_loop_chk = QCheckBox("开启循环播放（播完不删，新留言优先播放，并自动开启短按播放）")
        self.show_loop_chk.toggled.connect(self._send_show_mode)
        md_row.addWidget(self.show_loop_chk, 1)
        self.write_default_btn = button("写入默认音频…", self.write_default_audio, md_row, primary=True)
        vc_row = hbox(mode_col, 12)
        self.show_voices_chk = QCheckBox("内置语音 关（0 条，0.0 秒）")
        self.show_voices_chk.toggled.connect(self._send_show_voices)
        vc_row.addWidget(self.show_voices_chk, 1)
        show_lay.addWidget(mode_card)
        show_lay.addStretch(1)

        self.showcase_tab_idx = self.tabs.addTab(tab_show, "展示")
        self.tabs.setTabVisible(self.showcase_tab_idx, False)
        self._refresh_show_color_btn()

        # 底部精简日志卡片
        log_card, log_lay = card((10, 8, 10, 8), 6)
        right_split.addWidget(log_card)
        log_bar = hbox(log_lay)
        lbl_log = QLabel("通信日志")
        lbl_log.setObjectName("sectionTitle")
        log_bar.addWidget(lbl_log)
        self.log_filter = QComboBox()
        self.log_filter.setMinimumWidth(160)
        self.log_filter.addItem("全部设备", "")
        self.log_filter.currentIndexChanged.connect(self.on_log_filter_changed)
        log_bar.addWidget(self.log_filter)
        self.hex = QCheckBox("原始报文")
        self.hex.toggled.connect(self.toggle_raw)
        log_bar.addWidget(self.hex)
        log_bar.addStretch()
        button("清空", self.clear_log, log_bar, ghost=True)
        self.console = QPlainTextEdit()
        self.console.setReadOnly(True)
        self.console.setFont(QFont("Consolas", 9))
        self.console.setMaximumBlockCount(2500)
        log_lay.addWidget(self.console, 1)

        main_split.setSizes([355, 840])
        right_split.setSizes([500, 175])

        # 独立测试窗口与精简菜单栏
        self.tests = FunctionTests(self, self.call)
        self.production = ProductionTest(self, self.call, Path(worker.root) / "test_reports")
        self.qr = DeviceQr(self, Path(worker.root) / "labels")
        self.exhibition = ExhibitionWindow(self, worker)
        self.debug_menu()

        self.audio = QAudioOutput(self)
        self.player = QMediaPlayer(self)
        self.player.setAudioOutput(self.audio)
        self.player.errorOccurred.connect(lambda _, text: self.error("", f"播放失败 · {text}"))
        self.record_clock = QTimer(self, interval=200)
        self.record_clock.timeout.connect(self.record_tick)

        # 绑定 Worker 信号
        worker.devices_snapshot.connect(self.update_devices)
        worker.device_detail.connect(self.update_detail)
        worker.all_details.connect(self.exhibition.update_all_details)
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

    def open_qr(self):
        cur = self.summary_map.get(self.current_key, {})
        self.qr.update_devices(self.summaries, cur.get("device_id", ""))
        self.qr.show()
        self.qr.raise_()
        self.qr.activateWindow()

    def open_exhibition(self):
        self.exhibition.update_devices(self.summaries)
        self.exhibition.show()
        self.exhibition.raise_()
        self.exhibition.activateWindow()

    def debug_menu(self):
        menu = self.menuBar().addMenu("调试")
        menu.addAction("传输窗口、丢包、并发与定时读电压…", self.settings)
        self.manual = menu.addAction("手动发送 CONTROL 命令…", self.manual_command)
        self.get_status = menu.addAction("读取状态（GET_STATUS）", lambda: self.call("command", self.current_key, Op.GET_STATUS))
        self.read_bat_act = menu.addAction("读取电压（READ_BATTERY）", lambda: self.call("read_battery", self.current_key))
        self.ping = menu.addAction("PING", lambda: self.call("command", self.current_key, Op.PING, 0, int(time.time()) & 0xffffffff))
        self.clear_list = menu.addAction("清空当前挂坠播放列表…", self.clear_playlist)
        menu.addSeparator()
        menu.addAction("重置上位机（删除所有绑定与本地数据）…", self.reset_host)

    # ---------------- 设备列表 ----------------

    def set_scanning(self, active):
        self.scanning_now = active
        self.scan.setText("扫描中…" if active else "扫描设备")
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

    @staticmethod
    def _short_voltage(item):
        bat = item.get("battery") or {}
        if bat.get("status") == 0 and (bat.get("mv") or 0) > 0:
            return f"{bat['mv'] / 1000:.2f} V"
        if bat.get("status") == 13:
            return "不支持"
        if bat.get("status") == 10:
            return "异常"
        return "—"

    def update_devices(self, summaries):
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
        self.phase.setText(f"在线 {ready_n} / {len(summaries)}")
        self.phase.setObjectName("badge" if ready_n > 0 else "badgeOff")
        self.phase.style().unpolish(self.phase)
        self.phase.style().polish(self.phase)

        # 刷新左侧精简 5 列表格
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

                vals = (item["name"], item["phase"], self._short_voltage(item))
                for col, text in enumerate(vals, 1):
                    cell = self.device_table.item(row, col)
                    if cell is None:
                        cell = QTableWidgetItem(text)
                        self.device_table.setItem(row, col, cell)
                    elif cell.text() != text:
                        cell.setText(text)
                    if col == 2:
                        color = ("#0c635d" if item["ready"] else
                                 "#b06a00" if item["active"] else "#6b7d8a")
                        cell.setForeground(QColor(color))

                btn = self.device_table.cellWidget(row, 4)
                label = "断开" if item["active"] else "连接"
                if btn is None or btn.property("dev_key") != key:
                    btn = QPushButton(label)
                    btn.setProperty("dev_key", key)
                    btn.setProperty("primary", not item["active"])
                    btn.clicked.connect(lambda checked=False, k=key: self._toggle_row_connection(k))
                    self.device_table.setCellWidget(row, 4, btn)
                elif btn.text() != label:
                    btn.setText(label)
                    btn.setProperty("primary", not item["active"])
                    btn.style().unpolish(btn)
                    btn.style().polish(btn)

            if selected_row >= 0:
                self.device_table.selectRow(selected_row)
            elif summaries and not self.current_key:
                self.current_key = summaries[0]["key"]
                self.device_table.selectRow(0)

        # 刷新 Tab 3 多设备总览表
        self.overview_table.setRowCount(len(summaries))
        for row, item in enumerate(summaries):
            key = item["key"]
            ov_vals = (
                item["name"], item["short_id"], item["phase"], item["main_state"],
                item["battery_text"], str(item["mtu"]) if item["mtu"] else "—",
                item["transfer"], str(item["list_count"]),
            )
            for col, text in enumerate(ov_vals):
                cell = self.overview_table.item(row, col)
                if cell is None:
                    cell = QTableWidgetItem(text)
                    self.overview_table.setItem(row, col, cell)
                elif cell.text() != text:
                    cell.setText(text)
            btn = self.overview_table.cellWidget(row, 8)
            label = "断开" if item["active"] else "连接"
            if btn is None or btn.property("dev_key") != key:
                btn = QPushButton(label)
                btn.setProperty("dev_key", key)
                btn.clicked.connect(lambda checked=False, k=key: self._toggle_row_connection(k))
                self.overview_table.setCellWidget(row, 8, btn)
            elif btn.text() != label:
                btn.setText(label)

        # 更新日志过滤器
        with QSignalBlocker(self.log_filter):
            prev = self.log_filter.currentData() or ""
            self.log_filter.clear()
            self.log_filter.addItem("全部设备", "")
            for item in summaries:
                self.log_filter.addItem(f"[{item['short_id']}] {item['name']}", item["key"])
            idx = self.log_filter.findData(prev)
            self.log_filter.setCurrentIndex(idx if idx >= 0 else 0)
            self.log_filter_key = self.log_filter.currentData() or ""

        cur = self.summary_map.get(self.current_key, {})
        self.qr.update_devices(summaries, cur.get("device_id", ""))
        self.exhibition.update_devices(summaries)
        self.production.update_devices(summaries, self.current_key)
        self.enable_actions()

    # ---------------- 当前设备详情 ----------------

    def update_detail(self, key, snap):
        self.current_key = key
        self.snap = snap
        dev = snap.get("device", {})
        if not key:
            self.dev_title.setText("未选择设备")
            self.dev_phase.setText("未连接")
            self.dev_phase.setObjectName("badgeOff")
            self.identity.setText("点击右上角「扫描设备」发现挂坠")
            self.metrics.setText("电压：未读取    主状态：—")
        else:
            name = dev.get("name") or self.summary_map.get(key, {}).get("name", "—")
            self.dev_title.setText(name)
            self.dev_phase.setText(snap["phase"])
            self.dev_phase.setObjectName("badge" if snap.get("ready") else "badgeOff")
            dtype = snap.get("device_type") or ""
            dtype_part = f"  ·  {dtype}" if dtype else ""
            self.identity.setText(
                f"ID {dev.get('device_id') or '—'}  ·  固件 {dev.get('fw', '—')}{dtype_part}  ·  MTU {snap['mtu'] or '—'}"
            )
            bits = snap["status"].get("bits")
            self.metrics.setText(f"电压：{snap.get('battery_text', '未读取')}    主状态：{main_state_name(bits)}")
        self.dev_phase.style().unpolish(self.dev_phase)
        self.dev_phase.style().polish(self.dev_phase)

        with QSignalBlocker(self.mode):
            self.mode.setChecked(bool(dev.get("play_enabled", 1)))
        free, slots = snap["free"]
        remote = snap["status"].get("remote_play")
        mode_txt = {0: "关", 1: "开"}.get(remote, "—")
        version = dev.get("list_version")
        self.space.setText(
            f"挂坠开关 {mode_txt}  ·  列表 {snap['status'].get('list_count', '—')} 条（v{version if version is not None else '—'}）"
            f"  ·  可用 {free / 32000:.1f} 秒 / {slots} 条"
        )
        default_ids = {r["msg_id"] for r in snap.get("message", []) if r.get("is_default")}
        self.playlist.update_rows([
            (r["msg_id"], f"{r['total_bytes']/32000:.2f} s",
             ("接收中" if r["remote_state"] == 0 else
              "正在播放" if r["remote_state"] == 2 else f"排队中（第{r['position'] + 1}位）")
             + (" · 默认" if r["msg_id"] in default_ids else ""))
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
                if table is self.messages and r.get("is_default"):
                    state = f"{state} · 默认"
                values.append((r[ident], f"{r['total_bytes']/32000:.2f} s",
                               f"{100*r[offset]//max(1,r['total_bytes'])}%", state))
            table.update_rows(values)

        # 展示版本（fw 以 "-show" 结尾）才显示「展示」Tab，普通固件完全隐藏
        is_show = bool(snap.get("is_showcase"))
        self.tabs.setTabVisible(self.showcase_tab_idx, is_show)
        if not is_show and self.tabs.currentIndex() == self.showcase_tab_idx:
            self.tabs.setCurrentIndex(0)
        if is_show:
            sl = snap.get("show_light") or {}
            sv = snap.get("show_voices") or {}
            with (QSignalBlocker(self.show_light_mode), QSignalBlocker(self.show_period),
                  QSignalBlocker(self.show_loop_chk), QSignalBlocker(self.show_voices_chk)):
                idx = self.show_light_mode.findData(sl.get("mode", 0))
                if idx >= 0:
                    self.show_light_mode.setCurrentIndex(idx)
                self.show_color = sl.get("color", 0) & 0xFFFFFF
                self._refresh_show_color_btn()
                self.show_period.setValue(sl.get("period", 0))
                self.show_loop_chk.setChecked(bool(snap.get("show_loop")))
                v_supported = sv.get("supported", True)
                v_on = bool(sv.get("enabled"))
                v_cnt = sv.get("count", 0)
                v_dur = sv.get("duration_s", 0.0)
                self.show_voices_chk.setChecked(v_on)
                self.show_voices_chk.setText(
                    f"内置语音 {'开' if v_on else '关'}（{v_cnt} 条，{v_dur:.1f} 秒）"
                    if v_supported else "内置语音（当前固件不支持）"
                )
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

        batch_n = len(self.checked_ready_keys())
        self.b_battery.setEnabled(batch_n > 0)
        self.batch_menu_btn.setEnabled(batch_n > 0 or (self.recording_now and len(self.record_targets) > 1))
        self.batch_menu_btn.setText(f"批量命令 ({batch_n}) ▾" if batch_n > 0 else "批量命令 ▾")

        for obj in (self.greet, self.wav, self.mode):
            obj.setEnabled(v2)
        show_ready = bool(s.get("is_showcase") and ready)
        self.show_light_mode.setEnabled(show_ready)
        self.show_color_btn.setEnabled(show_ready and self.show_light_mode.currentData() != 5)
        self.show_period.setEnabled(show_ready)
        self.show_loop_chk.setEnabled(show_ready)
        self.show_voices_chk.setEnabled(show_ready and (s.get("show_voices") or {}).get("supported", True))
        self.write_default_btn.setEnabled(bool(s.get("is_showcase") and v2))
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
            self.error("", "请先在左侧勾选至少一台已就绪的挂坠")
            return
        self.call(action, keys, *args)

    def batch_record(self):
        if self.recording_now:
            self.call("record")
            return
        keys = self.checked_ready_keys()
        if not keys:
            self.error("", "请先在左侧勾选至少一台已就绪的挂坠")
            return
        self.call("record", keys)

    def batch_import_wav(self):
        keys = self.checked_ready_keys()
        if not keys:
            self.error("", "请先在左侧勾选至少一台已就绪的挂坠")
            return
        path, _ = QFileDialog.getOpenFileName(self, "批量导入留言 · 0.3 至 30 秒", "", "WAV 音频 (*.wav)")
        if path:
            self.call("batch_import", keys, path)

    def batch_clear_playlist(self):
        keys = self.checked_ready_keys()
        if not keys:
            self.error("", "请先在左侧勾选至少一台已就绪的挂坠")
            return
        if QMessageBox.question(
            self, "批量清空播放列表",
            f"确定清空已勾选的 {len(keys)} 台挂坠播放列表中的全部留言和音频？",
        ) == QMessageBox.StandardButton.Yes:
            self.call("batch_clear_playlist", keys)

    def show_battery_batch(self, rows):
        BatteryBatchDialog(self, rows).exec()

    def show_batch_result(self, title, results):
        BatchResultDialog(self, title, results).exec()

    # ---------------- 日志、音频、配对与重置 ----------------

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

    # ---------------- 展示版本控制 ----------------

    def _refresh_show_color_btn(self):
        r, g, b = (self.show_color >> 16) & 0xFF, (self.show_color >> 8) & 0xFF, self.show_color & 0xFF
        fg = "#ffffff" if (0.299 * r + 0.587 * g + 0.114 * b) < 140 else "#1a2c38"
        self.show_color_btn.setText(f"#{self.show_color:06X}")
        self.show_color_btn.setStyleSheet(
            f"background: #{self.show_color:06X}; color: {fg}; border: 1px solid #9aaab5; "
            "border-radius: 5px; font-weight: 600;"
        )

    def _pick_show_color(self):
        color = QColorDialog.getColor(QColor(f"#{self.show_color:06X}"), self, "选择展示灯效颜色")
        if color.isValid():
            self.show_color = (color.red() << 16) | (color.green() << 8) | color.blue()
            self._refresh_show_color_btn()
            self._send_show_light()

    def _send_show_light(self):
        if not (self.snap.get("is_showcase") and self.snap.get("ready")):
            return
        mode = self.show_light_mode.currentData()
        self.show_color_btn.setEnabled(mode != 5)
        self.call("show_light", self.current_key, mode, self.show_color, self.show_period.value())

    def _send_show_mode(self, checked):
        if not (self.snap.get("is_showcase") and self.snap.get("ready")):
            return
        self.call("show_mode", self.current_key, bool(checked))

    def _send_show_voices(self, checked):
        if not (self.snap.get("is_showcase") and self.snap.get("ready")):
            return
        self.call("show_voices", self.current_key, bool(checked))

    def write_default_audio(self):
        base = Path.cwd() / "send"
        if not base.is_dir():
            alt = Path.cwd().parent / "DNES3_Demo" / "send"
            base = alt if alt.is_dir() else Path.cwd()
        paths, _ = QFileDialog.getOpenFileNames(
            self, "选择默认音频 WAV（可多选，0.3 至 30 秒）", str(base), "WAV 音频 (*.wav)"
        )
        if paths:
            self.call("write_default_audio", self.current_key, paths)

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
            self.b_record_act.setText("批量录音留言…")
        self.enable_actions()

    def record_tick(self):
        elapsed = f"{int(time.monotonic() - self.record_start):02d}s"
        if len(self.record_targets) > 1:
            self.b_record_act.setText(f"结束批量录音（{elapsed}）")
            self.record.setText(f"结束批量录音 {elapsed}")
        else:
            self.record.setText(f"结束录音 {elapsed}")

    def remove_pair(self):
        item = self.summary_map.get(self.current_key)
        if not item:
            return
        if QMessageBox.question(
            self, "删除配对", f"删除 Windows 与 {item['name']}（{item['address']}）的配对？"
        ) == QMessageBox.StandardButton.Yes:
            self.call("unpair", self.current_key)

    def reset_host(self):
        if QMessageBox.question(
            self, "重置上位机",
            "将断开所有挂坠连接、尝试删除 Windows 旧配对并清空本地全部历史数据（录音、留言、设备记录）。\n确定继续？",
        ) == QMessageBox.StandardButton.Yes:
            self.checked_keys.clear()
            self.current_key = ""
            self.call("reset_host")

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
        dialog.setWindowTitle("设置 · 传输与多设备并发")
        layout = QFormLayout(dialog)
        specs = (
            ("窗口包数", 1, 8, self.window_size, None),
            ("上行每 N 包丢 1 包", 0, 65535, self.up_loss, "关闭"),
            ("下行每 N 包丢 1 包", 0, 65535, self.down_loss, "关闭"),
            ("最大同时连接挂坠数", 1, 20, self.max_connections, None),
            ("最多同时传音频台数", 1, 10, self.max_audio, None),
            ("空闲定时读电压间隔（秒，≥30）", 0, 3600, self.battery_poll_s, "关闭"),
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
            self.call("settings", self.window_size, self.up_loss, self.down_loss,
                      self.max_connections, self.max_audio, self.battery_poll_s)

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
