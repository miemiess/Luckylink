"""英文版“挂坠与 APP 交互示意图”（PNG），给非开发组员看。

用法：python tools/make_overview_image_en.py Docs/LuckyLink_Overview_EN.png
依赖：reportlab、pymupdf（先画成单页 PDF，再渲染为 PNG）。
"""
import sys
import tempfile
from pathlib import Path

import pymupdf
from reportlab.lib import colors
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.pdfgen import canvas

OUT = Path(sys.argv[1])
pdfmetrics.registerFont(TTFont("YH", r"C:\Windows\Fonts\msyh.ttc", subfontIndex=0))
pdfmetrics.registerFont(TTFont("YHB", r"C:\Windows\Fonts\msyhbd.ttc", subfontIndex=0))

W, H = 1600, 1000
INK = colors.HexColor("#1f2933")
MUTED = colors.HexColor("#5f6b7a")
ACCENT = colors.HexColor("#1d4e89")
UP = colors.HexColor("#2e7d32")       # 挂坠 → 手机
DOWN = colors.HexColor("#c45a00")     # 手机 → 挂坠
PANEL = colors.HexColor("#f4f6f9")
LINE = colors.HexColor("#c9d2dc")

pdf_path = Path(tempfile.gettempdir()) / "luckylink_overview.pdf"
c = canvas.Canvas(str(pdf_path), pagesize=(W, H))


def y(v):
    """用“从上往下”的坐标写代码"""
    return H - v


def text(x, top, s, size=16, font="YH", color=INK, anchor="left"):
    c.setFont(font, size)
    c.setFillColor(color)
    base = y(top + size * 0.85)
    if anchor == "center":
        c.drawCentredString(x, base, s)
    elif anchor == "right":
        c.drawRightString(x, base, s)
    else:
        c.drawString(x, base, s)


def panel(x, top, w, h, title):
    c.setFillColor(PANEL)
    c.setStrokeColor(LINE)
    c.setLineWidth(1.2)
    c.roundRect(x, y(top + h), w, h, 14, stroke=1, fill=1)
    text(x + 20, top + 14, title, 21, "YHB", ACCENT)


def box(x, top, w, h, fill, stroke=None, radius=10):
    c.setFillColor(fill)
    c.setStrokeColor(stroke or fill)
    c.setLineWidth(1.5)
    c.roundRect(x, y(top + h), w, h, radius, stroke=1, fill=1)


def arrow(x1, top1, x2, top2, color, width=3):
    import math
    c.setStrokeColor(color)
    c.setFillColor(color)
    c.setLineWidth(width)
    ya, yb = y(top1), y(top2)
    c.line(x1, ya, x2, yb)
    ang = math.atan2(yb - ya, x2 - x1)
    size = 12
    p = c.beginPath()
    p.moveTo(x2, yb)
    p.lineTo(x2 - size * math.cos(ang - 0.4), yb - size * math.sin(ang - 0.4))
    p.lineTo(x2 - size * math.cos(ang + 0.4), yb - size * math.sin(ang + 0.4))
    p.close()
    c.drawPath(p, fill=1, stroke=0)


def dot(cx, ctop, r, fill, ring=colors.HexColor("#9aa5b1")):
    c.setFillColor(colors.HexColor(fill))
    c.setStrokeColor(ring)
    c.setLineWidth(1.5)
    c.circle(cx, y(ctop), r, stroke=1, fill=1)


# ---------------- 标题 ----------------
c.setFillColor(colors.white)
c.rect(0, 0, W, H, stroke=0, fill=1)
text(40, 26, "How the LuckyLink charm works with the phone app", 32, "YHB", INK)
text(40, 76, "One owner phone per charm. An unpaired charm sleeps: press any button, then pair within 2 min. Hold both buttons 8 s to factory reset. Offline items are sent on reconnect.",
     15, "YH", MUTED)

# ---------------- 左：两个按键 ----------------
panel(30, 120, 470, 330, "The two buttons on the charm")
box(55, 170, 420, 120, colors.white, LINE)
text(75, 182, "Button 1", 20, "YHB")
text(75, 214, "Press: say hello to the family", 16)
text(75, 244, "Press while it breathes yellow: confirm a family hello", 14, color=DOWN)
text(75, 268, "(this press does not send a hello)", 13, color=MUTED)
box(55, 305, 420, 130, colors.white, LINE)
text(75, 317, "Button 2", 20, "YHB")
text(75, 349, "Short press (< 0.6 s): play a message; again = stop", 15)
text(75, 379, "Hold (> 0.6 s): record while the small red light is on;", 15)
text(75, 405, "release to stop; sent to the phone (max 30 s)", 15)

# ---------------- 中：挂坠 ⇄ 手机 ----------------
panel(520, 120, 560, 330, "What travels between charm and app")
box(545, 175, 110, 240, colors.HexColor("#fff7e6"), colors.HexColor("#e0b25a"), 22)
text(600, 270, "Charm", 22, "YHB", anchor="center")
box(945, 175, 110, 240, colors.HexColor("#e8f0fb"), colors.HexColor("#7aa2d6"), 22)
text(1000, 270, "Phone", 22, "YHB", anchor="center")
text(1000, 300, "APP", 18, "YH", anchor="center")
up_items = [("Hello (button 1)", 190), ("Voice recording (hold button 2)", 225), ("Family hello confirmed / not in 12 h", 260)]
for label, top in up_items:
    arrow(660, top + 18, 940, top + 18, UP)
    text(800, top - 4, label, 15, color=UP, anchor="center")
down_items = [("Family hello → yellow breathing", 305), ("Voice message → added to playlist", 340), ("Reorder playlist / delete message", 375)]
for label, top in down_items:
    arrow(940, top + 18, 660, top + 18, DOWN)
    text(800, top - 4, label, 15, color=DOWN, anchor="center")
