"""功能测试窗口：硬件与诊断命令的独立测试面板。

新增一项测试：
1. 继承 Section，设置 name（与 Worker.function_test 的名字一致）和 title，在 build() 里放控件；
2. 在 FunctionTests.SECTIONS 里加入这个类；
3. 在 Worker.action 里加对应动作，用 function_test(name, 协程) 包装，结果会回到该区块。
"""
from datetime import datetime

from PySide6.QtWidgets import (
    QDialog, QGroupBox, QHBoxLayout, QLabel, QPushButton, QScrollArea, QSpinBox,
    QVBoxLayout, QWidget,
)


class Section(QGroupBox):
    name = ""
    title = ""

    def __init__(self, call):
        super().__init__(self.title)
        self.call = call
        self.controls = []
        self.body = QVBoxLayout(self)
        self.body.setSpacing(8)
        self.build()
        self.result = QLabel("尚未执行")
        self.result.setWordWrap(True)
        self.result.setStyleSheet("color:#526675")
        self.body.addWidget(self.result)

    def build(self):
        raise NotImplementedError

    def note(self, text):
        label = QLabel(text)
        label.setWordWrap(True)
        label.setStyleSheet("color:#526675; font-weight:400")
        self.body.addWidget(label)

    def row(self):
        row = QHBoxLayout()
        row.setSpacing(6)
        self.body.addLayout(row)
        return row

    def button(self, label, fn, row, primary=False):
        item = QPushButton(label)
        item.setProperty("primary", primary)
        item.clicked.connect(lambda checked=False: fn())
        row.addWidget(item)
        self.controls.append(item)
        return item

    def set_ready(self, ready):
        for widget in self.controls:
            widget.setEnabled(ready)

    def run(self, action, *args, pending="已发送，等待挂坠回应…"):
        self.show_result(None, pending)
        self.call(action, *args)

    def show_result(self, ok, text):
        color = {True: "#13594f", False: "#b3261e"}.get(ok, "#526675")
        self.result.setStyleSheet(f"color:{color}; font-weight:400")
        self.result.setText(f"{datetime.now():%H:%M:%S}   {text}")


class RgbTest(Section):
    name = "rgb"
    title = "中央 RGB 灯 · 彩虹循环（RGB_TEST 0x50）"

    def build(self):
        self.note("让中央 RGB 灯持续彩虹色循环，检查灯珠和颜色顺序："
                  "应依次为 红 → 黄 → 绿 → 青 → 蓝 → 品红。彩虹优先于全部业务灯效（录音红色小灯不受影响），"
                  "断开连接不会停止，需点“停止”、重启或恢复出厂才结束；不持久化。")
        row = self.row()
        row.addWidget(QLabel("转一圈"))
        self.period = QSpinBox()
        self.period.setRange(500, 60000)
        self.period.setSingleStep(500)
        self.period.setValue(3000)
        self.period.setSuffix(" ms")
        row.addWidget(self.period)
        self.controls.append(self.period)
        self.start = self.button("开始彩虹", lambda: self.run("rgb_test", True, self.period.value()), row, True)
        self.stop = self.button("停止", lambda: self.run("rgb_test", False, 0), row)
        row.addStretch()


class FunctionTests(QDialog):
    SECTIONS = (RgbTest,)

    def __init__(self, parent, call):
        super().__init__(parent)
        self.setWindowTitle("功能测试")
        self.setModal(False)
        self.resize(560, 360)
        layout = QVBoxLayout(self)
        self.hint = QLabel()
        layout.addWidget(self.hint)
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setFrameShape(QScrollArea.Shape.NoFrame)
        holder = QWidget()
        holder.setObjectName("testsHolder")
        scroll.setStyleSheet("QScrollArea, QWidget#testsHolder { background: transparent; }")
        scroll.viewport().setAutoFillBackground(False)
        column = QVBoxLayout(holder)
        column.setContentsMargins(0, 0, 0, 0)
        self.sections = {}
        for cls in self.SECTIONS:
            section = cls(call)
            self.sections[cls.name] = section
            column.addWidget(section)
        column.addStretch()
        scroll.setWidget(holder)
        layout.addWidget(scroll, 1)
        self.set_ready(False)

    def set_ready(self, ready):
        self.hint.setText("已连接，可执行测试；结果同时写入主窗口通信日志。" if ready
                          else "请先连接挂坠并等待同步完成。")
        self.hint.setStyleSheet(f"color:{'#13594f' if ready else '#9a5b00'}")
        for section in self.sections.values():
            section.set_ready(ready)

    def show_result(self, name, ok, text):
        if name in self.sections:
            self.sections[name].show_result(ok, text)
