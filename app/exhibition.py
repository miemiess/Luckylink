"""展会展示模式：1:1 复刻 luckylink_app（Flutter）视觉与家庭互通逻辑的双手机并排展示窗口。

左边代表奶奶（Grandma），右边代表孩子（Child），两台手机模拟真实互相绑定的家人，
共享同一条实时互通消息流（镜像视角：自己发的在右侧，对方发的在左侧）。
每台手机可独立绑定一台真实 LuckyLink Charm（硬件按键与手机操作双向实时互通），
也可不连接（离机模拟演示）。支持中/英文切换、全屏展示与隐藏控制栏。
"""
import math
import struct
import tempfile
import time
from datetime import datetime
from pathlib import Path

from PySide6.QtCore import QSignalBlocker, Qt, QTimer, QUrl, Signal
from PySide6.QtMultimedia import QAudioOutput, QMediaPlayer
from PySide6.QtWidgets import (
    QComboBox, QDialog, QFrame, QHBoxLayout, QLabel, QLineEdit, QPushButton,
    QScrollArea, QSizePolicy, QVBoxLayout, QWidget,
)

from .audio import Recorder
from .protocol import RATE, wav_header
from .storage import COMPLETE, DELETED, FAILED, PLAYED, PLAYING, QUEUED, SENDING, SENT


