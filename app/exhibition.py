"""展会展示模式：1:1 复刻 luckylink_app（Flutter）视觉与交互的双手机并排展示窗口。

每台手机可独立绑定一台真实连接的 LuckyLink Charm（实时双向收发真实问候与语音），
也可选择「不连接（模拟演示）」进行无硬件离机演示。支持中/英文切换、全屏及隐藏展台控制栏。
"""
import tempfile
import time
from datetime import datetime
from pathlib import Path

from PySide6.QtCore import QSignalBlocker, Qt, QTimer, QUrl, Signal
from PySide6.QtGui import QFont
from PySide6.QtMultimedia import QAudioOutput, QMediaPlayer
from PySide6.QtWidgets import (
    QComboBox, QDialog, QFrame, QHBoxLayout, QLabel, QLineEdit, QPushButton,
    QScrollArea, QSizePolicy, QVBoxLayout, QWidget,
)

from .protocol import wav_header
from .storage import COMPLETE, DELETED, FAILED, PLAYED, PLAYING, QUEUED, RECEIVING, SENDING, SENT

# luckylink_app/lib/ui/theme.dart 原生品牌色板
CHARM_RED = "#C2453F"
CHARM_CREAM = "#EFE6D2"
CHARM_GREEN = "#3A8466"
INK = "#2B2522"
SURFACE = "#FFFBF5"

EXHIBITION_STYLE = f"""
QDialog#exhibitionRoot {{ background: #ECE6DC; color: {INK}; font-family: "Microsoft YaHei UI", "Segoe UI"; }}
QLabel {{ color: {INK}; background: transparent; }}
QFrame#stageBar {{ background: #FFFFFF; border-bottom: 1px solid #D5CBBF; min-height: 48px; }}
QFrame#phoneBezel {{
    background: #1E1C1B;
    border-radius: 38px;
    border: 2px solid #3C3836;
}}
QFrame#phoneScreen {{
    background: {SURFACE};
    border-radius: 28px;
}}
QFrame#phoneAppBar {{
    background: {SURFACE};
    border-bottom: 1px solid #EFE7DB;
    border-top-left-radius: 28px;
    border-top-right-radius: 28px;
}}
QFrame#composer {{
    background: #FFFFFF;
    border-top: 1px solid #EFE7DB;
    border-bottom-left-radius: 28px;
    border-bottom-right-radius: 28px;
}}
QFrame#notch {{ background: #1E1C1B; border-radius: 9px; }}
QFrame#homeIndicator {{ background: #D2C8BA; border-radius: 2px; }}
QLabel#statusBarText {{ color: {INK}; font-size: 12px; font-weight: 700; }}
QLabel#elderTitle {{ color: {INK}; font-size: 20px; font-weight: 800; }}
QLabel#charmChipOn {{
    background: #E2F3EA; color: #24684C; border: 1px solid #B7DEC9;
    border-radius: 12px; padding: 4px 10px; font-size: 12px; font-weight: 700;
}}
QLabel#charmChipWait {{
    background: #FFF1DB; color: #9C4E00; border: 1px solid #EBC68E;
    border-radius: 12px; padding: 4px 10px; font-size: 12px; font-weight: 700;
}}
QLabel#charmChipOff {{
    background: #EAE5DE; color: #544C46; border: 1px solid #D5CEC4;
    border-radius: 12px; padding: 4px 10px; font-size: 12px; font-weight: 700;
}}
QLabel#toastBanner {{
    background: #2B2522; color: #FFFBF5; border-radius: 10px;
    padding: 6px 12px; font-size: 12px;
}}
QPushButton#helloBtn {{
    background: #E3F1EA; color: {CHARM_GREEN}; border: none;
    border-radius: 22px; min-height: 44px; font-size: 14px; font-weight: 700;
    padding: 0 12px;
}}
QPushButton#helloBtn:hover {{ background: #D5EADF; }}
QPushButton#helloBtn:disabled {{ background: #F0EFEA; color: #9C948E; }}
QPushButton#talkBtn {{
    background: #F8E4E2; color: {CHARM_RED}; border: none;
    border-radius: 22px; min-height: 44px; font-size: 14px; font-weight: 700;
    padding: 0 12px;
}}
QPushButton#talkBtn:hover {{ background: #F3D5D2; }}
QPushButton#talkBtn[recording="true"] {{
    background: {CHARM_RED}; color: #FFFFFF;
}}
QPushButton#talkBtn:disabled {{ background: #F0EFEA; color: #9C948E; }}
QPushButton#playFirstChip {{
    background: #F6F1E9; color: #4A413B; border: 1px solid #DDD2C2;
    border-radius: 13px; padding: 3px 12px; font-size: 12px; font-weight: 600;
}}
QPushButton#playFirstChip:checked {{
    background: #FBE9E7; color: {CHARM_RED}; border-color: {CHARM_RED};
}}
QPushButton#simBtn {{
    background: #FFFFFF; color: {INK}; border: 1px solid #CBBFB0;
    border-radius: 6px; padding: 4px 8px; font-size: 12px; font-weight: 600;
}}
QPushButton#simBtn:hover {{ background: #F7F2EA; border-color: {CHARM_GREEN}; color: {CHARM_GREEN}; }}
QPushButton#stageBtn {{
    background: #FFFFFF; color: {INK}; border: 1px solid #BFB4A5;
    border-radius: 6px; padding: 6px 14px; font-size: 13px; font-weight: 600;
}}
QPushButton#stageBtn:hover {{ background: #F3ECE2; border-color: {CHARM_GREEN}; color: {CHARM_GREEN}; }}
QComboBox, QLineEdit {{
    background: #FFFFFF; color: {INK}; border: 1px solid #C6BBB0;
    border-radius: 6px; padding: 4px 8px; font-size: 12px;
}}
QComboBox QAbstractItemView {{ background: #FFFFFF; color: {INK}; selection-background-color: #E3F1EA; selection-color: {INK}; }}
"""


