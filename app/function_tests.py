"""功能测试窗口：硬件与诊断命令的独立测试面板。

新增一项测试：
1. 继承 Section，设置 name（与 Worker.function_test 的名字一致）和 title，在 build() 里放控件；
2. 在 FunctionTests.SECTIONS 里加入这个类；
3. 在 Worker.action 里加对应动作，用 function_test(key, name, 协程) 包装，结果会回到该区块。
"""
from datetime import datetime

from PySide6.QtWidgets import (
    QDialog, QGroupBox, QHBoxLayout, QLabel, QMessageBox, QPushButton, QScrollArea,
    QSpinBox, QVBoxLayout, QWidget,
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


class BatteryTest(Section):
    name = "battery"
    title = "电池电压读取（READ_BATTERY 0x54）"

    def build(self):
        self.note("按需读取一次已校准电池电压（mV），只读，不改变挂坠电量状态或灯效。"
                  "录音、播放或接收留言期间读到的是带载电压，会偏低；"
                  "读数超出 2500～4500 mV 时固件返回 IO_ERROR(10) 并附带原始读数，不支持时返回 UNSUPPORTED(13)。")
        row = self.row()
        self.read_btn = self.button("读取电池电压", lambda: self.run("battery_test"), row, True)
        row.addStretch()


class FactorySleepTest(Section):
    name = "factory_sleep"
    title = "恢复出厂并深度睡眠 · 出货装箱（TEST_MODE 0x51 arg0=2）"

    def build(self):
        self.note("依次发送 TEST_MODE(1) → TEST_MODE(2)：清空挂坠全部数据与绑定后进入深度睡眠（与两键按满 8 秒相同），"
                  "并自动删除本机 Windows 配对。按挂坠任一按键可唤醒（响提示音并开放 120 秒配对窗口）；"
                  "插着 USB 睡眠拔线可能唤醒，出货前建议在电池供电下操作。")
        row = self.row()
        self.sleep_btn = self.button("恢复出厂并睡眠", self._confirm_sleep, row)
        row.addStretch()

    def _confirm_sleep(self):
        if QMessageBox.question(
            self, "恢复出厂并睡眠",
            "挂坠将清空全部数据与绑定并进入深度睡眠，同时删除本机 Windows 配对。\n确认执行？",
        ) == QMessageBox.StandardButton.Yes:
            self.run("factory_sleep_test")


class FunctionTests(QDialog):
    SECTIONS = (RgbTest, BatteryTest, FactorySleepTest)

    def __init__(self, parent, call):
        super().__init__(parent)
        self._raw_call = call
        self.target_key = ""
        self.target_name = ""
        self.setWindowTitle("功能测试")
        self.setModal(False)
        self.resize(580, 440)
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
            section = cls(self._call_target)
            self.sections[cls.name] = section
            column.addWidget(section)
        column.addStretch()
        scroll.setWidget(holder)
        layout.addWidget(scroll, 1)
        self.set_ready(False)

    def _call_target(self, action, *args):
        if self.target_key:
            return self._raw_call(action, self.target_key, *args)
        return self._raw_call(action, *args)

    def set_ready(self, ready, key="", name=""):
        self.target_key = key or ""
        self.target_name = name or ""
        label = f"当前设备：{name} · " if name else ""
        self.hint.setText(f"{label}已就绪，可执行测试；结果同时写入主窗口通信日志。" if ready
                          else f"{label}请先选择并连接一台挂坠，等待同步完成。")
        self.hint.setStyleSheet(f"color:{'#13594f' if ready else '#9a5b00'}")
        for section in self.sections.values():
            section.set_ready(ready)

    def show_result(self, key, name, ok, text):
        if self.target_key and key and key != self.target_key:
            return
        if name in self.sections:
            self.sections[name].show_result(ok, text)