def _fake_battery_pct(device_key: str, connected_since: float) -> int:
    """为展台已连接的真实 Charm 生成自然稳定的模拟剩余电量（82%~96%，随在线时间极缓下降）。"""
    seed = sum(ord(ch) * (i + 1) for i, ch in enumerate(device_key or "0"))
    base = 84 + (seed % 13)  # 84% ~ 96%
    elapsed_min = max(0.0, (time.time() - connected_since) / 60.0)
    drop = int(elapsed_min // 18)  # 约每 18 分钟降 1%
    return max(72, base - drop)


def _make_chime_pcm(duration_s=1.0):
    """生成一段柔和的双音提示 PCM16（用于默认示例语音或无麦克风环境兜底）。"""
    total = int(RATE * duration_s)
    samples = []
    half = total // 2
    for i in range(total):
        freq = 523.25 if i < half else 659.25  # C5 -> E5
        local_i = i if i < half else i - half
        env = min(1.0, local_i / 400.0) * max(0.0, 1.0 - local_i / max(1, half))
        val = int(12000 * env * math.sin(2 * math.pi * freq * i / RATE))
        samples.append(max(-32768, min(32767, val)))
    return struct.pack(f"<{len(samples)}h", *samples)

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
QFrame#bridgeCard {{
    background: rgba(255, 251, 245, 0.92);
    border: 1px solid #DDD2C3;
    border-radius: 18px;
}}
QFrame#notch {{ background: #1E1C1B; border-radius: 9px; }}
QFrame#homeIndicator {{ background: #D2C8BA; border-radius: 2px; }}
QLabel#statusBarText {{ color: {INK}; font-size: 12px; font-weight: 700; }}
QLabel#roleBadge {{
    background: #F4ECE0; color: #5C4E45; border: 1px solid #DFD3C2;
    border-radius: 10px; padding: 2px 10px; font-size: 12px; font-weight: 700;
}}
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
        sim="● Family linked",
        empty="Nothing yet.\nHellos and voice messages will show up here.",
        hello_from="{peer} is thinking of you",
        hello_you="You sent a hello",
        voice_from="{peer} · voice {s} s",
        voice_you="You · voice {s} s",
        say_hello="♥  Say hello",
        hold_talk="🎙  Hold to talk",
        recording="●  Recording · {left}s",
        play_first="⬆ Play first",
        hold_hint="Hold the button while you speak, then let go to send.",
        too_short="Too short. Hold the button while you speak.",
        hello_sent="Hello sent to {peer} — charm breathes yellow until confirmed.",
        just_now="just now",
        min_ago="{n} min ago",
        h_ago="{n} h ago",
        st_queued="Waiting",
        st_sending="Sending {pct}%",
        st_on_charm="On charm",
        st_playing="Playing now",
        st_heard="Heard",
        st_waiting="Waiting for {peer}",
        st_seen="Seen · {s}s",
        st_timeout="Not seen (12h)",
        st_failed="Failed",
        st_deleted="Removed",
        bridge_title="Family Linked",
        bridge_sub="Live two-way sync",
        role_left="Grandma's Phone",
        role_right="Child's Phone",
    ),
    "zh": dict(
        connected="● 挂坠已连接",
        connecting="◌ 正在连接…",
        offline="○ 挂坠未连接",
        sim="● 家人已绑定",
        empty="还没有消息\n奶奶与孩子互发的问候和语音会实时显示在这里。",
        hello_from="{peer}向你打招呼",
        hello_you="你发出了一个问候",
        voice_from="{peer} · 语音 {s} 秒",
        voice_you="你 · 语音 {s} 秒",
        say_hello="♥  打个招呼",
        hold_talk="🎙  按住说话",
        recording="●  录音中 · 剩 {left} 秒",
        play_first="⬆ 优先播放",
        hold_hint="请按住按钮说话，松开后自动发送。",
        too_short="录音太短，请按住按钮说话。",
        hello_sent="已向{peer}发送问候，挂坠黄灯呼吸提示等待确认。",
        just_now="刚刚",
        min_ago="{n} 分钟前",
        h_ago="{n} 小时前",
        st_queued="等待发送",
        st_sending="发送中 {pct}%",
        st_on_charm="已在挂坠中",
        st_playing="正在播放",
        st_heard="对方已听",
        st_waiting="等待{peer}确认",
        st_seen="已看到 · {s}秒",
        st_timeout="12小时未确认",
        st_failed="发送失败",
        st_deleted="已撤回",
        bridge_title="家人实时互通",
        bridge_sub="双向同步问候与语音",
        role_left="奶奶的手机",
        role_right="孩子的手机",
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
        from_peer = item["from_peer"]
        is_hello = item["kind"] == "hello"
        bg = CHARM_CREAM if from_peer else ("#E3F1EA" if is_hello else "#F8E4E2")

        outer = QHBoxLayout(self)
        outer.setContentsMargins(6, 3, 6, 3)
        if not from_peer:
            outer.addStretch(1)

        card = QFrame()
        card.setStyleSheet(f"QFrame {{ background: {bg}; border-radius: 16px; }}")
        card.setMaximumWidth(285)
        row = QHBoxLayout(card)
        row.setContentsMargins(12, 9, 10, 9)
        row.setSpacing(9)

        if is_hello:
            icon = QLabel("♥")
            icon.setStyleSheet(f"color: {CHARM_RED if from_peer else CHARM_GREEN}; font-size: 20px; font-weight: 700;")
            row.addWidget(icon)
        else:
            play_btn = QPushButton("■" if playing else "▶")
            play_btn.setFixedSize(34, 34)
            play_btn.setEnabled(bool(item.get("playable")))
            play_btn.setStyleSheet(
                f"QPushButton {{ background: rgba(255,255,255,0.78); color: {INK}; border: none; "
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
        if from_peer:
            outer.addStretch(1)


class PhoneMockup(QWidget):
    """单台模拟手机：从本机视角渲染互通消息流，所有发送动作通过 ExhibitionWindow 互通到另一台手机。"""
    play_requested = Signal(str, object)        # (side, item)
    hello_clicked = Signal(str)                 # side
    talk_started = Signal(str)                  # side
    talk_finished = Signal(str, float, bool)    # (side, elapsed_s, play_first)
    cancel_requested = Signal(str, object)      # (side, item)
    confirm_clicked = Signal(str)               # side 确认对方发来的问候
    heard_clicked = Signal(str)                 # side 播完对方发来的语音
    binding_changed = Signal(str, str)          # (side, key)
    name_changed = Signal(str)                  # side

    def __init__(self, side, default_en, default_zh, parent=None):
        super().__init__(parent)
        self.side = side
        self.default_en = default_en
        self.default_zh = default_zh
        self.lang = "zh"
        self.bound_key = ""
        self.all_summaries = {}
        self.summary = {}
        self._connected_since = {}
        self.playing_item_id = None
        self.play_first = False
        self.recording_here = False
        self.rec_press_at = 0.0
        self._last_feed_sig = None

        root = QVBoxLayout(self)
        root.setContentsMargins(0, 0, 0, 0)
        root.setSpacing(8)
        root.setAlignment(Qt.AlignmentFlag.AlignHCenter)

        # 顶部角色标签（奶奶的手机 / 孩子的手机）
        self.role_badge = QLabel(I18N["zh"]["role_left" if side == "left" else "role_right"])
        self.role_badge.setObjectName("roleBadge")
        root.addWidget(self.role_badge, 0, Qt.AlignmentFlag.AlignHCenter)

        self.setFixedWidth(380)
        # ---- 手机外框（固定优雅宽度，高度随窗口自适应） ----
        bezel = QFrame()
        bezel.setObjectName("phoneBezel")
        bezel.setMinimumHeight(460)
        bezel.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)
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

        # AppBar（显示绑定对象的称呼 + CharmChip，符合真实 APP FamilyHome 逻辑）
        appbar = QFrame()
        appbar.setObjectName("phoneAppBar")
        ab_row = QHBoxLayout(appbar)
        ab_row.setContentsMargins(16, 8, 14, 10)
        self.peer_title = QLabel("")
        self.peer_title.setObjectName("elderTitle")
        ab_row.addWidget(self.peer_title)
        ab_row.addStretch()
        self.chip = QLabel(I18N["zh"]["sim"])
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

        # Toast 提示条
        self.toast = QLabel("")
        self.toast.setObjectName("toastBanner")
        self.toast.setWordWrap(True)
        self.toast.hide()
        toast_wrap = QHBoxLayout()
        toast_wrap.setContentsMargins(12, 4, 12, 6)
        toast_wrap.addWidget(self.toast)
        screen_lay.addLayout(toast_wrap)
        self.toast_timer = QTimer(self, singleShot=True, interval=3200)
        self.toast_timer.timeout.connect(self.toast.hide)

        # 底部 _Composer
        composer = QFrame()
        composer.setObjectName("composer")
        comp_lay = QVBoxLayout(composer)
        comp_lay.setContentsMargins(14, 8, 14, 10)
        comp_lay.setSpacing(8)

        top_comp = QHBoxLayout()
        top_comp.addStretch()
        self.play_first_btn = QPushButton(I18N["zh"]["play_first"])
        self.play_first_btn.setObjectName("playFirstChip")
        self.play_first_btn.setCheckable(True)
        self.play_first_btn.toggled.connect(lambda on: setattr(self, "play_first", on))
        top_comp.addWidget(self.play_first_btn)
        comp_lay.addLayout(top_comp)

        btns = QHBoxLayout()
        btns.setSpacing(10)
        self.hello_btn = QPushButton(I18N["zh"]["say_hello"])
        self.hello_btn.setObjectName("helloBtn")
        self.hello_btn.clicked.connect(lambda: self.hello_clicked.emit(self.side))
        btns.addWidget(self.hello_btn, 1)

        self.talk_btn = QPushButton(I18N["zh"]["hold_talk"])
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
        ctrl_lay = QVBoxLayout(self.controls_box)
        ctrl_lay.setContentsMargins(2, 0, 2, 0)
        ctrl_lay.setSpacing(4)

        bind_row = QHBoxLayout()
        bind_row.setSpacing(6)
        self.name_edit = QLineEdit(default_zh)
        self.name_edit.setFixedWidth(78)
        self.name_edit.setPlaceholderText("身份名")
        self.name_edit.textChanged.connect(lambda _: self.name_changed.emit(self.side))
        bind_row.addWidget(self.name_edit)

        self.device_combo = QComboBox()
        self.device_combo.currentIndexChanged.connect(self._on_bind_changed)
        bind_row.addWidget(self.device_combo, 1)
        ctrl_lay.addLayout(bind_row)

        # 离机快捷模拟挂坠回执条（确认对方问候 / 播完对方语音）
        self.sim_bar = QWidget()
        sim_row = QHBoxLayout(self.sim_bar)
        sim_row.setContentsMargins(0, 0, 0, 0)
        sim_row.setSpacing(6)
        b_ok = QPushButton("✓ 挂坠按确认")
        b_ok.setObjectName("simBtn")
        b_ok.clicked.connect(lambda: self.confirm_clicked.emit(self.side))
        sim_row.addWidget(b_ok, 1)
        b_play = QPushButton("▶ 挂坠播完语音")
        b_play.setObjectName("simBtn")
        b_play.clicked.connect(lambda: self.heard_clicked.emit(self.side))
        sim_row.addWidget(b_play, 1)
        ctrl_lay.addWidget(self.sim_bar)
        root.addWidget(self.controls_box, 0)

        self.rec_timer = QTimer(self, interval=200)
        self.rec_timer.timeout.connect(self._tick_recording)
        self.update_choices([])

    def person_name(self):
        return self.name_edit.text().strip() or (self.default_zh if self.lang == "zh" else self.default_en)

    def set_language(self, lang):
        self.lang = lang
        if self.name_edit.text() in (self.default_en, self.default_zh):
            with QSignalBlocker(self.name_edit):
                self.name_edit.setText(self.default_zh if lang == "zh" else self.default_en)
        t = I18N[lang]
        self.role_badge.setText(t["role_left" if self.side == "left" else "role_right"])
        self.hello_btn.setText(t["say_hello"])
        self.play_first_btn.setText(t["play_first"])
        if not self.recording_here:
            self.talk_btn.setText(t["hold_talk"])
        self._last_feed_sig = None

    def set_controls_visible(self, visible):
        self.controls_box.setVisible(visible)

    def show_toast(self, text):
        self.toast.setText(text)
        self.toast.show()
        self.toast_timer.start()

    def update_choices(self, summaries):
        self.all_summaries = {s["key"]: s for s in summaries}
        with QSignalBlocker(self.device_combo):
            prev = self.bound_key
            self.device_combo.clear()
            self.device_combo.addItem("不连接挂坠（纯模拟）", "")
            for item in summaries:
                label = f"{item['name']}  [{item['short_id']}] · {item['phase']}"
                self.device_combo.addItem(label, item["key"])
            idx = self.device_combo.findData(prev)
            self.device_combo.setCurrentIndex(idx if idx >= 0 else 0)
            self.bound_key = self.device_combo.currentData() or ""
        self.summary = self.all_summaries.get(self.bound_key, {})
        self.sim_bar.setVisible(not self.bound_key)

    def bind_key(self, key):
        idx = self.device_combo.findData(key)
        if idx >= 0:
            self.device_combo.setCurrentIndex(idx)

    def _on_bind_changed(self):
        self.bound_key = self.device_combo.currentData() or ""
        self.summary = self.all_summaries.get(self.bound_key, {})
        self.sim_bar.setVisible(not self.bound_key)
        self.binding_changed.emit(self.side, self.bound_key)

    def _on_talk_pressed(self):
        self.rec_press_at = time.monotonic()
        self.recording_here = True
        self.talk_btn.setProperty("recording", True)
        self.talk_btn.style().unpolish(self.talk_btn)
        self.talk_btn.style().polish(self.talk_btn)
        self._tick_recording()
        self.rec_timer.start()
        self.talk_started.emit(self.side)

    def _tick_recording(self):
        elapsed = int(time.monotonic() - self.rec_press_at)
        left = max(0, 30 - elapsed)
        self.talk_btn.setText(I18N[self.lang]["recording"].format(left=left))
        if left == 0:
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
        pf = self.play_first
        if pf and elapsed >= 0.35:
            self.play_first_btn.setChecked(False)
        self.talk_finished.emit(self.side, elapsed, pf)

    def set_playing_item(self, item_id):
        if self.playing_item_id != item_id:
            self.playing_item_id = item_id
            self._last_feed_sig = None

    def render(self, peer_name, shared_messages, scroll_bottom=False):
        self.clock_lbl.setText(datetime.now().strftime("%H:%M"))
        self.peer_title.setText(peer_name)
        t = I18N[self.lang]

        if not self.bound_key:
            self.chip.setText(t["sim"])
            self.chip.setObjectName("charmChipOn")
        else:
            ready = bool(self.summary.get("ready"))
            active = bool(self.summary.get("active"))
            if ready:
                since = self._connected_since.setdefault(self.bound_key, time.time())
                pct = _fake_battery_pct(self.bound_key, since)
                self.chip.setText(f"{t['connected']} · 🔋{pct}%")
                self.chip.setObjectName("charmChipOn")
            elif active:
                self.chip.setText(t["connecting"])
                self.chip.setObjectName("charmChipWait")
            else:
                self.chip.setText(t["offline"])
                self.chip.setObjectName("charmChipOff")
        self.chip.style().unpolish(self.chip)
        self.chip.style().polish(self.chip)

        # 按本机视角把共享消息流渲染为气泡（自己发的在右，对方发的在左）
        rendered = []
        for m in shared_messages[-40:]:
            from_peer = (m["sender"] != self.side)
            is_hello = (m["kind"] == "hello")
            ts_str = format_ago(m["created_at"], self.lang)
            if is_hello:
                title = t["hello_from"].format(peer=peer_name) if from_peer else t["hello_you"]
                if from_peer:
                    sub = ts_str
                else:
                    st = m.get("state", "waiting")
                    if st == "seen":
                        st_lbl = t["st_seen"].format(s=m.get("waited_s", 1))
                    elif st == "timeout":
                        st_lbl = t["st_timeout"]
                    else:
                        st_lbl = t["st_waiting"].format(peer=peer_name)
                    sub = f"{st_lbl} · {ts_str}"
            else:
                dur = m.get("duration_s", 1)
                title = (t["voice_from"] if from_peer else t["voice_you"]).format(peer=peer_name, s=dur)
                if from_peer:
                    sub = ts_str
                else:
                    st = m.get("state", "on_charm")
                    st_lbl = {
                        "queued": t["st_queued"],
                        "sending": t["st_sending"].format(pct=m.get("pct", 0)),
                        "on_charm": t["st_on_charm"],
                        "playing": t["st_playing"],
                        "heard": t["st_heard"],
                        "failed": t["st_failed"],
                        "deleted": t["st_deleted"],
                    }.get(st, st)
                    parts = ([t["play_first"]] if m.get("play_first") else []) + [st_lbl, ts_str]
                    sub = " · ".join(parts)

            playable = bool((m.get("wav_path") and Path(m["wav_path"]).is_file())
                            or (m.get("pcm_path") and Path(m["pcm_path"]).is_file()))
            cancellable = (not from_peer) and (not is_hello) and m.get("state") in ("queued", "sending", "on_charm")
            rendered.append(dict(
                m, from_peer=from_peer, title=title, subtitle=sub,
                playable=playable, cancellable=cancellable,
            ))

        sig = [(x["id"], x["title"], x["subtitle"], x["playable"], x["cancellable"],
                x["id"] == self.playing_item_id) for x in rendered]
        if sig == self._last_feed_sig:
            return
        was_at_bottom = (self.scroll.verticalScrollBar().value() >= self.scroll.verticalScrollBar().maximum() - 20)
        self._last_feed_sig = sig

        while self.feed_lay.count():
            child = self.feed_lay.takeAt(0)
            if child.widget():
                child.widget().deleteLater()

        if not rendered:
            self.feed_lay.addStretch(1)
            empty = QLabel(t["empty"])
            empty.setAlignment(Qt.AlignmentFlag.AlignCenter)
            empty.setWordWrap(True)
            empty.setStyleSheet("color: #7E746D; font-size: 13px; padding: 24px;")
            self.feed_lay.addWidget(empty)
            self.feed_lay.addStretch(1)
        else:
            self.feed_lay.addStretch(1)
            for item in rendered:
                bubble = BubbleWidget(
                    item,
                    playing=(item["id"] == self.playing_item_id),
                    on_play=lambda it=item: self.play_requested.emit(self.side, it),
                    on_cancel=lambda it=item: self.cancel_requested.emit(self.side, it),
                )
                self.feed_lay.addWidget(bubble)

        if scroll_bottom or was_at_bottom:
            QTimer.singleShot(20, lambda: self.scroll.verticalScrollBar().setValue(
                self.scroll.verticalScrollBar().maximum()
            ))


class ExhibitionWindow(QDialog):
    """展会展示主窗口：左（奶奶）⇄ 右（孩子）宽间距双手机实时互通演示。"""

    def __init__(self, parent, worker):
        super().__init__(parent, Qt.WindowType.Window)
        self.worker = worker
        self.setObjectName("exhibitionRoot")
        self.setWindowTitle("LuckyLink · 展会展示模式")
        self.setModal(False)
        self.setMinimumSize(980, 600)
        self.resize(1240, 740)
        self.setStyleSheet(EXHIBITION_STYLE)

        self.lang = "zh"
        self.shared_messages = []
        self._msg_seq = 10
        self._seen_hw_events = set()
        self._details_map = {}
        self._temp_wavs = []
        self._demo_recorder = None
        self._playing_target = None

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
        sub = QLabel("左：奶奶 ⇄ 右：孩子 · 模拟家人双向实时互通，各自可连接真实 Charm 或离机演示")
        sub.setStyleSheet("color: #3D3530; font-size: 13px; background: transparent;")
        bar.addWidget(sub)
        bar.addStretch()

        self.lang_btn = QPushButton("Switch to English")
        self.lang_btn.setObjectName("stageBtn")
        self.lang_btn.clicked.connect(self.toggle_language)
        bar.addWidget(self.lang_btn)

        reset_btn = QPushButton("重置演示消息")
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

        # 中间宽间距双手机舞台（全屏时左右手机舒展拉开）
        stage = QWidget()
        stage_lay = QHBoxLayout(stage)
        stage_lay.setContentsMargins(32, 16, 32, 12)
        stage_lay.setSpacing(20)
        stage_lay.addStretch(2)

        self.phone_left = PhoneMockup("left", "Grandma", "奶奶", self)
        self.phone_right = PhoneMockup("right", "Child", "孩子", self)
        self.phones = {"left": self.phone_left, "right": self.phone_right}

        stage_lay.addWidget(self.phone_left)

        # 中央家人互通桥接卡片（拉大双手机间距并直观展示互通关系）
        stage_lay.addStretch(2)
        bridge = QFrame()
        bridge.setObjectName("bridgeCard")
        bridge.setFixedWidth(156)
        b_lay = QVBoxLayout(bridge)
        b_lay.setContentsMargins(12, 16, 12, 16)
        b_lay.setSpacing(8)
        b_lay.setAlignment(Qt.AlignmentFlag.AlignCenter)
        arrows = QLabel("⇄")
        arrows.setAlignment(Qt.AlignmentFlag.AlignCenter)
        arrows.setStyleSheet(f"color: {CHARM_GREEN}; font-size: 32px; font-weight: 800;")
        b_lay.addWidget(arrows)
        self.bridge_title = QLabel(I18N["zh"]["bridge_title"])
        self.bridge_title.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.bridge_title.setStyleSheet(f"color: {INK}; font-size: 14px; font-weight: 800;")
        b_lay.addWidget(self.bridge_title)
        self.bridge_sub = QLabel(I18N["zh"]["bridge_sub"])
        self.bridge_sub.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.bridge_sub.setWordWrap(True)
        self.bridge_sub.setStyleSheet("color: #6B615A; font-size: 11px;")
        b_lay.addWidget(self.bridge_sub)
        stage_lay.addWidget(bridge, 0, Qt.AlignmentFlag.AlignVCenter)
        stage_lay.addStretch(2)

        stage_lay.addWidget(self.phone_right)
        stage_lay.addStretch(2)
        outer.addWidget(stage, 1)

        # 隐藏控制栏后的恢复按钮
        restore_row = QHBoxLayout()
        restore_row.setContentsMargins(0, 0, 16, 10)
        restore_row.addStretch()
        self.restore_btn = QPushButton("显示展台控制栏")
        self.restore_btn.setObjectName("stageBtn")
        self.restore_btn.clicked.connect(lambda: self.set_chrome_visible(True))
        self.restore_btn.hide()
        restore_row.addWidget(self.restore_btn)
        outer.addLayout(restore_row)

        for p in self.phones.values():
            p.play_requested.connect(self._toggle_play)
            p.hello_clicked.connect(self._on_hello)
            p.talk_started.connect(self._on_talk_started)
            p.talk_finished.connect(self._on_talk_finished)
            p.cancel_requested.connect(self._on_cancel)
            p.confirm_clicked.connect(self._on_sim_confirm)
            p.heard_clicked.connect(self._on_sim_heard)
            p.binding_changed.connect(self._on_binding_changed)
            p.name_changed.connect(lambda _: self.render_both())

        self.audio_out = QAudioOutput(self)
        self.audio_out.setVolume(1.0)
        self.player = QMediaPlayer(self)
        self.player.setAudioOutput(self.audio_out)
        self.player.playbackStateChanged.connect(self._on_playback_state)
        self.player.errorOccurred.connect(self._on_playback_error)

        self.clock_timer = QTimer(self, interval=15000)
        self.clock_timer.timeout.connect(lambda: self.render_both(force=True))
        self.clock_timer.start()

        self.reset_demo()

    def _peer(self, side):
        return self.phones["right" if side == "left" else "left"]

    def _next_id(self):
        self._msg_seq += 1
        return f"ex_{self._msg_seq}"

    def showEvent(self, event):
        super().showEvent(event)
        screen = self.screen()
        if screen is not None and not self.isFullScreen():
            avail = screen.availableGeometry()
            w = min(max(self.width(), 1060), int(avail.width() * 0.94))
            h = min(max(self.height(), 660), int(avail.height() * 0.90))
            self.resize(w, h)
            self.move(avail.x() + (avail.width() - w) // 2, avail.y() + (avail.height() - h) // 2)
        self.worker.call("exhibition", True)

    def closeEvent(self, event):
        self.player.stop()
        if self._demo_recorder is not None:
            self._demo_recorder.close()
            self._demo_recorder = None
        self.worker.call("exhibition", False)
        for p in self._temp_wavs:
            p.unlink(missing_ok=True)
        self._temp_wavs.clear()
        super().closeEvent(event)

    def _write_temp_wav(self, pcm: bytes) -> str:
        tmp = tempfile.NamedTemporaryFile(suffix=".wav", delete=False)
        with tmp:
            tmp.write(wav_header(len(pcm)) + pcm)
        path = Path(tmp.name)
        self._temp_wavs.append(path)
        return str(path)

    def toggle_language(self):
        self.lang = "en" if self.lang == "zh" else "zh"
        self.lang_btn.setText("切换中文" if self.lang == "en" else "Switch to English")
        t = I18N[self.lang]
        self.bridge_title.setText(t["bridge_title"])
        self.bridge_sub.setText(t["bridge_sub"])
        for p in self.phones.values():
            p.set_language(self.lang)
        self.render_both(force=True)

    def reset_demo(self):
        now = time.time()
        self._msg_seq = 10
        sample_wav = self._write_temp_wav(_make_chime_pcm(1.0))
        self.shared_messages = [
            dict(id="demo_1", sender="left", kind="hello", created_at=now - 180,
                 duration_s=0, state="seen", waited_s=5),
            dict(id="demo_2", sender="right", kind="voice", created_at=now - 90,
                 duration_s=1, state="heard", play_first=False, wav_path=sample_wav),
        ]
        self.render_both(force=True, scroll_bottom=True)

    def toggle_fullscreen(self):
        if self.isFullScreen():
            self.showNormal()
            self.fs_btn.setText("全屏展示")
        else:
            self.showFullScreen()
            self.fs_btn.setText("退出全屏")

    def set_chrome_visible(self, visible):
        self.stage_bar.setVisible(visible)
        for p in self.phones.values():
            p.set_controls_visible(visible)
        self.restore_btn.setVisible(not visible)

    def render_both(self, force=False, scroll_bottom=False):
        if force:
            self.phone_left._last_feed_sig = None
            self.phone_right._last_feed_sig = None
        self.phone_left.render(self.phone_right.person_name(), self.shared_messages, scroll_bottom=scroll_bottom)
        self.phone_right.render(self.phone_left.person_name(), self.shared_messages, scroll_bottom=scroll_bottom)

    # ---------------- 双向发送与互通 ----------------

    def _on_hello(self, side):
        sender_phone = self.phones[side]
        peer_phone = self._peer(side)
        msg = dict(
            id=self._next_id(), sender=side, kind="hello",
            created_at=time.time(), duration_s=0, state="waiting",
            target_key=peer_phone.bound_key,
        )
        self.shared_messages.append(msg)
        # 若对方手机绑定了真实 Charm，直接向对方真实挂坠发 APP_HELLO（黄灯呼吸）
        if peer_phone.bound_key:
            self.worker.call("hello", peer_phone.bound_key)
        sender_phone.show_toast(I18N[self.lang]["hello_sent"].format(peer=peer_phone.person_name()))
        self.render_both(scroll_bottom=True)

    def _on_talk_started(self, side):
        peer_phone = self._peer(side)
        if peer_phone.bound_key:
            self.worker.call("record", peer_phone.bound_key)
            return
        if self._demo_recorder is not None:
            self._demo_recorder.close()
            self._demo_recorder = None
        try:
            self._demo_recorder = Recorder()
        except Exception:
            self._demo_recorder = None

    def _on_talk_finished(self, side, elapsed, play_first):
        sender_phone = self.phones[side]
        peer_phone = self._peer(side)
        if peer_phone.bound_key:
            self.worker.call("record")
            if elapsed < 0.35:
                sender_phone.show_toast(I18N[self.lang]["too_short"])
                return
            self.shared_messages.append(dict(
                id=self._next_id(), sender=side, kind="voice",
                created_at=time.time(), duration_s=max(1, min(30, round(elapsed))),
                state="sending", pct=0, play_first=play_first,
                target_key=peer_phone.bound_key,
            ))
            self.render_both(scroll_bottom=True)
            return

        rec, self._demo_recorder = self._demo_recorder, None
        if elapsed < 0.35:
            if rec is not None:
                rec.close()
            sender_phone.show_toast(I18N[self.lang]["hold_hint"])
            return
        pcm = None
        if rec is not None:
            try:
                pcm = rec.finish()
            except Exception:
                pcm = None
        if not pcm:
            pcm = _make_chime_pcm(min(3.0, max(0.8, elapsed)))
        wav_path = self._write_temp_wav(pcm)
        dur = max(1, min(30, round(len(pcm) / (RATE * 2))))
        self.shared_messages.append(dict(
            id=self._next_id(), sender=side, kind="voice",
            created_at=time.time(), duration_s=dur,
            state="on_charm", play_first=play_first, wav_path=wav_path,
        ))
        self.render_both(scroll_bottom=True)

    def _on_cancel(self, side, item):
        peer_phone = self._peer(side)
        if peer_phone.bound_key and item.get("msg_id") is not None:
            self.worker.call("delete", peer_phone.bound_key, item["msg_id"])
        self.shared_messages = [m for m in self.shared_messages if m["id"] != item["id"]]
        self.render_both(force=True)

    def _on_sim_confirm(self, side):
        # 本侧挂坠确认“对方发来的问候”
        for m in reversed(self.shared_messages):
            if m["sender"] != side and m["kind"] == "hello" and m.get("state") == "waiting":
                m["state"] = "seen"
                m["waited_s"] = max(1, int(time.time() - m["created_at"]))
                self.render_both(force=True)
                return
        self.phones[side].show_toast("暂无待确认的问候" if self.lang == "zh" else "No pending hello.")

    def _on_sim_heard(self, side):
        # 本侧挂坠播完“对方发来的语音”
        for m in self.shared_messages:
            if m["sender"] != side and m["kind"] == "voice" and m.get("state") in ("on_charm", "queued", "sending"):
                m["state"] = "heard"
                self.render_both(force=True)
                return
        self.phones[side].show_toast("暂无未听语音" if self.lang == "zh" else "No unread voice message.")

    # ---------------- 真实 Charm 数据同步与跨设备转发 ----------------

    def _on_binding_changed(self, side, key):
        # 首次绑定时把该挂坠已有历史标记为已见，避免把旧历史重复转发给另一台挂坠
        if key and key in self._details_map:
            self._seed_seen(side, key, self._details_map[key])
        self.render_both(force=True)

    def _seed_seen(self, side, key, detail):
        for r in detail.get("hello", []):
            self._seen_hw_events.add((side, key, "hello", r["event_id"]))
        for r in detail.get("clip", []):
            if r.get("state") == COMPLETE:
                self._seen_hw_events.add((side, key, "clip", r["clip_id"]))

    def update_devices(self, summaries):
        for p in self.phones.values():
            p.update_choices(summaries)
        self.render_both()

    def update_all_details(self, details_map):
        self._details_map = dict(details_map or {})
        changed = False
        for side, phone in self.phones.items():
            key = phone.bound_key
            if not key or key not in self._details_map:
                continue
            detail = self._details_map[key]
            peer = self._peer(side)

            # 1) 本侧挂坠发出的 HELLO -> 同步到互通流，若对方也有真 Charm 则转发过去
            for r in detail.get("hello", []):
                ev_sig = (side, key, "hello", r["event_id"])
                if ev_sig not in self._seen_hw_events:
                    self._seen_hw_events.add(ev_sig)
                    self.shared_messages.append(dict(
                        id=f"hw_h_{key}_{r['event_id']}", sender=side, kind="hello",
                        created_at=r.get("received_at") or time.time(),
                        duration_s=0, state="waiting" if peer.bound_key else "seen", waited_s=1,
                        target_key=peer.bound_key,
                    ))
                    if peer.bound_key:
                        self.worker.call("hello", peer.bound_key)
                    changed = True

            # 2) 本侧挂坠录完上传的 clip -> 同步到互通流（两边可播），若对方也有真 Charm 则转发 PCM
            for r in detail.get("clip", []):
                if r.get("state") != COMPLETE:
                    continue
                ev_sig = (side, key, "clip", r["clip_id"])
                if ev_sig not in self._seen_hw_events:
                    self._seen_hw_events.add(ev_sig)
                    wav = r.get("wav_path") or ""
                    dur = max(1, round((r.get("total_bytes") or 0) / 32000))
                    self.shared_messages.append(dict(
                        id=f"hw_c_{key}_{r['clip_id']}", sender=side, kind="voice",
                        created_at=time.time(), duration_s=dur,
                        state="sending" if peer.bound_key else "on_charm",
                        wav_path=wav, target_key=peer.bound_key,
                    ))
                    if peer.bound_key and wav and Path(wav).is_file():
                        data = Path(wav).read_bytes()
                        if len(data) > 44:
                            self.worker.call("send_pcm", peer.bound_key, data[44:])
                    changed = True

            # 3) 本侧挂坠确认了“对方发来的问候” -> 回写互通流状态
            app_hellos = detail.get("app_hello", [])
            if app_hellos:
                latest_ah = app_hellos[0]
                if latest_ah.get("state") in ("已确认", "超时"):
                    for m in reversed(self.shared_messages):
                        if m["sender"] != side and m["kind"] == "hello" and m.get("state") == "waiting":
                            m["state"] = "seen" if latest_ah["state"] == "已确认" else "timeout"
                            m["waited_s"] = latest_ah.get("waited_s") or 1
                            changed = True
                            break

            # 4) 本侧挂坠收到/播完“对方发来的留言” -> 回写互通流进度与状态
            msgs = detail.get("message", [])
            if msgs:
                latest_m = msgs[0]
                st_map = {
                    QUEUED: "queued", SENDING: "sending", SENT: "on_charm",
                    PLAYING: "playing", PLAYED: "heard", FAILED: "failed", DELETED: "deleted",
                }
                mapped = st_map.get(latest_m.get("state"))
                if mapped:
                    pct = 100 * (latest_m.get("acked_offset") or 0) // max(1, latest_m.get("total_bytes") or 1)
                    for m in reversed(self.shared_messages):
                        if m["sender"] != side and m["kind"] == "voice" and m.get("target_key") == key:
                            if m.get("state") != mapped or m.get("pct") != pct or not m.get("pcm_path"):
                                m["state"] = mapped
                                m["pct"] = pct
                                m["msg_id"] = latest_m["msg_id"]
                                if latest_m.get("pcm_path"):
                                    m["pcm_path"] = latest_m["pcm_path"]
                                changed = True
                            break

        if changed:
            self.render_both(force=True, scroll_bottom=True)
        else:
            self.render_both()

    # ---------------- 音频播放 ----------------

    def _toggle_play(self, side, item):
        target = (side, item["id"])
        if self._playing_target == target and self.player.playbackState() == QMediaPlayer.PlaybackState.PlayingState:
            self.player.stop()
            return
        wav_path = item.get("wav_path")
        if not wav_path and item.get("pcm_path"):
            pcm_file = Path(item["pcm_path"])
            if pcm_file.is_file():
                wav_path = self._write_temp_wav(pcm_file.read_bytes())
        if not wav_path or not Path(wav_path).is_file():
            return
        self._playing_target = target
        for s, p in self.phones.items():
            p.set_playing_item(item["id"] if s == side else None)
        self.render_both(force=True)
        self.player.stop()
        self.player.setSource(QUrl.fromLocalFile(str(wav_path)))
        self.player.play()

    def _on_playback_error(self, _err, text):
        if self._playing_target:
            side = self._playing_target[0]
            self.phones[side].show_toast(f"播放失败：{text}")
        self._playing_target = None
        for p in self.phones.values():
            p.set_playing_item(None)
        self.render_both(force=True)

    def _on_playback_state(self, state):
        if state != QMediaPlayer.PlaybackState.PlayingState:
            self._playing_target = None
            for p in self.phones.values():
                p.set_playing_item(None)
            self.render_both(force=True)