I18N = {
    "en": dict(
        connected="● Charm connected",
        connecting="◌ Connecting…",
        offline="○ Charm offline",
        sim="● Demo · Simulated",
        empty="Nothing yet.\nHellos and voice messages will show up here.",
        hello_from="{elder} is thinking of you",
        hello_you="You sent a hello",
        voice_from="{elder} · voice {s} s",
        voice_you="You · voice {s} s",
        say_hello="♥  Say hello",
        hold_talk="🎙  Hold to talk",
        recording="●  Recording · {left}s",
        play_first="⬆ Play first",
        hold_hint="Hold the button while you speak, then let go to send.",
        too_short="Too short. Hold the button while you speak.",
        hello_sent="Hello sent — charm breathes yellow until {elder} presses button 1.",
        just_now="just now",
        min_ago="{n} min ago",
        h_ago="{n} h ago",
        st_queued="Waiting",
        st_sending="Sending {pct}%",
        st_on_charm="On charm",
        st_playing="Playing now",
        st_heard="Heard",
        st_waiting="Waiting for {elder}",
        st_seen="Seen · {s}s",
        st_timeout="Not seen (12h)",
        st_failed="Failed",
        st_deleted="Removed",
        st_receiving="Receiving {pct}%",
    ),
    "zh": dict(
        connected="● 挂坠已连接",
        connecting="◌ 正在连接…",
        offline="○ 挂坠未连接",
        sim="● 离机模拟演示",
        empty="还没有消息\n来自挂坠和家人的问候与语音会显示在这里。",
        hello_from="{elder}向你打招呼",
        hello_you="你发出了一个问候",
        voice_from="{elder} · 语音 {s} 秒",
        voice_you="你 · 语音 {s} 秒",
        say_hello="♥  打个招呼",
        hold_talk="🎙  按住说话",
        recording="●  录音中 · 剩 {left} 秒",
        play_first="⬆ 优先播放",
        hold_hint="请按住按钮说话，松开后自动发送。",
        too_short="录音太短，请按住按钮说话。",
        hello_sent="已发送问候，挂坠黄灯呼吸提示，等待{elder}按按键1确认。",
        just_now="刚刚",
        min_ago="{n} 分钟前",
        h_ago="{n} 小时前",
        st_queued="等待发送",
        st_sending="发送中 {pct}%",
        st_on_charm="已在挂坠中",
        st_playing="正在播放",
        st_heard="对方已听",
        st_waiting="等待确认",
        st_seen="已看到 · {s}秒",
        st_timeout="12小时未确认",
        st_failed="发送失败",
        st_deleted="已撤回",
        st_receiving="接收中 {pct}%",
    ),
}


