"""生成给非开发组员看的“挂坠与 APP 交互示意图”（PNG）。

用法：python tools/make_overview_image.py Docs/LuckyLink交互示意图.png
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
text(40, 26, "LuckyLink 挂坠和手机 APP 怎么配合", 34, "YHB", INK)
text(40, 76, "挂坠只连一部手机（主人）。未绑定时睡眠，按任一键唤醒后 2 分钟内可配对；两键同时按住 8 秒恢复出厂。离线时的问候、录音会在连上后补发。",
     16, "YH", MUTED)

# ---------------- 左：两个按键 ----------------
panel(30, 120, 470, 330, "挂坠上的两个按键")
box(55, 170, 420, 120, colors.white, LINE)
text(75, 182, "按键 1", 20, "YHB")
text(75, 214, "平时按一下：向家人“打个招呼”", 16)
text(75, 244, "黄灯呼吸时按一下：确认“收到家人的问候”", 16, color=DOWN)
text(75, 268, "（这一次不会再发打招呼）", 13, color=MUTED)
box(55, 305, 420, 130, colors.white, LINE)
text(75, 317, "按键 2", 20, "YHB")
text(75, 349, "短按（不到 0.6 秒）：播放留言；播放中再短按 = 停止", 16)
text(75, 379, "按住（超过 0.6 秒）：录音，红色小灯亮，", 16)
text(75, 405, "松开结束，录音自动传给手机（最长 30 秒）", 16)

# ---------------- 中：挂坠 ⇄ 手机 ----------------
panel(520, 120, 560, 330, "挂坠和手机 APP 之间传什么")
box(545, 175, 110, 240, colors.HexColor("#fff7e6"), colors.HexColor("#e0b25a"), 22)
text(600, 270, "挂坠", 22, "YHB", anchor="center")
box(945, 175, 110, 240, colors.HexColor("#e8f0fb"), colors.HexColor("#7aa2d6"), 22)
text(1000, 270, "手机", 22, "YHB", anchor="center")
text(1000, 300, "APP", 18, "YH", anchor="center")
up_items = [("打个招呼（按键 1）", 190), ("录音（按住按键 2）", 225), ("问候已确认 / 12 小时没确认", 260)]
for label, top in up_items:
    arrow(660, top + 18, 940, top + 18, UP)
    text(800, top - 4, label, 15, color=UP, anchor="center")
down_items = [("家人问候 → 黄灯呼吸", 305), ("语音留言 → 排进播放列表", 340), ("调整列表顺序 / 删除留言", 375)]
for label, top in down_items:
    arrow(940, top + 18, 660, top + 18, DOWN)
    text(800, top - 4, label, 15, color=DOWN, anchor="center")
text(800, 418, "绿色箭头：挂坠 → 手机　　橙色箭头：手机 → 挂坠", 13, color=MUTED, anchor="center")

# ---------------- 右：灯光含义 ----------------
panel(1100, 120, 470, 860, "灯光含义（从上到下优先）")
lights = [
    ("#ff2020", "红灯闪 3 下", "出错，或这次操作被拒绝"),
    ("#ffffff", "红色小灯亮（大灯灭）", "正在录音"),
    ("#e8e8e8", "白色常亮", "正在播放留言"),
    ("#22c55e", "绿灯亮一下", "问候 / 录音已送到手机"),
    (None, "不亮灯，“叮”一声", "短按了，但没有留言可播"),
    ("#ffc800", "黄色呼吸（忽明忽暗）", "家人发来问候，按按键 1 确认"),
    ("#ffc800", "黄色闪烁（一亮一灭）", "有留言还没听，短按播放"),
    ("#ff2020", "红色呼吸", "电量低，请充电"),
    ("#2563eb", "蓝色闪烁", "等待配对（未绑定时按任一键唤醒，2 分钟）"),
    ("#2563eb", "蓝色常亮", "没有连上手机"),
    ("#2b2b2b", "不亮", "已连上手机，空闲"),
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
        text(1170, top + 15, "叮", 14, "YHB", MUTED, anchor="center")
    elif i == 1:
        dot(1170, top + 25, 15, "#2b2b2b")
        dot(1192, top + 34, 6, "#ff2020", colors.HexColor("#ff2020"))
    else:
        dot(1170, top + 25, 15, color)
        if "呼吸" in name:     # 用外圈光晕表示“呼吸”
            c.setStrokeColor(colors.HexColor(color))
            c.setLineWidth(1)
            c.setDash(2, 3)
            c.circle(1170, y(top + 25), 21, stroke=1, fill=0)
            c.setDash()
        if "闪" in name:       # 用短线表示“闪烁”
            c.setStrokeColor(colors.HexColor(color))
            c.setLineWidth(2)
            for dx, dy in ((-24, -10), (24, -10), (-24, 10), (24, 10)):
                c.line(1170 + dx * 0.8, y(top + 25 + dy * 0.8), 1170 + dx, y(top + 25 + dy))
    text(1205, top + 6, name, 17, "YHB")
    text(1205, top + 32, meaning, 15, color=MUTED)
    top += 70
text(1125, top - 2, "录音时大灯熄灭，由红色小灯表示。", 13, color=MUTED)

# ---------------- 左下：播放列表 ----------------
panel(30, 470, 1050, 250, "留言播放列表（存在挂坠上，手机看到的就是它）")
items = [("留言 A", "#fff3c4"), ("留言 B", "#ffffff"), ("留言 C", "#ffffff")]
for i, (label, fill) in enumerate(items):
    bx = 60 + i * 150
    box(bx, 525, 130, 70, colors.HexColor(fill), LINE)
    text(bx + 65, 535, f"第 {i + 1} 条", 14, color=MUTED, anchor="center")
    text(bx + 65, 558, label, 19, "YHB", anchor="center")
arrow(515, 560, 470, 560, DOWN, 2)
text(525, 548, "新留言排到最后", 15, color=DOWN)
text(60, 612, "▲ 短按播放第 1 条", 15, "YHB")
rules = [
    "• 完整播完 → 这条自动删除，下一条顶上来；不循环，听过的不能重听",
    "• 播放中短按 → 停止，这条保留，下次从头播（防止误碰删掉）",
    "• 列表空了再短按 → 只“叮”一声　　• 最多 8 条，约 45 秒",
]
for i, r in enumerate(rules):
    text(60, 640 + i * 26, r, 15)
box(690, 520, 365, 175, colors.white, LINE)
text(710, 532, "手机 APP 可以：", 17, "YHB", DOWN)
for i, r in enumerate(["• 发新留言（排到最后）", "• 查看挂坠上的列表", "• 调整播放顺序", "• 删除还没播的留言"]):
    text(710, 566 + i * 30, r, 16)

# ---------------- 左下：家人问候 ----------------
panel(30, 740, 1050, 240, "家人问候：黄灯怎么亮、怎么取消")
seg_top, seg_h = 805, 40
x = 60
segments = [("黄灯呼吸 5 分钟", 190, "#ffe08a"), ("暂停 10 分钟（灯灭）", 260, "#e5e7eb"),
            ("呼吸 5 分钟", 140, "#ffe08a"), ("暂停 10 分钟", 170, "#e5e7eb"), ("……", 60, "#ffffff")]
for label, w, fill in segments:
    box(x, seg_top, w, seg_h, colors.HexColor(fill), LINE, 6)
    text(x + w / 2, seg_top + 10, label, 15, anchor="center")
    x += w + 4
text(x + 8, seg_top + 10, "累计 12 小时", 15, "YHB", DOWN)
text(60, 865, "确认：黄灯呼吸时按按键 1 → 灯灭，手机收到“已确认”", 17, "YHB", UP)
text(60, 897, "超时：12 小时都没确认 → 自动取消，手机收到“超时”", 17, "YHB", DOWN)
text(60, 931, "暂停期间灯是灭的，这时按按键 1 只是普通的打招呼。挂坠重启后会接着计时。", 15, color=MUTED)

c.showPage()
c.save()

doc = pymupdf.open(str(pdf_path))
doc[0].get_pixmap(dpi=108).save(str(OUT))
print("saved", OUT)
