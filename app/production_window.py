"""生产测试窗口：按顺序测试单台挂坠全部硬件，人工项在“操作提示”区确认，结束时保存报告。

多设备模式下一次只测一台：打开时选定目标设备，测试期间仅暂停该设备的自动上下行，其余设备照常工作。
测试项和门限在 production_test.py；本文件只负责显示和把操作员的选择交回后台。
"""
from pathlib import Path

from PySide6.QtCore import QSignalBlocker, Qt, QUrl
from PySide6.QtGui import QColor, QDesktopServices, QFont
from PySide6.QtWidgets import (
    QAbstractItemView, QCheckBox, QComboBox, QDialog, QGroupBox, QHBoxLayout,
    QHeaderView, QLabel, QPushButton, QSpinBox, QTableWidget, QTableWidgetItem,
    QVBoxLayout,
)

from .production_test import ERROR, FAIL, NA, PASS, SKIP, STEPS

COLORS = {PASS: "#13594f", FAIL: "#b3261e", ERROR: "#b3261e", NA: "#7a8a94", SKIP: "#7a8a94",
          "进行中": "#315e8b"}
COLUMNS = ["", "序号", "测试项", "硬件", "方式", "结果", "测量值", "说明"]


class ProductionTest(QDialog):
    def __init__(self, parent, call, report_dir):
        super().__init__(parent)
        self.call, self.report_dir = call, Path(report_dir)
        self.ready = self.running = self.has_results = self.number_active = False
        self.devices_map = {}
        self.target_key = ""
        self.setWindowTitle("生产测试")
        self.setModal(False)
        self.resize(1080, 760)
        layout = QVBoxLayout(self)

        head = QHBoxLayout()
        head.addWidget(QLabel("目标设备"))
        self.target_combo = QComboBox()
        self.target_combo.setMinimumWidth(240)
        self.target_combo.currentIndexChanged.connect(self._on_target_changed)
        head.addWidget(self.target_combo)
        self.device = QLabel("请先连接挂坠并等待同步完成。")
        head.addWidget(self.device, 1)
        self.overall = QLabel("")
        self.overall.setStyleSheet("font-size:20px; font-weight:700")
        head.addWidget(self.overall)
        layout.addLayout(head)

        self.table = QTableWidget(len(STEPS), len(COLUMNS))
        self.table.setHorizontalHeaderLabels(COLUMNS)
        self.table.verticalHeader().hide()
        self.table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.table.setAlternatingRowColors(True)
        header = self.table.horizontalHeader()
        for col in range(len(COLUMNS)):
            header.setSectionResizeMode(col, QHeaderView.ResizeMode.ResizeToContents)
        header.setSectionResizeMode(6, QHeaderView.ResizeMode.Stretch)
        for row, step in enumerate(STEPS):
            check = QTableWidgetItem()
            check.setFlags(Qt.ItemFlag.ItemIsUserCheckable | Qt.ItemFlag.ItemIsEnabled)
            check.setCheckState(Qt.CheckState.Checked)
            self.table.setItem(row, 0, check)
            for col, text in enumerate((row, step.title, step.hardware, step.mode, "", "", ""), 1):
                self.table.setItem(row, col, QTableWidgetItem(str(text)))
        layout.addWidget(self.table, 1)

        box = QGroupBox("操作提示")
        prompt = QVBoxLayout(box)
        self.prompt = QLabel("点击“开始测试”。人工确认的项目会在这里提示。测试期间仅暂停目标设备的自动收发。")
        self.prompt.setWordWrap(True)
        self.prompt.setFont(QFont("Microsoft YaHei UI", 13))
        prompt.addWidget(self.prompt)
        answer = QHBoxLayout()
        self.number = QSpinBox()
        self.number.setRange(2500, 4500)
        self.number.setSuffix(" mV")
        self.number.hide()
        answer.addWidget(self.number)
        self.choices = QHBoxLayout()
        answer.addLayout(self.choices)
        answer.addStretch()
        prompt.addLayout(answer)
        layout.addWidget(box)

        options = QHBoxLayout()
        self.reset = QCheckBox("结束时让挂坠恢复出厂并睡眠、删除 Windows 配对（装箱前勾选；按任一键唤醒）")
        options.addWidget(self.reset)
        options.addStretch()
        layout.addLayout(options)

        buttons = QHBoxLayout()
        self.start = self.button("开始测试", self.start_checked, buttons, True)
        self.retest = self.button("重测选中", self.retest_selected, buttons)
        self.stop = self.button("停止", lambda: self.call("ptest_stop"), buttons)
        self.finish = self.button("结束测试并保存报告", self.finish_test, buttons, True)
        buttons.addStretch()
        self.button("打开报告目录", self.open_reports, buttons)
        layout.addLayout(buttons)
        self.update_buttons()

    @staticmethod
    def button(label, fn, row, primary=False):
        item = QPushButton(label)
        item.setProperty("primary", primary)
        item.clicked.connect(lambda checked=False: fn())
        row.addWidget(item)
        return item

    # ---------------- 状态 ----------------

    def update_devices(self, summaries, preferred_key=""):
        self.devices_map = {item["key"]: item for item in summaries}
        chosen = self.target_key if (self.running or self.has_results) else (self.target_key or preferred_key)
        if chosen not in self.devices_map and preferred_key in self.devices_map:
            chosen = preferred_key
        with QSignalBlocker(self.target_combo):
            self.target_combo.clear()
            for item in summaries:
                label = f"{item['name']}  [{item['short_id']}]  ·  {item['phase']}"
                self.target_combo.addItem(label, item["key"])
            idx = self.target_combo.findData(chosen)
            if idx < 0 and summaries:
                idx = 0
            self.target_combo.setCurrentIndex(idx)
        self.target_key = self.target_combo.currentData() or ""
        self._refresh_target()

    def select_device(self, key):
        if self.running or self.has_results:
            return
        idx = self.target_combo.findData(key)
        if idx >= 0:
            self.target_combo.setCurrentIndex(idx)

    def _on_target_changed(self):
        self.target_key = self.target_combo.currentData() or ""
        self._refresh_target()

    def _refresh_target(self):
        item = self.devices_map.get(self.target_key)
        self.ready = bool(item and item.get("ready"))
        if item:
            self.device.setText(
                f"ID {item.get('device_id') or '—'}    固件 {item.get('fw', '—')}    "
                f"{'已就绪' if self.ready else item.get('phase', '未就绪')}"
            )
        else:
            self.device.setText("请先连接挂坠并等待同步完成。")
        self.update_buttons()

    def update_buttons(self):
        self.target_combo.setEnabled(not self.running and not self.has_results)
        self.start.setEnabled(self.ready and not self.running)
        self.retest.setEnabled(self.ready and not self.running and self.has_results)
        self.stop.setEnabled(self.running)
        self.finish.setEnabled(self.ready and not self.running and self.has_results)

    def set_cell(self, row, col, text, color=None):
        item = self.table.item(row, col)
        item.setText(text)
        item.setForeground(QColor(color) if color else QColor("#182d3b"))

    def clear_results(self):
        for row in range(len(STEPS)):
            for col in (5, 6, 7):
                self.set_cell(row, col, "")
        self.overall.setText("")
        self.has_results = False

    def show_prompt(self, text, choices, number):
        while self.choices.count():
            widget = self.choices.takeAt(0).widget()
            if widget:
                widget.deleteLater()
        self.prompt.setText(text or ("测试进行中…" if self.running else ""))
        self.number_active = number is not None
        self.number.setVisible(self.number_active)
        if number is not None:
            self.number.setValue(max(2500, min(4500, int(number))))
        for choice in choices:
            primary = choice in (PASS, "开始", "比对")
            item = self.button(choice, lambda c=choice: self.answer(c), self.choices, primary)
            if choice in (FAIL,):
                item.setStyleSheet("color:#b3261e")
        if choices:
            self.raise_()
            self.activateWindow()

    def answer(self, choice):
        value = self.number.value() if self.number_active else None
        self.show_prompt("", [], None)
        self.call("ptest_answer", choice, value)

    # ---------------- 后台事件 ----------------

    def on_event(self, key, event):
        if key and self.target_key and key != self.target_key:
            return
        kind = event["type"]
        if kind == "reset":
            self.clear_results()
        elif kind == "step":
            row = event["index"]
            color = COLORS.get(event["state"])
            self.set_cell(row, 5, event["state"], color)
            self.set_cell(row, 6, event["value"])
            self.set_cell(row, 7, event["note"], color if event["state"] in (FAIL, ERROR) else None)
            self.table.scrollToItem(self.table.item(row, 0))
            self.has_results = True
        elif kind == "prompt":
            self.show_prompt(event["text"], event["choices"], event["number"])
        elif kind == "ran":
            self.running = False
            failed = event["failed"]
            self.set_overall(event["overall"])
            text = ("全部通过。" if not failed else
                    f"{len(failed)} 项不通过：" + "、".join(STEPS[i].title for i in failed) +
                    "。可选中后“重测选中”。")
            self.show_prompt(text + "确认后点“结束测试并保存报告”。", [], None)
        elif kind == "error":
            self.running = False
            self.show_prompt(event["text"], [], None)
        elif kind == "finished":
            self.running = False
            self.has_results = False
            self.set_overall(event["overall"])
            tail = "挂坠已恢复出厂并进入睡眠，可以装箱（按任一键唤醒）。" if event["reset"] else "挂坠已退出测试模式。"
            self.show_prompt(f"测试结束（{event['overall'] or '未完成'}）。报告：{event['path']}。{tail}", [], None)
        self.update_buttons()

    def set_overall(self, overall):
        self.overall.setText(overall or "")
        self.overall.setStyleSheet(f"font-size:20px; font-weight:700; color:{COLORS.get(overall, '#526675')}")

    # ---------------- 操作 ----------------

    def run(self, indices):
        if not self.target_key:
            self.show_prompt("请先选择一台已就绪的挂坠。", [], None)
            return
        if not indices:
            self.show_prompt("请至少勾选或选中一项。", [], None)
            return
        self.running = True
        self.overall.setText("")
        self.show_prompt("", [], None)
        self.update_buttons()
        self.call("ptest_start", self.target_key, indices)

    def start_checked(self):
        self.run([row for row in range(len(STEPS))
                  if self.table.item(row, 0).checkState() == Qt.CheckState.Checked])

    def retest_selected(self):
        self.run(sorted({index.row() for index in self.table.selectionModel().selectedRows()}))

    def finish_test(self):
        self.call("ptest_finish", self.reset.isChecked())

    def open_reports(self):
        self.report_dir.mkdir(parents=True, exist_ok=True)
        QDesktopServices.openUrl(QUrl.fromLocalFile(str(self.report_dir)))

    def closeEvent(self, event):
        if self.running:
            self.call("ptest_close")
            self.running = False
            self.update_buttons()
        super().closeEvent(event)