text(800, 418, "Green: charm → phone      Orange: phone → charm", 13, color=MUTED, anchor="center")

# ---------------- 右：灯光含义 ----------------
panel(1100, 120, 470, 860, "What the light means")
lights = [
    ("#ff2020", "Red, blinks 3 times", "Error, or the action was refused"),
    ("#ffffff", "Small red light on (main off)", "Recording"),
    ("#e8e8e8", "Solid white", "Playing a message"),
    ("#22c55e", "Green flash", "Hello / recording reached the phone"),
    (None, "No light, a \"ding\" sound", "Short press, but nothing to play"),
    ("#ffc800", "Yellow, breathing (slow fade)", "Family hello: press button 1 to confirm"),
    ("#ffc800", "Yellow, blinking (on / off)", "Unheard messages: short-press to play"),
    ("#ff2020", "Red, breathing", "Battery low, please charge"),
    ("#2563eb", "Blue, blinking", "Pairing: 2 min after waking an unpaired charm"),
    ("#2563eb", "Solid blue", "Not connected to the phone"),
    ("#2b2b2b", "Off", "Connected and idle"),
]
top = 166
for i, (color, name, meaning) in enumerate(lights):
    text(1125, top + 14, str(i + 1), 15, "YHB", MUTED)
    if color is None:
        c.setStrokeColor(colors.HexColor("#9aa5b1"))
        c.setDash(3, 3)
        c.setFillColor(colors.white)
        c.circle(1170, y(top + 25), 15, stroke=1, fill=1)
        c.setDash()
        text(1170, top + 18, "ding", 10, "YHB", MUTED, anchor="center")
    elif i == 1:
        dot(1170, top + 25, 15, "#2b2b2b")
        dot(1192, top + 34, 6, "#ff2020", colors.HexColor("#ff2020"))
    else:
        dot(1170, top + 25, 15, color)
        if "breathing" in name:     # 用外圈光晕表示“呼吸”
            c.setStrokeColor(colors.HexColor(color))
            c.setLineWidth(1)
            c.setDash(2, 3)
            c.circle(1170, y(top + 25), 21, stroke=1, fill=0)
            c.setDash()
        if "blink" in name:       # 用短线表示“闪烁”
            c.setStrokeColor(colors.HexColor(color))
            c.setLineWidth(2)
            for dx, dy in ((-24, -10), (24, -10), (-24, 10), (24, 10)):
                c.line(1170 + dx * 0.8, y(top + 25 + dy * 0.8), 1170 + dx, y(top + 25 + dy))
    text(1205, top + 6, name, 17, "YHB")
    text(1205, top + 32, meaning, 15, color=MUTED)
    top += 70
text(1125, top - 2, "If several apply, the top one shows. Recording: main light off.", 12, color=MUTED)

# ---------------- 左下：播放列表 ----------------
panel(30, 470, 1050, 250, "Message playlist (kept on the charm; the app shows this same list)")
items = [("Msg A", "#fff3c4"), ("Msg B", "#ffffff"), ("Msg C", "#ffffff")]
for i, (label, fill) in enumerate(items):
    bx = 60 + i * 150
    box(bx, 525, 130, 70, colors.HexColor(fill), LINE)
    text(bx + 65, 535, f"No. {i + 1}", 14, color=MUTED, anchor="center")
    text(bx + 65, 558, label, 19, "YHB", anchor="center")
arrow(515, 560, 470, 560, DOWN, 2)
text(525, 548, "New ones join the end", 14, color=DOWN)
text(60, 612, "▲ A short press plays No. 1", 15, "YHB")
rules = [
    "• Played to the end → removed, the next one moves up (no repeat, no replay)",
    "• Short press while playing → stop; it stays and replays from the start",
    "• Empty list → just a \"ding\"      • Up to 8 messages, about 45 s in total",
]
for i, r in enumerate(rules):
    text(60, 640 + i * 26, r, 15)
box(690, 520, 365, 175, colors.white, LINE)
text(710, 532, "The phone app can:", 17, "YHB", DOWN)
for i, r in enumerate(["• Send new messages (added last)", "• See the list on the charm", "• Change the playing order", "• Delete messages not yet heard"]):
    text(710, 566 + i * 30, r, 16)

# ---------------- 左下：家人问候 ----------------
panel(30, 740, 1050, 240, "Family hello: how the yellow light runs and ends")
seg_top, seg_h = 805, 40
x = 60
segments = [("Breathing 5 min", 190, "#ffe08a"), ("Pause 10 min (light off)", 260, "#e5e7eb"),
            ("Breathing 5 min", 170, "#ffe08a"), ("Pause 10 min", 150, "#e5e7eb"), ("...", 50, "#ffffff")]
for label, w, fill in segments:
    box(x, seg_top, w, seg_h, colors.HexColor(fill), LINE, 6)
    text(x + w / 2, seg_top + 10, label, 15, anchor="center")
    x += w + 4
text(x + 8, seg_top + 10, "up to 12 h", 15, "YHB", DOWN)
text(60, 865, "Confirm: press button 1 while it breathes → light off, the app gets \"confirmed\"", 16, "YHB", UP)
text(60, 897, "Timeout: no confirmation within 12 h → cancelled, the app gets \"timed out\"", 16, "YHB", DOWN)
text(60, 931, "During a pause the light is off, so button 1 just sends a normal hello. The timer survives a restart.", 14, color=MUTED)

c.showPage()
c.save()

doc = pymupdf.open(str(pdf_path))
doc[0].get_pixmap(dpi=108).save(str(OUT))
print("saved", OUT)