def format_ago(ts, lang):
    t = I18N[lang]
    if not ts:
        return t["just_now"]
    delta = max(0, int(time.time() - ts))
    if delta < 60:
        return t["just_now"]
    if delta < 3600:
        return t["min_ago"].format(n=delta // 60)
    if delta < 86400:
        return t["h_ago"].format(n=delta // 3600)
    return datetime.fromtimestamp(ts).strftime("%m/%d %H:%M")


class BubbleWidget(QFrame):
    """单条问候 / 语音气泡，1:1 还原 luckylink_app/lib/ui/feed.dart 样式。"""

    def __init__(self, item, playing, on_play, on_cancel):
        super().__init__()
        from_charm = item["from_charm"]
        is_hello = item["kind"] == "hello"
        bg = CHARM_CREAM if from_charm else ("#E3F1EA" if is_hello else "#F8E4E2")

        outer = QHBoxLayout(self)
        outer.setContentsMargins(6, 3, 6, 3)
        if not from_charm:
            outer.addStretch(1)

        card = QFrame()
        card.setStyleSheet(f"QFrame {{ background: {bg}; border-radius: 16px; }}")
        card.setMaximumWidth(275)
        row = QHBoxLayout(card)
        row.setContentsMargins(12, 9, 10, 9)
        row.setSpacing(9)

        if is_hello:
            icon = QLabel("♥")
            icon.setStyleSheet(f"color: {CHARM_RED if from_charm else CHARM_GREEN}; font-size: 20px; font-weight: 700;")
            row.addWidget(icon)
        else:
            play_btn = QPushButton("■" if playing else "▶")
            play_btn.setFixedSize(34, 34)
            play_btn.setEnabled(bool(item.get("playable")))
            play_btn.setStyleSheet(
                f"QPushButton {{ background: rgba(255,255,255,0.75); color: {INK}; border: none; "
                f"border-radius: 17px; font-size: 13px; font-weight: 700; }}"
                f"QPushButton:hover {{ background: #FFFFFF; }}"
                f"QPushButton:disabled {{ color: #A89F98; }}"
            )
            play_btn.clicked.connect(lambda checked=False: on_play(item))
            row.addWidget(play_btn)

        col = QVBoxLayout()
        col.setSpacing(2)
        title = QLabel(item["title"])
        title.setWordWrap(True)
        title.setStyleSheet(f"color: {INK}; font-size: 13px; font-weight: 700; background: transparent;")
        col.addWidget(title)
        sub = QLabel(item["subtitle"])
        sub.setWordWrap(True)
        sub.setStyleSheet("color: #6B615A; font-size: 11px; background: transparent;")
        col.addWidget(sub)
        row.addLayout(col, 1)

        if item.get("cancellable") and on_cancel is not None:
            undo = QPushButton("↩")
            undo.setToolTip("撤回 / Take back")
            undo.setFixedSize(26, 26)
            undo.setStyleSheet(
                "QPushButton { background: transparent; color: #6B615A; border: none; font-size: 14px; }"
                "QPushButton:hover { color: #C2453F; }"
            )
            undo.clicked.connect(lambda checked=False: on_cancel(item))
            row.addWidget(undo)

        outer.addWidget(card)
        if from_charm:
            outer.addStretch(1)


class PhoneMockup(QWidget):
    """单台模拟手机（含外框 + luckylink_app 界面 + 底部独立绑定/模拟条）。"""
    play_requested = Signal(str, object)    # (phone_id, item)

    def __init__(self, phone_id, default_en, default_zh, worker, parent=None):
        super().__init__(parent)
        self.phone_id = phone_id
        self.default_en = default_en
        self.default_zh = default_zh
        self.worker = worker
        self.lang = "en"
        self.bound_key = ""          # "" = 离机模拟；否则为真实设备 key
        self.all_summaries = {}
        self.all_details = {}
        self.summary = {}
        self.detail = {}
        self.playing_item_id = None
        self.play_first = False
        self.recording_here = False
        self.rec_press_at = 0.0
        self.sim_items = []
        self.sim_seq = 1
        self._last_feed_sig = None

        root = QVBoxLayout(self)
        root.setContentsMargins(0, 0, 0, 0)
        root.setSpacing(8)
        root.setAlignment(Qt.AlignmentFlag.AlignHCenter)

        # ---- 手机外框（高度随窗口自适应，不再写死 700px 导致小屏被裁切） ----
        bezel = QFrame()
        bezel.setObjectName("phoneBezel")
        bezel.setMinimumSize(320, 460)
        bezel.setMaximumWidth(400)
        bezel.setSizePolicy(QSizePolicy.Policy.Preferred, QSizePolicy.Policy.Expanding)
        bezel_lay = QVBoxLayout(bezel)
        bezel_lay.setContentsMargins(9, 9, 9, 9)
        root.addWidget(bezel, 1)

        screen = QFrame()
        screen.setObjectName("phoneScreen")
        screen_lay = QVBoxLayout(screen)
        screen_lay.setContentsMargins(0, 0, 0, 0)
        screen_lay.setSpacing(0)
        bezel_lay.addWidget(screen)

        # 状态栏 + 灵动岛
        sbar = QHBoxLayout()
        sbar.setContentsMargins(20, 8, 20, 4)
        self.clock_lbl = QLabel(datetime.now().strftime("%H:%M"))
        self.clock_lbl.setObjectName("statusBarText")
        sbar.addWidget(self.clock_lbl)
        sbar.addStretch()
        notch = QFrame()
        notch.setObjectName("notch")
        notch.setFixedSize(88, 18)
        sbar.addWidget(notch)
        sbar.addStretch()
        sig_lbl = QLabel("5G  100%")
        sig_lbl.setObjectName("statusBarText")
        sbar.addWidget(sig_lbl)
        screen_lay.addLayout(sbar)

        # AppBar（老人名字 + CharmChip）
        appbar = QFrame()
        appbar.setObjectName("phoneAppBar")
        ab_row = QHBoxLayout(appbar)
        ab_row.setContentsMargins(16, 8, 14, 10)
        self.elder_lbl = QLabel(default_en)
        self.elder_lbl.setObjectName("elderTitle")
        ab_row.addWidget(self.elder_lbl)
        ab_row.addStretch()
        self.chip = QLabel(I18N["en"]["sim"])
        self.chip.setObjectName("charmChipOn")
        ab_row.addWidget(self.chip)
        screen_lay.addWidget(appbar)

        # Feed 聊天区
        self.scroll = QScrollArea()
        self.scroll.setWidgetResizable(True)
        self.scroll.setFrameShape(QFrame.Shape.NoFrame)
        self.scroll.setStyleSheet(f"QScrollArea {{ background: {SURFACE}; border: none; }}")
        self.feed_host = QWidget()
        self.feed_host.setStyleSheet(f"background: {SURFACE};")
        self.feed_lay = QVBoxLayout(self.feed_host)
        self.feed_lay.setContentsMargins(8, 10, 8, 10)
        self.feed_lay.setSpacing(4)
        self.feed_lay.addStretch(1)
        self.scroll.setWidget(self.feed_host)
        screen_lay.addWidget(self.scroll, 1)

        # Toast 提示条（默认隐藏）
        self.toast = QLabel("")
        self.toast.setObjectName("toastBanner")
        self.toast.setWordWrap(True)
        self.toast.hide()
        toast_wrap = QHBoxLayout()
        toast_wrap.setContentsMargins(12, 4, 12, 6)
        toast_wrap.addWidget(self.toast)
        screen_lay.addLayout(toast_wrap)
        self.toast_timer = QTimer(self, singleShot=True, interval=3500)
        self.toast_timer.timeout.connect(self.toast.hide)

        # 底部 _Composer 浮起卡片
        composer = QFrame()
        composer.setObjectName("composer")
        comp_lay = QVBoxLayout(composer)
        comp_lay.setContentsMargins(14, 8, 14, 10)
        comp_lay.setSpacing(8)

        top_comp = QHBoxLayout()
        top_comp.addStretch()
        self.play_first_btn = QPushButton(I18N["en"]["play_first"])
        self.play_first_btn.setObjectName("playFirstChip")
        self.play_first_btn.setCheckable(True)
        self.play_first_btn.toggled.connect(self._on_play_first_toggled)
        top_comp.addWidget(self.play_first_btn)
        comp_lay.addLayout(top_comp)

        btns = QHBoxLayout()
        btns.setSpacing(10)
        self.hello_btn = QPushButton(I18N["en"]["say_hello"])
        self.hello_btn.setObjectName("helloBtn")
        self.hello_btn.clicked.connect(self._on_say_hello)
        btns.addWidget(self.hello_btn, 1)

        self.talk_btn = QPushButton(I18N["en"]["hold_talk"])
        self.talk_btn.setObjectName("talkBtn")
        self.talk_btn.pressed.connect(self._on_talk_pressed)
        self.talk_btn.released.connect(self._on_talk_released)
        btns.addWidget(self.talk_btn, 1)
        comp_lay.addLayout(btns)

        home_row = QHBoxLayout()
        home_row.setContentsMargins(0, 4, 0, 0)
        home_row.addStretch()
        home_ind = QFrame()
        home_ind.setObjectName("homeIndicator")
        home_ind.setFixedSize(110, 4)
        home_row.addWidget(home_ind)
        home_row.addStretch()
        comp_lay.addLayout(home_row)
        screen_lay.addWidget(composer)

        # ---- 手机下方展台控制条（可隐藏） ----
        self.controls_box = QWidget()
        self.controls_box.setMinimumWidth(320)
        self.controls_box.setMaximumWidth(400)
        ctrl_lay = QVBoxLayout(self.controls_box)
        ctrl_lay.setContentsMargins(2, 0, 2, 0)
        ctrl_lay.setSpacing(4)

        bind_row = QHBoxLayout()
        bind_row.setSpacing(6)
        self.name_edit = QLineEdit(default_en)
        self.name_edit.setFixedWidth(84)
        self.name_edit.setPlaceholderText("称呼")
        self.name_edit.textChanged.connect(self._on_name_edited)
        bind_row.addWidget(self.name_edit)

        self.device_combo = QComboBox()
        self.device_combo.currentIndexChanged.connect(self._on_bind_changed)
        bind_row.addWidget(self.device_combo, 1)
        ctrl_lay.addLayout(bind_row)

        # 离机模拟触发条（仅“不连接”时显示）
        self.sim_bar = QWidget()
        sim_row = QHBoxLayout(self.sim_bar)
        sim_row.setContentsMargins(0, 0, 0, 0)
        sim_row.setSpacing(4)
        for label, fn in (
            ("♥ 老人问候", self.sim_elder_hello),
            ("🎙 老人语音", self.sim_elder_voice),
            ("✓ 确认问候", self.sim_confirm_hello),
            ("▶ 播完留言", self.sim_finish_voice),
        ):
            b = QPushButton(label)
            b.setObjectName("simBtn")
            b.clicked.connect(lambda checked=False, f=fn: f())
            sim_row.addWidget(b)
        ctrl_lay.addWidget(self.sim_bar)
        root.addWidget(self.controls_box, 0)

        # 录音倒计时器
        self.rec_timer = QTimer(self, interval=200)
        self.rec_timer.timeout.connect(self._tick_recording)

        self.reset_sim_demo()
        self.update_choices([])

    # ---------------- 语言与状态 ----------------

    def set_language(self, lang):
        self.lang = lang
        if self.name_edit.text() in (self.default_en, self.default_zh):
            new_name = self.default_zh if lang == "zh" else self.default_en
            with QSignalBlocker(self.name_edit):
                self.name_edit.setText(new_name)
            self.elder_lbl.setText(new_name)
        t = I18N[lang]
        self.hello_btn.setText(t["say_hello"])
        self.play_first_btn.setText(t["play_first"])
        if not self.recording_here:
            self.talk_btn.setText(t["hold_talk"])
        self._last_feed_sig = None
        self.refresh_view()

    def set_controls_visible(self, visible):
        self.controls_box.setVisible(visible)

    def _on_name_edited(self, text):
        self.elder_lbl.setText(text.strip() or (self.default_zh if self.lang == "zh" else self.default_en))
        self._last_feed_sig = None
        self.refresh_view()

    def elder_name(self):
        return self.elder_lbl.text()

    def show_toast(self, text):
        self.toast.setText(text)
        self.toast.show()
        self.toast_timer.start()

    def update_choices(self, summaries):
        self.all_summaries = {s["key"]: s for s in summaries}
        with QSignalBlocker(self.device_combo):
            prev = self.bound_key
            self.device_combo.clear()
            self.device_combo.addItem("不连接（模拟演示）", "")
            for item in summaries:
                label = f"{item['name']}  [{item['short_id']}] · {item['phase']}"
                self.device_combo.addItem(label, item["key"])
            idx = self.device_combo.findData(prev)
            self.device_combo.setCurrentIndex(idx if idx >= 0 else 0)
            self.bound_key = self.device_combo.currentData() or ""
        self.summary = self.all_summaries.get(self.bound_key, {})
        self.detail = self.all_details.get(self.bound_key, self.detail if self.bound_key else {})
        self.sim_bar.setVisible(not self.bound_key)
        self.refresh_view()

    def bind_key(self, key):
        idx = self.device_combo.findData(key)
        if idx >= 0:
            self.device_combo.setCurrentIndex(idx)

    def _on_bind_changed(self):
        self.bound_key = self.device_combo.currentData() or ""
        self.summary = self.all_summaries.get(self.bound_key, {})
        self.detail = self.all_details.get(self.bound_key, {})
        self.sim_bar.setVisible(not self.bound_key)
        self._last_feed_sig = None
        self.refresh_view()

    def update_all_details(self, details_map):
        self.all_details = dict(details_map or {})
        if self.bound_key:
            self.detail = self.all_details.get(self.bound_key, {})
            self.refresh_view()

    def set_playing_item(self, item_id):
        if self.playing_item_id != item_id:
            self.playing_item_id = item_id
            self._last_feed_sig = None
            self.refresh_view()

    # ---------------- 模拟演示数据 ----------------

    def reset_sim_demo(self):
        now = time.time()
        self.sim_seq = 10
        self.sim_items = [
            dict(id="sim_1", from_charm=True, kind="hello", created_at=now - 180, duration_s=0,
                 state="received", playable=False, cancellable=False),
            dict(id="sim_2", from_charm=False, kind="voice", created_at=now - 90, duration_s=4,
                 state="heard", play_first=False, playable=False, cancellable=False),
        ]
        self._last_feed_sig = None
        self.refresh_view()

    def _next_sim_id(self):
        self.sim_seq += 1
        return f"sim_{self.sim_seq}"

    def sim_elder_hello(self):
        self.sim_items.append(dict(
            id=self._next_sim_id(), from_charm=True, kind="hello",
            created_at=time.time(), duration_s=0, state="received",
            playable=False, cancellable=False,
        ))
        self._last_feed_sig = None
        self.refresh_view(scroll_bottom=True)

    def sim_elder_voice(self):
        self.sim_items.append(dict(
            id=self._next_sim_id(), from_charm=True, kind="voice",
            created_at=time.time(), duration_s=5, state="received",
            playable=False, cancellable=False,
        ))
        self._last_feed_sig = None
        self.refresh_view(scroll_bottom=True)

    def sim_confirm_hello(self):
        for item in reversed(self.sim_items):
            if not item["from_charm"] and item["kind"] == "hello" and item["state"] == "waiting":
                item["state"] = "seen"
                item["waited_s"] = max(1, int(time.time() - item["created_at"]))
                self._last_feed_sig = None
                self.refresh_view()
                return
        self.show_toast("暂无待确认的家人问候" if self.lang == "zh" else "No pending family hello.")

    def sim_finish_voice(self):
        for item in self.sim_items:
            if not item["from_charm"] and item["kind"] == "voice" and item["state"] == "on_charm":
                item["state"] = "heard"
                item["cancellable"] = False
                self._last_feed_sig = None
                self.refresh_view()
                return
        self.show_toast("挂坠播放列表为空" if self.lang == "zh" else "No unread voice message on charm.")

    # ---------------- 手机按钮交互 ----------------

    def _on_play_first_toggled(self, checked):
        self.play_first = checked

    def _on_say_hello(self):
        t = I18N[self.lang]
        if self.bound_key:
            self.worker.call("hello", self.bound_key)
        else:
            self.sim_items.append(dict(
                id=self._next_sim_id(), from_charm=False, kind="hello",
                created_at=time.time(), duration_s=0, state="waiting",
                playable=False, cancellable=False,
            ))
            self._last_feed_sig = None
            self.refresh_view(scroll_bottom=True)
        self.show_toast(t["hello_sent"].format(elder=self.elder_name()))

    def _on_talk_pressed(self):
        self.rec_press_at = time.monotonic()
        self.recording_here = True
        self.talk_btn.setProperty("recording", True)
        self.talk_btn.style().unpolish(self.talk_btn)
        self.talk_btn.style().polish(self.talk_btn)
        self._tick_recording()
        self.rec_timer.start()
        if self.bound_key:
            self.worker.call("record", self.bound_key)

    def _tick_recording(self):
        elapsed = int(time.monotonic() - self.rec_press_at)
        left = max(0, 30 - elapsed)
        self.talk_btn.setText(I18N[self.lang]["recording"].format(left=left))
        if left == 0 and not self.bound_key:
            self._on_talk_released()

    def _on_talk_released(self):
        if not self.recording_here:
            return
        self.rec_timer.stop()
        elapsed = time.monotonic() - self.rec_press_at
        self.recording_here = False
        self.talk_btn.setProperty("recording", False)
        self.talk_btn.style().unpolish(self.talk_btn)
        self.talk_btn.style().polish(self.talk_btn)
        self.talk_btn.setText(I18N[self.lang]["hold_talk"])

        if self.bound_key:
            self.worker.call("record")
            if elapsed < 0.35:
                self.show_toast(I18N[self.lang]["too_short"])
        else:
            if elapsed < 0.35:
                self.show_toast(I18N[self.lang]["hold_hint"])
                return
            dur = max(1, min(30, round(elapsed)))
            self.sim_items.append(dict(
                id=self._next_sim_id(), from_charm=False, kind="voice",
                created_at=time.time(), duration_s=dur, state="on_charm",
                play_first=self.play_first, playable=False, cancellable=True,
            ))
            if self.play_first:
                self.play_first_btn.setChecked(False)
            self._last_feed_sig = None
            self.refresh_view(scroll_bottom=True)

    def _on_cancel_item(self, item):
        if self.bound_key and item.get("msg_id") is not None:
            self.worker.call("delete", self.bound_key, item["msg_id"])
        else:
            self.sim_items = [x for x in self.sim_items if x["id"] != item["id"]]
            self._last_feed_sig = None
            self.refresh_view()

    # ---------------- 渲染气泡时间线 ----------------

    def _build_feed_items(self):
        t = I18N[self.lang]
        elder = self.elder_name()
        if not self.bound_key:
            out = []
            for x in self.sim_items:
                if x["kind"] == "hello":
                    title = t["hello_from"].format(elder=elder) if x["from_charm"] else t["hello_you"]
                    if x["from_charm"]:
                        sub = format_ago(x["created_at"], self.lang)
                    elif x["state"] == "seen":
                        sub = f"{t['st_seen'].format(s=x.get('waited_s', 1))} · {format_ago(x['created_at'], self.lang)}"
                    else:
                        sub = f"{t['st_waiting'].format(elder=elder)} · {format_ago(x['created_at'], self.lang)}"
                else:
                    title = (t["voice_from"] if x["from_charm"] else t["voice_you"]).format(elder=elder, s=x["duration_s"])
                    if x["from_charm"]:
                        sub = format_ago(x["created_at"], self.lang)
                    else:
                        st_lbl = t["st_heard"] if x["state"] == "heard" else t["st_on_charm"]
                        parts = ([t["play_first"]] if x.get("play_first") else []) + [st_lbl, format_ago(x["created_at"], self.lang)]
                        sub = " · ".join(parts)
                out.append(dict(x, title=title, subtitle=sub))
            return out

        # 真实 Charm 数据合并：hello / clip / app_hello / message
        d = self.detail or {}
        entries = []
        for r in d.get("hello", []):
            ts = r.get("received_at") or 0
            entries.append((ts, 1, r["event_id"], dict(
                id=f"h_{r['event_id']}", from_charm=True, kind="hello",
                title=t["hello_from"].format(elder=elder),
                subtitle=format_ago(ts, self.lang),
                playable=False, cancellable=False,
            )))
        for r in d.get("clip", []):
            wav = r.get("wav_path") or ""
            dur = max(1, round((r.get("total_bytes") or 0) / 32000))
            pct = 100 * (r.get("next_offset") or 0) // max(1, r.get("total_bytes") or 1)
            playable = r.get("state") == COMPLETE and bool(wav) and Path(wav).is_file()
            ts = Path(wav).stat().st_mtime if playable else time.time()
            sub = format_ago(ts, self.lang) if playable else t["st_receiving"].format(pct=pct)
            entries.append((ts, 2, r["clip_id"], dict(
                id=f"c_{r['clip_id']}", from_charm=True, kind="voice",
                title=t["voice_from"].format(elder=elder, s=dur),
                subtitle=sub, playable=playable, wav_path=wav, cancellable=False,
            )))
        for r in d.get("app_hello", []):
            ts = r.get("created_at") or time.time()
            st = r.get("state") or ""
            if st == "已确认":
                st_txt = t["st_seen"].format(s=r.get("waited_s") or 0)
            elif st == "超时":
                st_txt = t["st_timeout"]
            else:
                st_txt = t["st_waiting"].format(elder=elder)
            entries.append((ts, 3, r["app_hello_id"], dict(
                id=f"ah_{r['app_hello_id']}", from_charm=False, kind="hello",
                title=t["hello_you"],
                subtitle=f"{st_txt} · {format_ago(ts, self.lang)}",
                playable=False, cancellable=False,
            )))
        for r in d.get("message", []):
            st = r.get("state") or ""
            if st in ("已取消", "已重新编号"):
                continue
            ts = r.get("last_synced_at") or (r["msg_id"] if r["msg_id"] > 1_000_000_000 else time.time())
            dur = max(1, round((r.get("total_bytes") or 0) / 32000))
            pct = 100 * (r.get("acked_offset") or 0) // max(1, r.get("total_bytes") or 1)
            st_txt = {
                QUEUED: t["st_queued"],
                SENDING: t["st_sending"].format(pct=pct),
                SENT: t["st_on_charm"],
                PLAYING: t["st_playing"],
                PLAYED: t["st_heard"],
                FAILED: t["st_failed"],
                DELETED: t["st_deleted"],
            }.get(st, st)
            pcm = r.get("pcm_path") or ""
            playable = bool(pcm) and Path(pcm).is_file()
            cancellable = st in (QUEUED, SENDING, SENT)
            entries.append((ts, 4, r["msg_id"], dict(
                id=f"m_{r['msg_id']}", msg_id=r["msg_id"], from_charm=False, kind="voice",
                title=t["voice_you"].format(s=dur),
                subtitle=f"{st_txt} · {format_ago(ts, self.lang)}",
                playable=playable, pcm_path=pcm, cancellable=cancellable,
            )))
        entries.sort(key=lambda x: (x[0], x[1], x[2]))
        return [x[3] for x in entries[-40:]]

    def refresh_view(self, scroll_bottom=False):
        self.clock_lbl.setText(datetime.now().strftime("%H:%M"))
        t = I18N[self.lang]
        if not self.bound_key:
            self.chip.setText(t["sim"])
            self.chip.setObjectName("charmChipOn")
            can_send = True
        else:
            ready = bool(self.summary.get("ready") or self.detail.get("ready"))
            active = bool(self.summary.get("active"))
            if ready:
                self.chip.setText(t["connected"])
                self.chip.setObjectName("charmChipOn")
            elif active:
                self.chip.setText(t["connecting"])
                self.chip.setObjectName("charmChipWait")
            else:
                self.chip.setText(t["offline"])
                self.chip.setObjectName("charmChipOff")
            dev = self.detail.get("device") or {}
            can_send = bool(self.summary.get("protocol") == 2 or dev.get("protocol") == 2)
        self.chip.style().unpolish(self.chip)
        self.chip.style().polish(self.chip)
        self.hello_btn.setEnabled(can_send and not self.recording_here)
        self.talk_btn.setEnabled(can_send or self.recording_here)

        items = self._build_feed_items()
        sig = [(x["id"], x["title"], x["subtitle"], x.get("playable"), x.get("cancellable"),
                x["id"] == self.playing_item_id) for x in items]
        if sig == self._last_feed_sig:
            return
        was_at_bottom = (self.scroll.verticalScrollBar().value() >= self.scroll.verticalScrollBar().maximum() - 20)
        self._last_feed_sig = sig

        while self.feed_lay.count():
            child = self.feed_lay.takeAt(0)
            if child.widget():
                child.widget().deleteLater()

        if not items:
            self.feed_lay.addStretch(1)
            empty = QLabel(t["empty"])
            empty.setAlignment(Qt.AlignmentFlag.AlignCenter)
            empty.setWordWrap(True)
            empty.setStyleSheet("color: #7E746D; font-size: 13px; padding: 24px;")
            self.feed_lay.addWidget(empty)
            self.feed_lay.addStretch(1)
        else:
            self.feed_lay.addStretch(1)
            for item in items:
                bubble = BubbleWidget(
                    item,
                    playing=(item["id"] == self.playing_item_id),
                    on_play=lambda it=item: self.play_requested.emit(self.phone_id, it),
                    on_cancel=self._on_cancel_item,
                )
                self.feed_lay.addWidget(bubble)

        if scroll_bottom or was_at_bottom:
            QTimer.singleShot(20, lambda: self.scroll.verticalScrollBar().setValue(
                self.scroll.verticalScrollBar().maximum()
            ))


class ExhibitionWindow(QDialog):
    """展会展示主窗口：并排展示两台模拟手机，各自可连真 Charm 或离机模拟。"""

    def __init__(self, parent, worker):
        super().__init__(parent, Qt.WindowType.Window)
        self.worker = worker
        self.setObjectName("exhibitionRoot")
        self.setWindowTitle("LuckyLink · 展会展示模式")
        self.setModal(False)
        self.setMinimumSize(760, 580)
        self.resize(960, 680)
        self.setStyleSheet(EXHIBITION_STYLE)
        self._temp_wavs = []
        self._playing_target = None     # (phone_id, item_id)

        outer = QVBoxLayout(self)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(0)

        # 顶部展台控制栏
        self.stage_bar = QFrame()
        self.stage_bar.setObjectName("stageBar")
        bar = QHBoxLayout(self.stage_bar)
        bar.setContentsMargins(18, 10, 18, 10)
        bar.setSpacing(10)
        title = QLabel("LuckyLink · 展会展示模式")
        title.setStyleSheet(f"color: {CHARM_RED}; font-size: 16px; font-weight: 800; background: transparent;")
        bar.addWidget(title)
        sub = QLabel("双手机并排演示 · 可分别连接真实 Charm 或离机模拟")
        sub.setStyleSheet(f"color: #3D3530; font-size: 13px; background: transparent;")
        bar.addWidget(sub)
        bar.addStretch()

        self.lang_btn = QPushButton("切换中文")
        self.lang_btn.setObjectName("stageBtn")
        self.lang_btn.clicked.connect(self.toggle_language)
        bar.addWidget(self.lang_btn)

        reset_btn = QPushButton("重置模拟数据")
        reset_btn.setObjectName("stageBtn")
        reset_btn.clicked.connect(self.reset_demo)
        bar.addWidget(reset_btn)

        self.fs_btn = QPushButton("全屏展示")
        self.fs_btn.setObjectName("stageBtn")
        self.fs_btn.clicked.connect(self.toggle_fullscreen)
        bar.addWidget(self.fs_btn)

        hide_btn = QPushButton("隐藏控制栏")
        hide_btn.setObjectName("stageBtn")
        hide_btn.clicked.connect(lambda: self.set_chrome_visible(False))
        bar.addWidget(hide_btn)
        outer.addWidget(self.stage_bar)

        # 中间双手机舞台
        stage = QWidget()
        stage_lay = QHBoxLayout(stage)
        stage_lay.setContentsMargins(20, 12, 20, 10)
        stage_lay.setSpacing(32)
        stage_lay.addStretch(1)

        self.phone_left = PhoneMockup("left", "Grandma", "奶奶", worker, self)
        self.phone_right = PhoneMockup("right", "Grandpa", "爷爷", worker, self)
        self.phones = (self.phone_left, self.phone_right)
        for p in self.phones:
            p.play_requested.connect(self._toggle_play)
            stage_lay.addWidget(p, 1)
        stage_lay.addStretch(1)
        outer.addWidget(stage, 1)

        # 隐藏控制栏后的恢复小按钮（默认隐藏）
        restore_row = QHBoxLayout()
        restore_row.setContentsMargins(0, 0, 14, 10)
        restore_row.addStretch()
        self.restore_btn = QPushButton("显示展台控制栏")
        self.restore_btn.setObjectName("stageBtn")
        self.restore_btn.clicked.connect(lambda: self.set_chrome_visible(True))
        self.restore_btn.hide()
        restore_row.addWidget(self.restore_btn)
        outer.addLayout(restore_row)

        # 音频播放器
        self.audio_out = QAudioOutput(self)
        self.player = QMediaPlayer(self)
        self.player.setAudioOutput(self.audio_out)
        self.player.playbackStateChanged.connect(self._on_playback_state)

        self.lang = "en"
        self.clock_timer = QTimer(self, interval=15000)
        self.clock_timer.timeout.connect(self._tick_views)
        self.clock_timer.start()

    def showEvent(self, event):
        super().showEvent(event)
        screen = self.screen()
        if screen is not None and not self.isFullScreen():
            avail = screen.availableGeometry()
            w = min(max(self.width(), 920), int(avail.width() * 0.92))
            h = min(max(self.height(), 640), int(avail.height() * 0.90))
            self.resize(w, h)
            self.move(avail.x() + (avail.width() - w) // 2, avail.y() + (avail.height() - h) // 2)
        self.worker.call("exhibition", True)

    def closeEvent(self, event):
        self.player.stop()
        self.worker.call("exhibition", False)
        for p in self._temp_wavs:
            p.unlink(missing_ok=True)
        self._temp_wavs.clear()
        super().closeEvent(event)

    def toggle_language(self):
        self.lang = "zh" if self.lang == "en" else "en"
        self.lang_btn.setText("Switch to English" if self.lang == "zh" else "切换中文")
        for p in self.phones:
            p.set_language(self.lang)

    def reset_demo(self):
        for p in self.phones:
            if not p.bound_key:
                p.reset_sim_demo()

    def toggle_fullscreen(self):
        if self.isFullScreen():
            self.showNormal()
            self.fs_btn.setText("全屏展示")
        else:
            self.showFullScreen()
            self.fs_btn.setText("退出全屏")

    def set_chrome_visible(self, visible):
        self.stage_bar.setVisible(visible)
        for p in self.phones:
            p.set_controls_visible(visible)
        self.restore_btn.setVisible(not visible)

    def update_devices(self, summaries):
        for p in self.phones:
            p.update_choices(summaries)

    def update_all_details(self, details_map):
        for p in self.phones:
            p.update_all_details(details_map)

    def _tick_views(self):
        for p in self.phones:
            p._last_feed_sig = None
            p.refresh_view()

    def _toggle_play(self, phone_id, item):
        target = (phone_id, item["id"])
        if self._playing_target == target and self.player.playbackState() == QMediaPlayer.PlaybackState.PlayingState:
            self.player.stop()
            return
        wav_path = item.get("wav_path")
        if not wav_path and item.get("pcm_path"):
            pcm_file = Path(item["pcm_path"])
            if pcm_file.is_file():
                pcm = pcm_file.read_bytes()
                tmp = tempfile.NamedTemporaryFile(suffix=".wav", delete=False)
                with tmp:
                    tmp.write(wav_header(len(pcm)) + pcm)
                wav_path = tmp.name
                self._temp_wavs.append(Path(wav_path))
        if not wav_path or not Path(wav_path).is_file():
            return
        self._playing_target = target
        for p in self.phones:
            p.set_playing_item(item["id"] if p.phone_id == phone_id else None)
        self.player.setSource(QUrl.fromLocalFile(str(wav_path)))
        self.player.play()

    def _on_playback_state(self, state):
        if state != QMediaPlayer.PlaybackState.PlayingState:
            self._playing_target = None
            for p in self.phones:
                p.set_playing_item(None)
