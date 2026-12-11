import time
from collections import deque
from datetime import datetime
from pathlib import Path

from PySide6.QtCore import Qt, QUrl, QTimer, QSignalBlocker
from PySide6.QtGui import QDesktopServices, QFont
from PySide6.QtMultimedia import QAudioOutput, QMediaPlayer
from PySide6.QtWidgets import (
    QAbstractItemView, QCheckBox, QComboBox, QDialog, QDialogButtonBox, QFileDialog,
    QFormLayout, QFrame, QGroupBox, QHBoxLayout, QHeaderView, QLabel, QLineEdit,
    QMainWindow, QMessageBox, QPlainTextEdit, QPushButton, QSpinBox, QSplitter,
    QTabWidget, QTableWidget, QTableWidgetItem, QVBoxLayout, QWidget,
)

from .function_tests import FunctionTests
from .production_window import ProductionTest
from .protocol import Op
from .storage import CANCELLED, COMPLETE, DELETED, FAILED, PLAYED, QUEUED, SENT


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
    border-radius: 4px; padding: 5px 9px; color: #193748; }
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


class Window(QMainWindow):
    def __init__(self, worker):
        super().__init__()
        self.worker = worker
        self.snap = {}
        self.recording_now = False
        self.logs = deque(maxlen=2000)
        self.window_size, self.up_loss, self.down_loss = 8, 0, 0
        self.setWindowTitle("LuckyLink · 挂坠测试上位机")
        self.resize(1180, 800)
        self.setMinimumSize(880, 600)
        self.setStyleSheet(STYLE)
        base = QWidget()
        self.setCentralWidget(base)
        layout = QVBoxLayout(base)
        layout.setContentsMargins(16, 10, 16, 10)
        title = toolbar(layout)
        name = QLabel("LuckyLink")
        name.setStyleSheet("font-size:24px; font-weight:700; color:#075f59")
        title.addWidget(name)
        title.addWidget(QLabel("挂坠测试上位机"))
        title.addStretch()
        self.tests_btn = button("功能测试", self.open_tests, title)
        self.production_btn = button("生产测试", self.open_production, title)
        self.phase = QLabel("未连接")
        self.phase.setStyleSheet("background:#dfedea; color:#13594f; border-radius:4px; padding:4px 12px")
        title.addWidget(self.phase)
        dev, form = panel("蓝牙设备")
        layout.addWidget(dev)
        controls = toolbar(form)
        self.combo = QComboBox()
        self.combo.setMinimumWidth(210)
        self.combo.setPlaceholderText("扫描并选择 LuckyLink 挂坠")
        controls.addWidget(self.combo, 1)
        self.scan = button("扫描设备", lambda: self.busy_action("scan"), controls)
        self.connect_btn = button("连接并配对", lambda: self.busy_action("connect", self.combo.currentData()), controls, True)
        self.disconnect_btn = button("断开", lambda: self.busy_action("disconnect"), controls)
        self.unpair = button("删除配对", self.remove_pair, controls)
        self.identity = QLabel("设备信息待读取")
        self.identity.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        form.addWidget(self.identity)
        self.metrics = QLabel("电池 —     主状态 —")
        form.addWidget(self.metrics)
        tip = QLabel("首次绑定：开发板启动后长按 BOOT 5 秒，看到 PAIRING 后在 60 秒内连接。")
        tip.setStyleSheet("color:#526675")
        form.addWidget(tip)

        vertical = QSplitter(Qt.Orientation.Vertical)
        layout.addWidget(vertical, 1)
        middle = QSplitter(Qt.Orientation.Horizontal)
        vertical.addWidget(middle)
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
        self.pause = button("暂停", lambda: self.call("pause"), up_controls)
        self.resume = button("继续接收", lambda: self.call("resume"), up_controls)
        up_controls.addStretch()
        right_box, right = panel("电脑 → 挂坠")
        right_box.setObjectName("downlink")
        middle.addWidget(right_box)
        send = toolbar(right)
        self.greet = button("打个招呼", lambda: self.call("hello"), send, True)
        self.record = button("录音留言", lambda: self.call("record"), send)
        self.wav = button("导入 WAV", self.import_file, send)
        send.addStretch()
        self.mode = QCheckBox("挂坠短按按键2播放留言")
        self.mode.setChecked(True)
        self.mode.toggled.connect(lambda value: self.call("mode", value))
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
        self.refresh = button("刷新", lambda: self.call("inbox"), actions)
        self.move_up = button("上移", lambda: self.move_selected(-1), actions)
        self.move_down = button("下移", lambda: self.move_selected(1), actions)
        self.retry = button("重试", lambda: self.for_message("retry"), actions)
        self.delete = button("删除", lambda: self.for_message("delete"), actions)
        actions.addStretch()
        middle.setSizes([500, 610])
        logbox, loglayout = panel("通信日志")
        vertical.addWidget(logbox)
        logbar = toolbar(loglayout)
        self.hex = QCheckBox("显示原始报文")
        self.hex.toggled.connect(self.toggle_raw)
        logbar.addWidget(self.hex)
        logbar.addStretch()
        button("清空日志", self.clear_log, logbar)
        self.console = QPlainTextEdit()
        self.console.setReadOnly(True)
        self.console.setFont(QFont("Consolas", 9))
        self.console.setMaximumBlockCount(2000)
        loglayout.addWidget(self.console)
        vertical.setSizes([400, 170])
        self.tests = FunctionTests(self, self.call)
        self.production = ProductionTest(self, self.call, Path(worker.root) / "test_reports")
        self.debug_menu()
        self.audio = QAudioOutput(self)
        self.player = QMediaPlayer(self)
        self.player.setAudioOutput(self.audio)
        self.player.errorOccurred.connect(lambda _, text: self.error(f"播放失败 · {text}"))
        self.combo.currentIndexChanged.connect(self.select)
        self.record_clock = QTimer(self, interval=200)
        self.record_clock.timeout.connect(self.record_tick)
        worker.snapshot.connect(self.update_snapshot)
        worker.devices.connect(self.populate)
        worker.lines.connect(self.append_logs)
        worker.problem.connect(self.error)
        worker.recording.connect(self.set_recording)
        worker.tested.connect(self.tests.show_result)
        worker.ptest.connect(self.production.on_event)
        self.clips.itemSelectionChanged.connect(self.enable_actions)
        self.messages.itemSelectionChanged.connect(self.enable_actions)
        self.playlist.itemSelectionChanged.connect(self.enable_actions)
        self.out_tabs.currentChanged.connect(self.enable_actions)
        self.call("init")

    def call(self, action, *args):
        return self.worker.call(action, *args)

    def busy_action(self, action, *args):
        for widget in (self.scan, self.connect_btn, self.unpair, self.combo):
            widget.setEnabled(False)
        self.call(action, *args)

    def open_tests(self):
        self.tests.show()
        self.tests.raise_()
        self.tests.activateWindow()

    def open_production(self):
        self.production.show()
        self.production.raise_()
        self.production.activateWindow()

    def debug_menu(self):
        tests = self.menuBar().addMenu("功能测试")
        tests.addAction("打开功能测试窗口…", self.open_tests)
        tests.addAction("打开生产测试窗口…", self.open_production)
        menu = self.menuBar().addMenu("调试")
        menu.addAction("传输窗口与丢包设置…", self.settings)
        self.manual = menu.addAction("手动发送命令…", self.manual_command)
        self.get_status = menu.addAction("读取状态（GET_STATUS）", lambda: self.call("command", Op.GET_STATUS))
        self.ping = menu.addAction("PING", lambda: self.call("command", Op.PING, 0, int(time.time()) & 0xffffffff))
        self.clear_list = menu.addAction("清空挂坠播放列表…", self.clear_playlist)

    def select(self):
        address = self.combo.currentData()
        if address:
            self.call("select", address)
        self.enable_actions()

    def populate(self, choices):
        current = self.combo.currentData() or self.snap.get("address")
        with QSignalBlocker(self.combo):
            self.combo.clear()
            for address, name in choices:
                self.combo.addItem(f"{name}  ·  {address}", address)
            index = self.combo.findData(current)
            self.combo.setCurrentIndex(index if index >= 0 else (0 if choices else -1))
        if self.combo.currentData():
            self.select()

    def update_snapshot(self, snap):
        self.snap = snap
        phase, dev = snap["phase"], snap["device"]
        self.phase.setText(phase)
        bits = snap["status"].get("bits")
        self.identity.setText(f"{dev.get('name','—')}    ID  {dev.get('device_id','—')}    "
                              f"固件  {dev.get('fw','—')}    协议  v{snap['version']}    MTU  {snap['mtu'] or '—'}")
        if bits is None:
            self.metrics.setText("电池 —     主状态 —")
        else:
            states = ("启动", "空闲", "录音中", "收尾中", "录音待传", "上传中", "故障")
            pct = (bits >> 8) & 255
            battery = ("未知", "正常", "低", "严重低")[(bits >> 16) & 3]
            main = bits & 255
            self.metrics.setText(f"电池  {snap['status'].get('mv') or '—'} mV · {battery} · "
                                 f"{str(pct)+'%' if pct != 255 else '电量未知'}      "
                                 f"主状态  {states[main] if main < len(states) else '未知'}")
        with QSignalBlocker(self.mode):
            self.mode.setChecked(bool(dev.get("play_enabled", 1)))
        free, slots = snap["free"]
        remote = snap["status"].get("remote_play")
        mode = {0: "关", 1: "开"}.get(remote, "—")
        version = dev.get("list_version")
        self.space.setText(f"挂坠开关 {mode}    列表 {snap['status'].get('list_count','—')} 条 · "
                           f"版本 {version if version is not None else '—'}    可用 {free / 32000:.1f} 秒 / {slots} 条")
        self.playlist.update_rows([
            (r["msg_id"], f"{r['total_bytes']/32000:.2f} s",
             "接收中" if r["remote_state"] == 0 else
             "正在播放" if r["remote_state"] == 2 else f"排队中（第{r['position'] + 1}位）")
            for r in snap.get("playlist", [])])
        self.hellos.update_rows([(r["event_id"], stamp(r["received_at"]), f"{r['battery_mv']} mV",
                                  "挂坠向你打招呼") for r in snap["hello"]])
        result_text = {"已确认": "对方已看到你的问候", "超时": "12小时内未确认"}
        self.app_hellos.update_rows([
            (r["app_hello_id"], stamp(r["created_at"]), result_text.get(r["state"], r["state"]),
             f"{r['waited_s']} 秒" if r.get("waited_s") is not None else "—")
            for r in snap["app_hello"]])
        for table, rows, ident, offset in ((self.clips, snap["clip"], "clip_id", "next_offset"),
                                            (self.messages, snap["message"], "msg_id", "acked_offset")):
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
        idle = s.get("phase") == "未连接"
        ready = s.get("ready", False)
        dev = s.get("device", {})
        v2 = bool(dev and dev["protocol"] == 2 and s.get("version") == 2)
        # 切换下拉框后须等后台发布对应 device_id，防止操作旧设备的记录。
        match = s.get("address") == self.combo.currentData()
        v2 = v2 and match
        self.combo.setEnabled(idle and not self.recording_now)
        self.scan.setEnabled(idle and not self.recording_now)
        self.connect_btn.setEnabled(idle and bool(self.combo.currentData()))
        self.disconnect_btn.setEnabled(s.get("phase") in ("正在连接", "正在重连", "正在对齐", "已连接"))
        self.unpair.setEnabled(bool(self.combo.currentData()) and (idle or ready))
        for obj in (self.manual, self.get_status, self.ping):
            obj.setEnabled(ready)
        self.tests.set_ready(ready and match)
        self.production.set_ready(ready and match, dev if match else {})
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
        self.delete.setEnabled(v2 and bool(state) and
                               ((bool(remote) and ready) or
                                (table is self.messages and state in (QUEUED, FAILED) and (ready or state == QUEUED))))
        clip = self.chosen_clip()
        self.play.setEnabled(bool(clip and clip["state"] == COMPLETE and match))
        self.folder.setEnabled(bool(s.get("clip")) and match)
        self.pause.setEnabled(bool(s.get("handshake")) and any(r["state"] == "正在接收" for r in s.get("clip", [])))
        self.resume.setEnabled(bool(s.get("handshake")) and any(r["state"] == "已暂停" for r in s.get("clip", [])))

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

    def toggle_raw(self, value):
        self.call("raw", value)
        self.console.setPlainText("\n".join(line for raw, line in self.logs if value or not raw))
        self.console.verticalScrollBar().setValue(self.console.verticalScrollBar().maximum())

    def clear_log(self):
        self.logs.clear()
        self.console.clear()

    def append_logs(self, entries):
        self.logs.extend(entries)
        text = "\n".join(line for raw, line in entries if self.hex.isChecked() or not raw)
        if text:
            self.console.appendPlainText(text)

    def error(self, text):
        self.append_logs([(False, datetime.now().strftime("%H:%M:%S") + "   " + text)])
        self.statusBar().showMessage(text, 15000)
        self.enable_actions()

    def import_file(self):
        path, _ = QFileDialog.getOpenFileName(self, "导入留言 · 0.3 至 30 秒", "", "WAV 音频 (*.wav)")
        if path:
            self.call("import", path)

    def set_recording(self, active):
        self.recording_now = active
        if active:
            self.record_start = time.monotonic()
            self.record_tick()
            self.record_clock.start()
        else:
            self.record_clock.stop()
            self.record.setText("录音留言")
        self.enable_actions()

    def record_tick(self):
        self.record.setText(f"结束录音  {int(time.monotonic() - self.record_start):02d}s")

    def remove_pair(self):
        if QMessageBox.question(self, "删除配对", f"删除 Windows 与 {self.combo.currentText()} 的配对？") == QMessageBox.StandardButton.Yes:
            self.busy_action("unpair", self.combo.currentData())

    def for_message(self, action):
        if self.out_tabs.currentIndex() not in (0, 1):
            return
        table = self.playlist if self.out_tabs.currentIndex() == 0 else self.messages
        ident = table.selected_id()
        if ident is None:
            return
        if action == "delete" and QMessageBox.question(self, "删除留言", f"删除留言 #{ident}？") != QMessageBox.StandardButton.Yes:
            return
        self.call(action, ident)

    def clear_playlist(self):
        if QMessageBox.question(self, "清空播放列表", "删除挂坠播放列表中的全部留言和音频？") == QMessageBox.StandardButton.Yes:
            self.call("delete", 0)

    def move_selected(self, delta):
        ident = self.playlist.selected_id()
        row = next((r for r in self.snap.get("playlist", []) if r["msg_id"] == ident), None)
        version = self.snap.get("device", {}).get("list_version")
        if row and row["remote_state"] != 0 and version is not None:
            self.call("move", ident, row["position"] + delta, version)

    def settings(self):
        dialog = QDialog(self)
        dialog.setWindowTitle("传输窗口与丢包设置")
        layout = QFormLayout(dialog)
        fields = []
        for label, low, high, value in (("窗口包数", 1, 8, self.window_size),
                                      ("上行每 N 包丢 1 包", 0, 65535, self.up_loss),
                                      ("下行每 N 包丢 1 包", 0, 65535, self.down_loss)):
            field = QSpinBox()
            field.setRange(low, high)
            if low == 0:
                field.setSpecialValueText("关闭")
            field.setValue(value)
            layout.addRow(label, field)
            fields.append(field)
        if self.accept(dialog, layout):
            self.window_size, self.up_loss, self.down_loss = [f.value() for f in fields]
            self.call("settings", self.window_size, self.up_loss, self.down_loss)

    def manual_command(self):
        dialog = QDialog(self)
        dialog.setWindowTitle("手动发送 CONTROL 命令")
        layout = QFormLayout(dialog)
        ops = QComboBox()
        ops.setEditable(True)
        for op in Op:
            ops.addItem(f"0x{op:02x}  {op.name}")
        ops.setCurrentText("0x30  PING")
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
                self.error("请输入范围内的十进制整数或 0x 十六进制整数")
                return
            self.call("command", op, *args)

    @staticmethod
    def accept(dialog, layout):
        buttons = QDialogButtonBox(QDialogButtonBox.StandardButton.Ok | QDialogButtonBox.StandardButton.Cancel)
        buttons.accepted.connect(dialog.accept)
        buttons.rejected.connect(dialog.reject)
        layout.addRow(buttons)
        return dialog.exec() == QDialog.DialogCode.Accepted
