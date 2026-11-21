"""生成 LuckyLink 开发板功能测试手册（PDF）。"""
import sys
from reportlab.lib import colors
from reportlab.lib.enums import TA_CENTER
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.units import mm
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.graphics.shapes import Drawing, Rect, String, Circle, Line
from reportlab.platypus import (BaseDocTemplate, Frame, PageTemplate, Paragraph, Spacer, Table,
                                TableStyle, PageBreak, KeepTogether, CondPageBreak)

OUT = sys.argv[1]

pdfmetrics.registerFont(TTFont("YaHei", r"C:\Windows\Fonts\msyh.ttc", subfontIndex=0))
pdfmetrics.registerFont(TTFont("YaHeiB", r"C:\Windows\Fonts\msyhbd.ttc", subfontIndex=0))
pdfmetrics.registerFont(TTFont("Mono", r"C:\Windows\Fonts\consola.ttf"))
pdfmetrics.registerFontFamily("YaHei", normal="YaHei", bold="YaHeiB", italic="YaHei",
                              boldItalic="YaHeiB")

INK = colors.HexColor("#1f2933")
MUTED = colors.HexColor("#5f6b7a")
ACCENT = colors.HexColor("#1d4e89")
LINE = colors.HexColor("#c9d2dc")
HEAD_BG = colors.HexColor("#e8eef5")
SOFT = colors.HexColor("#f5f7fa")

base = dict(fontName="YaHei", textColor=INK, wordWrap="CJK")
S = {
    "title": ParagraphStyle("title", fontSize=26, leading=34, alignment=TA_CENTER, **{**base, "fontName": "YaHeiB"}),
    "subtitle": ParagraphStyle("subtitle", fontSize=13, leading=20, alignment=TA_CENTER, textColor=MUTED, fontName="YaHei", wordWrap="CJK"),
    "h1": ParagraphStyle("h1", fontSize=17, leading=24, spaceBefore=6, spaceAfter=8, textColor=ACCENT, fontName="YaHeiB", wordWrap="CJK"),
    "h2": ParagraphStyle("h2", fontSize=12.5, leading=18, spaceBefore=10, spaceAfter=5, textColor=INK, fontName="YaHeiB", wordWrap="CJK"),
    "body": ParagraphStyle("body", fontSize=9.5, leading=15, spaceAfter=5, **base),
    "small": ParagraphStyle("small", fontSize=8.5, leading=12.5, **base),
    "cell": ParagraphStyle("cell", fontSize=8.5, leading=12.5, **base),
    "cellb": ParagraphStyle("cellb", fontSize=8.5, leading=12.5, **{**base, "fontName": "YaHeiB"}),
    "note": ParagraphStyle("note", fontSize=8.5, leading=13, textColor=MUTED, fontName="YaHei", wordWrap="CJK", spaceAfter=4),
    "code": ParagraphStyle("code", fontSize=8.5, leading=12, fontName="Mono", textColor=INK, backColor=SOFT,
                           borderPadding=(4, 6, 4, 6), spaceBefore=3, spaceAfter=7, leftIndent=6, rightIndent=6),
}
W = A4[0] - 40 * mm     # 正文宽度


def P(text, style="body"):
    return Paragraph(text, S[style])


def C(text):
    """行内代码"""
    # Consolas 没有中文字形：中文部分切回雅黑
    out, mono = [], None
    for ch in text.replace("  ", "\x00"):
        want = ord(ch) < 0x2E80
        if want != mono:
            if mono is not None:
                out.append("</font>")
            out.append('<font name="Mono">' if want else '<font name="YaHei">')
            mono = want
        out.append("&nbsp;&nbsp;" if ch == "\x00" else ch)
    if mono is not None:
        out.append("</font>")
    return "".join(out)


def table(rows, widths, header=True, style="cell"):
    data = [[P(c, "cellb" if (header and i == 0) else style) if isinstance(c, str) else c
             for c in row] for i, row in enumerate(rows)]
    t = Table(data, colWidths=widths, repeatRows=1 if header else 0)
    cmds = [
        ("GRID", (0, 0), (-1, -1), 0.5, LINE),
        ("VALIGN", (0, 0), (-1, -1), "TOP"),
        ("LEFTPADDING", (0, 0), (-1, -1), 5), ("RIGHTPADDING", (0, 0), (-1, -1), 5),
        ("TOPPADDING", (0, 0), (-1, -1), 3), ("BOTTOMPADDING", (0, 0), (-1, -1), 4),
    ]
    if header:
        cmds.append(("BACKGROUND", (0, 0), (-1, 0), HEAD_BG))
    t.setStyle(TableStyle(cmds))
    return t


def code(*lines):
    return Paragraph("<br/>".join(l.replace(" ", "&nbsp;") for l in lines), S["code"])


# ---------------- LCD 示意图 ----------------

LCD_COLORS = {"cyan": "#00ffff", "white": "#ffffff", "gray": "#aaaaaa", "yellow": "#ffff00",
              "red": "#ff3030"}


def lcd_mock(scale, status, logs, dot, markers=True):
    """按固件的布局画一块 320x240 的屏幕：状态行 16 号字、日志 12 号字。"""
    width, height = 320 * scale, 240 * scale
    side = 26 if markers else 0
    d = Drawing(width + side, height)
    d.add(Rect(side, 0, width, height, fillColor=colors.black, strokeColor=colors.HexColor("#333333"), strokeWidth=1.5))

    def text_at(x, y_top, txt, size, color):
        # y_top：字的顶边（屏幕坐标，向下为正）
        # 屏幕字库每个字符宽 size/2 像素；Consolas 字宽约 0.55 em，按此换算字号
        d.add(String(side + x * scale, height - (y_top + size * 0.78) * scale, txt,
                     fontName="Mono", fontSize=(size / 2) / 0.55 * scale,
                     fillColor=colors.HexColor(LCD_COLORS[color])))

    ys = [2, 22, 40, 58, 76, 94]
    for i, (txt, color) in enumerate(status):
        text_at(4, ys[i], txt, 16, color)
        if markers:
            cy = height - (ys[i] + 8) * scale
            d.add(Circle(9, cy, 7.5, fillColor=ACCENT, strokeColor=None))
            d.add(String(9, cy - 3.2, str(i + 1), fontName="YaHeiB", fontSize=8.5,
                         fillColor=colors.white, textAnchor="middle"))
    # 右上角的模拟 RGB 灯
    cx, cy, r = 293 + 11, 11, 11
    d.add(Circle(side + cx * scale, height - cy * scale, r * scale, fillColor=colors.HexColor("#808080"), strokeColor=None))
    d.add(Circle(side + cx * scale, height - cy * scale, (r - 3) * scale, fillColor=colors.HexColor(dot), strokeColor=None))
    # 分隔线和日志区
    d.add(Line(side, height - 114 * scale, side + width, height - 114 * scale, strokeColor=colors.HexColor("#808080"), strokeWidth=1))
    for i, (txt, color) in enumerate(logs):
        text_at(4, 118 + i * 14, txt, 12, color)
    if markers:
        cy = height - 170 * scale
        d.add(Circle(9, cy, 7.5, fillColor=ACCENT, strokeColor=None))
        d.add(String(9, cy - 3.2, "7", fontName="YaHeiB", fontSize=8.5, fillColor=colors.white, textAnchor="middle"))
        cy = height - 11 * scale
        d.add(Circle(side + width - 30 * scale - 8, cy, 7.5, fillColor=colors.HexColor("#c0392b"), strokeColor=None))
        d.add(String(side + width - 30 * scale - 8, cy - 3.2, "灯", fontName="YaHeiB", fontSize=7.5, fillColor=colors.white, textAnchor="middle"))
    return d


story = []

# ---------------- 封面 ----------------
story += [
    Spacer(1, 55 * mm),
    P("LuckyLink 开发板功能测试手册", "title"),
    Spacer(1, 6),
    P("正点原子 DNESP32S3 开发板 · 固件 0.2.0 · BLE 协议版本 2", "subtitle"),
    Spacer(1, 30 * mm),
    table([
        ["项目", "内容"],
        ["适用对象", "课设组员、指导老师和其他测试人员：按本手册在开发板上逐项验证 LuckyLink 的功能"],
        ["被测对象", "开发板固件（工程 NimBLE_GATT_Server，固件版本 0.2.0）+ 电脑端演示程序 tools/luckylink_app.py"],
        ["依据", "Docs/LuckyLink开发规范-v0.2.md（下称“规范”）、README.md"],
        ["日期", "2026-11-16"],
    ], [28 * mm, W - 28 * mm]),
    Spacer(1, 10 * mm),
    P("说明：开发板与最终产品 PCB 的硬件不同。开发板上用 KEY0/KEY1 代替产品按键1/按键2，用屏幕右上角的圆点模拟中央 RGB 灯，"
      "用板载 ES8388 编解码器的麦克风和喇叭代替产品的数字麦克风和功放，用电位器 RV1 模拟电池电压。", "note"),
    PageBreak(),
]

# ---------------- 目录 ----------------
story += [P("目录", "h1")]
toc = [
    ("1", "测试准备：硬件、软件、按键对照、首次配对"),
    ("2", "屏幕阅读指引：状态区、指示灯圆点、调试信息区"),
    ("3", "电脑端程序与串口命令"),
    ("4", "测试项总览"),
    ("5", "测试流程（逐项步骤与预期结果）"),
    ("6", "常见问题排查"),
    ("7", "测试记录表"),
]
story.append(table([["章节", "内容"]] + [[a, b] for a, b in toc], [18 * mm, W - 18 * mm]))
story.append(PageBreak())

# ---------------- 1 测试准备 ----------------
story += [P("1  测试准备", "h1"), P("1.1  需要的东西", "h2")]
story.append(table([
    ["项目", "要求"],
    ["开发板", "正点原子 DNESP32S3，已插好 2.4 寸 SPI 屏（320×240）"],
    ["数据线", "Type-C 线一根，接开发板的 <b>USB_UART</b> 口（CH340，供电 + 串口）。另一个 USB 口（JTAG）测试时不需要"],
    ["跳线帽", "<b>P3 接 1-2 脚</b>：把电位器 RV1 接到 IO8，用来模拟电池电压。不接时电池显示“unknown”，不影响其他测试"],
    ["电脑", "Windows 10/11，带蓝牙 4.2 以上；已安装 ESP-IDF v5.5.6（ESP-IDF 自带的 Python 里已有 bleak）"],
    ["固件", "工程根目录执行 " + C("idf.py build") + " 后用 " + C("idf.py -p COMx flash") + " 烧录（COMx 为 CH340 的串口号）"],
    ["测试音频", "工程里的 " + C("send/") + " 目录：6 段测试音和清单 " + C("messages.json")],
], [26 * mm, W - 26 * mm]))
story += [P("1.2  开发板按键与产品按键的对照", "h2")]
story.append(table([
    ["开发板", "对应产品", "操作与功能"],
    ["KEY0", "按键1（HELLO）", "平时按一下（松开时生效）：生成一条“打招呼”，连接后发给电脑端，按住不会连发。圆点<b>黄色呼吸</b>时按一下：确认收到家人问候（不发打招呼）"],
    ["KEY1", "按键2（VOICE）", "<b>短按</b>（0.6 秒内松开）：播放留言。<b>长按</b>（按住达到 0.6 秒）：开始录音，红色 LED 亮，松开结束"],
    ["BOOT", "（无单独功能）", "未绑定睡眠时和其他按键一样可以唤醒挂坠。<b>不要按住 BOOT 再上电</b>，那会进入下载模式"],
    ["KEY0 + KEY1", "恢复出厂", "两键同时按住 8 秒：清除绑定和全部数据，然后睡眠。不足 8 秒松开什么都不做"],
    ["RESET", "复位键", "重启开发板。已保存的问候、录音和留言不会丢失"],
    ["红色 LED（IO1）", "录音灯 LED3", "只在麦克风真正采集时亮"],
    ["屏幕右上角圆点", "中央 RGB 灯", "颜色含义见 2.2 节"],
], [30 * mm, 30 * mm, W - 60 * mm]))
story += [P("1.3  首次配对（每次清空配对后都要做）", "h2"),
          P("挂坠只接受“配对窗口”里的新电脑。窗口外配对的电脑会被拒绝，并且挂坠会删除它这边的绑定；"
            "但 Windows 会保留它那一半，之后每次连接都会马上断开（见第 6 节）。所以请按以下顺序操作：")]
story.append(table([
    ["步骤", "操作", "看到的现象"],
    ["1", "Windows“设置 → 蓝牙和其他设备”里如有 LuckyLink-XXXX，先选“删除设备”", "—"],
    ["2", "开发板上电，等屏幕出现状态区", "第 2 行：" + C("BLE: ADVERTISING (no owner)") + " 或 " + C("(bonded)")],
    ["3", "未绑定的挂坠上电后直接睡眠（屏幕显示 " + C("NOT PAIRED") + "）。按 BOOT 键唤醒（开发板只有 BOOT 能唤醒，产品为任一按键）", "第 2 行变为 " + C("BLE: PAIRING 120s") + " 并倒数；圆点蓝色闪烁"],
    ["4", "2 分钟内在 ESP-IDF 终端运行 " + C("python tools/luckylink_app.py"), "电脑端：找到设备 → 握手完成；屏幕第 2 行 " + C("BLE: READY  MTU 247")],
    ["5", "以后再运行脚本", "自动重连，不需要按键。2 分钟内没有配对，挂坠会回到睡眠，再按任一键即可"],
], [12 * mm, 78 * mm, W - 90 * mm]))
story.append(PageBreak())

# ---------------- 2 屏幕阅读指引 ----------------
story += [P("2  屏幕阅读指引", "h1"),
          P("屏幕分为三部分：上方 6 行<b>状态区</b>（16 号字）、右上角<b>指示灯圆点</b>、灰线下方 8 行<b>调试信息区</b>（12 号字，滚动显示）。"
            "状态区每 0.2 秒刷新一次。下图是一块已连接、刚收到两条留言的开发板，编号对应 2.1 节的表格。")]
story.append(lcd_mock(1.33, [
    ("LuckyLink-A11B  fw 0.2.0", "cyan"),
    ("BLE: READY  MTU 247", "white"),
    ("State: IDLE", "white"),
    ("Bat: 3.82V normal  HELLO waiting: 0", "white"),
    ("Clip: none", "white"),
    ("List 2  play ON", "white"),
], [
    ("ble: link encrypted, peer authorized", "gray"),
    ("app: APP session ready", "gray"),
    ("app: Receiving message #1794807349", "gray"),
    ("inbox: message 1794807349: 320000 bytes in 5 blocks", "gray"),
    ("app: Message #1794807349 stored", "gray"),
    ("app: cmd 0x41 tx=105 obj=1794807349 arg0=320000 -> s", "gray"),
    ("tatus 0", "gray"),
    ("ble: unauthorized peer, disconnecting", "yellow"),
], "#ffc800"))
story += [Spacer(1, 4), P("图 1  屏幕布局示意（圆点此刻为黄色：播放列表有留言时黄色闪烁；最后一行黄色是警告示例）。"
                          "实际屏幕上没有左侧的编号和“灯”标记。", "note")]

story += [P("2.1  状态区逐行说明", "h2")]
story.append(table([
    ["行", "可能显示的内容", "含义"],
    ["1", C("LuckyLink-A11B  fw 0.2.0"), "设备名（末四位来自设备 ID，电脑端扫描时看到的名字）和固件版本"],
    ["2", C("BLE: ADVERTISING (no owner)"), "未连接，正在广播，还没有绑定过任何电脑"],
    ["", C("BLE: ADVERTISING (bonded)"), "未连接，已有绑定的电脑，它可以直接重连"],
    ["", C("BLE: PAIRING 45s"), "未绑定、配对广播中，剩余秒数。期间第一个完成配对的电脑成为主人；到 0 还没配对就回到睡眠"],
    ["", C("BLE: CONNECTED (not authorized)"), "已连接但还没完成加密/授权。30 秒内没完成会被断开"],
    ["", C("BLE: CONNECTED (no session)"), "已授权，等电脑端完成握手（SESSION_HELLO）"],
    ["", C("BLE: READY  MTU 247"), "可以收发业务数据。MTU 越大，每包数据越多（247 时每包 236 字节）"],
    ["3", C("State: IDLE"), "空闲，可以录音"],
    ["", C("State: RECORDING 1.4s"), "正在录音，后面是已录时长（最长 30 秒）"],
    ["", C("State: FINALIZING"), "录音刚结束，正在写入 Flash"],
    ["", C("State: CLIP_PENDING"), "有一段录音还没传给电脑。此时再长按录音会被拒绝（BUSY），电脑也不能下发留言"],
    ["", C("State: UPLOADING"), "正在把录音传给电脑"],
    ["4", C("Bat: 3.82V normal  HELLO waiting: 0"), "电池电压（由 RV1 模拟）和等级 normal / LOW / CRITICAL；后半段是还没被电脑确认的问候条数"],
    ["", C("Bat: unknown  HELLO waiting: 2"), "电压读不到或超出 2.5～4.5 V（P3 没接 1-2 时就是这样）"],
    ["5", C("Clip: none"), "没有待传的录音"],
    ["", C("Clip #5 2.9s waiting for APP"), "录音 #5（2.9 秒）等待电脑连接后上传"],
    ["", C("Clip #5 2.9s uploading 46%"), "正在上传，后面是电脑已确认的进度"],
    ["6", C("List 2  play ON"), "挂坠播放列表里有 2 条留言；短按播放开关 ON / OFF"],
    ["", C("List 2  play ON  HI!"), "末尾 HI! 表示有待确认的家人问候，圆点正在黄色呼吸，此时按 KEY0 即确认"],
    ["", C("List 2  play ON  hi(pause)"), "有待确认的家人问候，但处于 10 分钟暂停期（圆点不亮），此时按 KEY0 是正常打招呼"],
    ["", C("Msg #1794807349 receiving 40%  list 2"), "正在接收这条留言（还不在列表里），后面是已写入 Flash 的进度"],
    ["", C("Msg #1794807349 PLAYING  list 2"), "正在播放这条留言（播完才从列表删除）"],
], [10 * mm, 72 * mm, W - 82 * mm]))

story += [CondPageBreak(70 * mm), P("2.2  指示灯圆点（模拟中央 RGB 灯）", "h2"),
          P("按用户的灯光需求定义，编号即优先级：同时满足多个条件时只显示编号最小的一种。圆点熄灭时显示为深灰色，外圈是灰色边框。"
      "录音由开发板上的红色小灯表示；播放列表为空时不亮灯，只响一声“叮”。上传、接收留言时不单独亮灯。")]
dot_rows = [["优先级", "颜色与节奏", "含义"]]
dots = [
    ("#ff0000", "红色闪烁 3 次", "故障或操作被拒绝（BUSY、TOO_SHORT、LOW_BATTERY、IO_ERROR 等），原因见调试信息区"),
    ("#181818", "圆点熄灭，红色小灯亮", "正在录音：开发板上的红色 LED 常亮"),
    ("#e0e0e0", "白色常亮", "正在播放留言"),
    ("#00ff00", "绿色亮 0.3 秒", "问候或录音已成功送达电脑端"),
    ("#181818", "不亮灯，响“叮”一声", "短按了，但没有可以播放的留言（播放列表为空或短按播放为 OFF）"),
    ("#ffc800", "黄色呼吸", "家人问候待确认：呼吸 5 分钟、暂停 10 分钟循环；按 KEY0 确认；12 小时未确认自动取消"),
    ("#ffc800", "黄色闪烁（0.5 秒亮灭）", "播放列表里有留言，并且短按播放为 ON"),
    ("#ff0000", "红色呼吸", "电量低（LOW 或 CRITICAL）"),
    ("#0000ff", "蓝色闪烁（0.25 秒亮灭）", "未绑定，配对广播中（按键唤醒后 2 分钟）"),
    ("#0000ff", "蓝色常亮", "未连接"),
    ("#181818", "熄灭", "已连接且空闲"),
]
for i, (hexcolor, name, meaning) in enumerate(dots):
    sw = Drawing(14, 12)
    sw.add(Circle(7, 6, 5.5, fillColor=colors.HexColor(hexcolor), strokeColor=colors.HexColor("#808080"), strokeWidth=1))
    dot_rows.append([str(i + 1), Table([[sw, P(name, "cell")]], colWidths=[17, 46 * mm],
                                       style=[("VALIGN", (0, 0), (-1, -1), "MIDDLE"), ("LEFTPADDING", (0, 0), (-1, -1), 0)]),
                     meaning])
story.append(table(dot_rows, [14 * mm, 66 * mm, W - 80 * mm]))

story += [CondPageBreak(60 * mm), P("2.3  调试信息区", "h2"),
          P("灰线下方滚动显示最近的 8 行日志，最新的在最下面，和串口日志同源。格式是“模块: 内容”，太长的会折成两行。"
            "<b>灰色</b>是普通信息，<b>黄色</b>是警告，<b>红色</b>是错误。LuckyLink 自己的模块显示全部信息，蓝牙协议栈等系统模块只显示警告和错误。")]
story.append(table([
    ["模块前缀", "来源", "模块前缀", "来源"],
    [C("app"), "业务控制器（最常看）", C("ble"), "蓝牙连接、配对、授权"],
    [C("rec"), "录音", C("play"), "留言播放"],
    [C("clip"), "录音存储", C("inbox"), "留言收件箱 / 播放列表"],
    [C("xfer"), "录音上传", C("rx"), "留言接收"],
    [C("evt"), "问候存储", C("bat"), "电池采样"],
    [C("dbg"), "串口调试命令", C("audio"), "ES8388 / I2S"],
], [22 * mm, W / 2 - 22 * mm, 22 * mm, W / 2 - 22 * mm]))
story += [Spacer(1, 6), P("常见日志及含义：")]
story.append(table([
    ["日志", "含义"],
    [C("app: HELLO #3 saved"), "按了 KEY0，问候 #3 已保存"],
    [C("app: HELLO #3 acked by APP"), "电脑端已保存并确认问候 #3（圆点绿色亮 0.3 秒）"],
    [C("app: VOICE short press / long press"), "KEY1 被判定为短按 / 长按"],
    [C("app: Recording clip #5") + " → " + C("app: Clip #5 saved 2.9s"), "开始录音 → 录音结束并保存"],
    [C("app: Uploading clip #5") + " → " + C("app: Clip #5 delivered to APP"), "开始上传 → 电脑端校验通过，挂坠回收存储"],
    [C("app: Family says hello (#...)"), "收到电脑端的打招呼，开始黄色呼吸"],
    [C("app: Family hello #... confirmed"), "老人在黄灯呼吸时按了 KEY0，结果会发给电脑端"],
    [C("app: Family hello #... timed out"), "12 小时没有确认，自动取消，结果会发给电脑端"],
    [C("app: Receiving message #...") + " → " + C("app: Message #... stored"), "开始接收留言 → 留言完整保存（CRC 正确）"],
    [C("app: Playing message #... 3.0s"), "开始播放列表第 1 条"],
    [C("app: Message #... played, removed"), "完整播完，已从列表删除"],
    [C("app: Playback stopped, message kept"), "播放中短按停止，这条保留在列表里"],
    [C("app: Message #... moved to 1"), "电脑端调整了播放顺序"],
    [C("app: Message #... played"), "留言自然播完"],
    [C("app: No message to play"), "短按时播放列表为空（响“叮”一声）"],
    [C("app: Short-press play is OFF"), "短按播放已被电脑端关闭（响“叮”一声）"],
    [C("app: REC refused: BUSY"), "录音被拒绝：有录音没传完、正在上传或存储还在回收"],
    [C("app: Clip dropped: TOO_SHORT"), "录音不足 0.3 秒，已丢弃"],
    [C("app: Play refused: LOW_BATTERY"), "电量严重不足，拒绝播放"],
    [C("app: Short-press play ON / OFF"), "电脑端改了短按播放开关"],
    [C("app: cmd 0x40 tx=.. obj=.. -> status 0"), "收到电脑端命令（0x40 = MSG_BEGIN），status 0 表示成功，其他数字见 3.3 节"],
    [C("ble: new owner bonded / owner reconnected"), "新电脑绑定成功 / 已绑定的电脑重连"],
    [C("ble: unauthorized peer, disconnecting"), "黄色警告：挂坠已有主人，陌生电脑被断开"],
    [C("ble: disconnected, reason 531"), "电脑主动断开。如果连接后马上反复出现，见第 6 节“旧配对”"],
], [92 * mm, W - 92 * mm]))
story.append(PageBreak())

# ---------------- 3 电脑端与串口 ----------------
story += [P("3  电脑端程序与串口命令", "h1"), P("3.1  电脑端程序 luckylink_app.py", "h2"),
          P("电脑端程序在手机 APP 做出来之前充当 APP。在 ESP-IDF 终端（或已安装 bleak 的 Python）里，于工程根目录运行：")]
story.append(code("python tools/luckylink_app.py [参数]"))
story.append(table([
    ["参数", "作用"],
    ["（无参数）", "连接、握手，自动确认问候、下载录音，每 10 秒打印一次状态；断线后自动重连。Ctrl+C 退出"],
    [C("--app-hello"), "连接后向挂坠打招呼（圆点黄色呼吸，老人按 KEY0 确认）"],
    [C("--send-tone 3000"), "下发一段 3 秒测试音留言，可重复写多次"],
    [C("--send 文件.wav"), "把 16 位 PCM WAV 作为留言下发，自动转 16 kHz 单声道，最长 30 秒"],
    [C("--send-list send/messages.json"), "按清单依次下发 send/ 目录里的 6 段测试音频"],
    [C("--play-mode on / off"), "设置挂坠的短按播放开关"],
    [C("--move ID 1"), "把留言 ID 移到播放列表第 1 位（自动带上最新列表版本号）"],
    [C("--delete ID") + " / " + C("--clear-list"), "删除某条留言 / 清空播放列表"],
    [C("--drop-every 25"), "故障注入：上下行每 25 个音频包故意丢 1 个，观察重传"],
    [C("--duration 60"), "运行 60 秒后自动退出"],
    [C("--unpair"), "删除电脑上保存的配对信息"],
    [C("--selftest"), "只自检协议编解码，不连接设备"],
], [56 * mm, W - 56 * mm]))
story += [Spacer(1, 6), P("电脑端输出中需要关注的行：")]
story.append(table([
    ["输出", "含义"],
    ["握手完成，MTU 247", "连接成功，可以开始测试"],
    ["&gt;&gt;&gt; 向你打个招呼！（问候 #3 ……）", "收到挂坠的问候并已保存、确认"],
    ["已接收 x/y 字节 → &gt;&gt;&gt; 收到一段语音：…已保存为 received\\…\\clip_5.wav", "录音上传完成，CRC 校验通过，WAV 可双击播放"],
    ["已发送 x/y 字节 → &gt;&gt;&gt; 留言 #… 已传到挂坠", "留言下发完成，挂坠校验通过"],
    ["[播放列表 v5] 短按播放开，共 2 条（下面逐条列出顺序和状态）", "挂坠推送的播放列表（以挂坠为准，有变化时自动推送）"],
    ["&gt;&gt;&gt; 老人确认收到了你的问候 #…（等了 x 分钟）", "挂坠上按 KEY0 确认了家人问候；程序自动回 ACK_HELLO_RESULT"],
    ["&gt;&gt;&gt; 你的问候 #… 12 小时内没有被确认，挂坠已自动取消", "家人问候超时"],
    ["&gt;&gt;&gt; 挂坠开始播放留言 #… / 播放结束：播完", "挂坠播放时实时上报"],
    ["[状态] IDLE，电池 3.82 V（正常…），待传片段：无…", "每 10 秒一次的状态汇总"],
], [86 * mm, W - 86 * mm]))
story += [Spacer(1, 4), P("收到的录音和问候保存在 " + C("received\\&lt;设备ID&gt;\\") + "：" + C("clip_N.wav") + " 是挂坠录音，"
                          + C("hello.json") + " 是问候记录，" + C("msg_*.pcm") + " 和 " + C("outbox.json") + " 是电脑发出的留言。", "note")]

story += [CondPageBreak(70 * mm), P("3.2  串口调试命令（不需要电脑蓝牙）", "h2"),
          P("用 ESP-IDF 的串口监视器（" + C("idf.py -p COMx monitor") + "，115200）或任意串口助手连接 USB_UART 口，输入命令后回车。"
            "命令走的是和真实按键相同的处理流程，适合没有蓝牙的电脑或需要精确控制按键时长时使用。"
            "<b>注意：串口监视器开着时不能烧录，也不能被其他程序占用。</b>")]
story.append(table([
    ["命令", "等同于", "说明"],
    [C("hello"), "按一下 KEY0", "生成一条问候"],
    [C("short"), "短按 KEY1", "播放留言"],
    [C("rec 3000"), "长按 KEY1 录 3 秒", "实际按住 3.6 秒（含 0.6 秒长按判定）"],
    [C("press") + " / " + C("release"), "按下 / 松开 KEY1", "手动控制按住时长"],
    [C("factory"), "KEY0 + KEY1 按住 8 秒", "恢复出厂，然后睡眠"],
    [C("tone 2000"), "—", "不经过蓝牙，直接生成一条 2 秒的测试提示音留言（嘀嘀声），排到播放列表末尾"],
    [C("inbox"), "—", "按顺序打印播放列表和版本号：每条的 ID、字节数、状态（queued / playing / receiving）"],
    [C("fh 300"), "—", "待确认的家人问候计时快进 300 秒（进入暂停期）；" + C("fh 600") + " 回到呼吸期；" + C("fh 43200") + " 触发 12 小时超时"],
    [C("status"), "—", "打印一行完整状态（主状态、连接、电池、片段、收件箱等）"],
    [C("reset"), "—", "直接恢复出厂：清空问候、录音、留言和绑定，然后睡眠。之后电脑上的旧配对也要删除"],
], [32 * mm, 36 * mm, W - 68 * mm]))

story += [CondPageBreak(50 * mm), P("3.3  状态码速查", "h2")]
story.append(table([
    ["码", "名称", "码", "名称", "码", "名称", "码", "名称"],
    ["0", "OK", "4", "UNAUTHORIZED", "8", "BAD_OFFSET", "12", "LOW_BATTERY"],
    ["1", "BAD_VERSION", "5", "BUSY", "9", "CRC_MISMATCH", "13", "UNSUPPORTED"],
    ["2", "BAD_LENGTH", "6", "NO_SPACE", "10", "IO_ERROR", "14", "NOT_READY"],
    ["3", "BAD_ARGUMENT", "7", "NOT_FOUND", "11", "TOO_SHORT", "15", "TIMEOUT"],
], [8 * mm, W / 4 - 8 * mm] * 4))
story.append(PageBreak())

# ---------------- 4 测试项总览 ----------------
CASES = [
    # (编号, 名称, 类别, 优先级, 开发阶段实测)
    ("T01", "开机自检与屏幕显示", "基础", "高", "已实测"),
    ("T02", "首次配对与重连（睡眠、唤醒、2 分钟窗口）", "连接", "高", "部分（旧配对方式已实测，新生命周期未测）"),
    ("T03", "已绑定后其他电脑被拒绝", "连接", "中", "未测"),
    ("T04", "按键1 打招呼（上行 HELLO）", "上行", "高", "已实测"),
    ("T05", "按键2 短按 / 长按判定", "按键", "高", "已实测"),
    ("T06", "长按录音并上传", "上行", "高", "已实测"),
    ("T07", "录音过短与 30 秒上限", "上行", "中", "未测"),
    ("T08", "有录音未上传时再录音（BUSY）", "上行", "中", "未测"),
    ("T09", "家人问候：确认、暂停与超时", "下行", "高", "已实测（含离线补发、重启续计时；灯效待目测）"),
    ("T10", "留言下发", "下行", "高", "已实测"),
    ("T11", "播放列表：按顺序播放、播完删除", "下行", "高", "未测（列表规则已改）"),
    ("T12", "播放中短按停止、长按打断录音（留言保留）", "下行", "高", "未测"),
    ("T13", "短按播放开关与“没有留言”提示", "下行", "中", "未测"),
    ("T14", "上行优先：有录音待传时下发留言", "下行", "中", "已实测"),
    ("T15", "离线补传与离线播放", "综合", "高", "未测"),
    ("T16", "传输中断后续传", "可靠性", "高", "未测"),
    ("T17", "丢包重传", "可靠性", "中", "已实测（下行）"),
    ("T18", "调整顺序、版本号冲突、删除", "下行", "高", "已实测"),
    ("T19", "电池电压与分级（RV1）", "基础", "中", "未测"),
    ("T20", "恢复出厂（两键 8 秒）", "基础", "中", "未测"),
]
story += [P("4  测试项总览", "h1"),
          P("“开发阶段实测”一栏记录开发过程中已在开发板上跑过的情况，正式测试时仍需按第 5 节全部重做。"
            "建议按编号顺序进行：前面的测试项会为后面的准备好状态（例如 T10 留下的留言供 T11 播放）。")]
story.append(table([["编号", "测试项", "类别", "优先级", "开发阶段实测"]] + [list(c) for c in CASES],
                   [14 * mm, 70 * mm, 18 * mm, 16 * mm, W - 118 * mm]))
story.append(PageBreak())

# ---------------- 5 测试流程 ----------------
story += [P("5  测试流程", "h1"),
          P("每个测试项给出前置条件、操作步骤和预期结果。预期结果分为“屏幕”（状态区与调试信息区）、“灯”（圆点、红色 LED）、"
            "“电脑”（电脑端程序输出）和“声音”。所有现象都符合才算通过。命令里的 " + C("app.py") + " 是 "
            + C("python tools/luckylink_app.py") + " 的简写。")]


def case(cid, name, purpose, pre, steps, expect, spec=""):
    head = Table([[P(f"<b>{cid}</b>", "cell"), P(f"<b>{name}</b>", "cell"),
                   P("结果：□ 通过　□ 不通过", "cell")]],
                 colWidths=[16 * mm, W - 66 * mm, 50 * mm])
    head.setStyle(TableStyle([("BACKGROUND", (0, 0), (-1, -1), HEAD_BG), ("GRID", (0, 0), (-1, -1), 0.5, LINE),
                              ("VALIGN", (0, 0), (-1, -1), "MIDDLE"), ("TOPPADDING", (0, 0), (-1, -1), 4),
                              ("BOTTOMPADDING", (0, 0), (-1, -1), 5)]))
    rows = [["目的", purpose], ["前置条件", pre],
            ["步骤", "<br/>".join(f"{i + 1}. {s}" for i, s in enumerate(steps))],
            ["预期结果", "<br/>".join("• " + e for e in expect)]]
    if spec:
        rows.append(["规范依据", spec])
    rows.append(["备注", "<br/><br/>"])
    body = table(rows, [16 * mm, W - 16 * mm], header=False)
    return KeepTogether([head, body, Spacer(1, 9)])


story += [
    case("T01", "开机自检与屏幕显示", "确认固件正常启动、屏幕和协议自检正常。",
         "已烧录固件 0.2.0；USB_UART 口已连接。",
         ["按 RESET 重启开发板。", "观察屏幕；如开着串口监视器，同时观察串口日志。"],
         ["屏幕：第 1 行 " + C("LuckyLink-XXXX  fw 0.2.0") + "；第 2 行 " + C("BLE: ADVERTISING ...") + "；第 3 行 " + C("State: IDLE") + "（有待传录音时为 CLIP_PENDING）。",
          "屏幕调试区：出现 " + C("app: LuckyLink-XXXX ready") + "，没有红色错误行。",
          "串口：" + C("app: protocol v2 self-test passed") + "；" + C("inbox_store: playlist vN: N queued ...") + "。",
          "灯：圆点蓝色常亮（未连接）；红色 LED 不亮。"],
         "规范 5.2、13（报文样例自检）"),
    case("T02", "首次配对与重连（睡眠、唤醒、2 分钟窗口）", "确认绑定生命周期：未绑定睡眠、按键唤醒后 2 分钟配对、超时回睡眠、绑定后直接重连。",
         "挂坠未绑定（新烧录，或 T20 恢复出厂后）；Windows 蓝牙设置里已删除 LuckyLink-XXXX；电脑端程序未运行。",
         ["给开发板上电或按 RESET，观察屏幕。", "按一下任一按键（KEY0~KEY3 或 BOOT），不运行电脑端程序，等 2 分钟。",
          "再按一下任一按键，2 分钟内运行 " + C("app.py") + "。", "看到“握手完成”后 Ctrl+C 退出，再次运行 " + C("app.py") + "（不按键）。",
          "（可选）在配对广播期间按 KEY0、短按和长按 KEY1。"],
         ["步骤 1：挂坠不启动蓝牙，屏幕显示 " + C("NOT PAIRED") + " / " + C("Press BOOT to pair") + "（深度睡眠）。",
          "步骤 2：唤醒后第 2 行 " + C("BLE: PAIRING 120s") + " 倒数、圆点蓝色闪烁；倒数到 0 回到睡眠（日志 " + C("pairing window over without a bond") + "）。",
          "步骤 3：调试区 " + C("ble: new owner bonded") + "，第 2 行 " + C("BLE: READY  MTU 247") + "；电脑端“握手完成”。",
          "步骤 4：自动重连，无需按键；绑定后即使立即断开也保持已绑定（重启后不会再睡眠）。",
          "步骤 5：未绑定时按键只显示 " + C("app: Not paired: open the app to pair") + "，不产生问候和录音。"],
         "规范 7.2"),
    case("T03", "已绑定后其他电脑被拒绝", "确认已有主人时，新电脑不能取得挂坠。",
         "挂坠已绑定电脑 A；准备另一台电脑 B（或在电脑 A 上删除配对，模拟新电脑）。",
         ["在电脑 B 上运行 " + C("app.py") + "。", "观察 30 秒。"],
         ["屏幕调试区：黄色 " + C("ble: unauthorized peer, disconnecting") + "。",
          "电脑 B：连接中断。挂坠不会因此换主人；只有恢复出厂（T20）后才能重新配对。",
          "之后电脑 A 仍可正常重连（如用电脑 A 模拟，需先恢复出厂再重新配对）。"],
         "规范 7.2"),
    case("T04", "按键1 打招呼（上行 HELLO）", "确认问候先保存、再发送，电脑端确认后才删除。",
         "电脑端程序运行中，屏幕 " + C("BLE: READY") + "。",
         ["按一下 KEY0。", "按住 KEY0 3 秒再松开。", "快速连按 KEY0 5 次。"],
         ["电脑：每次按下出现一条“&gt;&gt;&gt; 向你打个招呼！”，编号连续不重复；按住 3 秒只算 1 次；连按 5 次得到 5 条。",
          "屏幕调试区：" + C("app: HELLO #n saved") + "，随后 " + C("app: HELLO #n acked by APP") + "；第 4 行 HELLO waiting 回到 0。",
          "灯：每条被确认时圆点绿色亮 0.3 秒。",
          "电脑：问候记录写入 " + C("received\\&lt;设备ID&gt;\\hello.json") + "。"],
         "规范 5.3、8.3"),
    case("T05", "按键2 短按 / 长按判定", "确认 0.6 秒阈值判定准确，短按不会误录音，长按不会误播放。",
         "播放列表至少有 1 条留言（可串口 " + C("tone 2000") + " 生成）；状态 IDLE。",
         ["快速点按 KEY1（约 0.2 秒），重复 5 次。", "按住 KEY1 约 1 秒后松开。", "在 0.5～0.7 秒之间反复尝试按压 10 次。"],
         ["点按：调试区 " + C("app: VOICE short press") + "，播放留言；红色 LED 不亮。",
          "按住 1 秒：" + C("app: VOICE long press") + " → " + C("app: Recording clip #n") + "，红色 LED 亮；松开后不触发播放。",
          "阈值附近每次都只出现短按或长按其中一种，没有既录音又播放。"],
         "规范 5.1"),
    case("T06", "长按录音并上传", "确认录音完整保存并上传，电脑端校验后保存为 WAV。",
         "电脑端程序运行中；状态 IDLE。",
         ["按住 KEY1，红色 LED 亮后说话约 3 秒，松开。", "等待电脑端提示保存完成。",
          "双击打开电脑端保存的 WAV 试听。"],
         ["灯：长按约 0.6 秒后红色 LED 亮、圆点熄灭；松开后红色 LED 立即熄灭；电脑端校验完成后圆点绿色亮 0.3 秒。",
          "屏幕：第 3 行 " + C("State: RECORDING x.xs") + " 计时 → FINALIZING → UPLOADING；第 5 行显示上传百分比，最后变回 " + C("Clip: none") + "。",
          "屏幕调试区：" + C("app: Clip #n saved 3.0s") + " → " + C("app: Clip #n delivered to APP") + "。",
          "电脑：“&gt;&gt;&gt; 收到一段语音：3.0 秒，已保存为 …clip_n.wav”。3 秒录音约 2 秒内传完。",
          "声音：WAV 能听清人声，没有变速、断续或持续噪声。"],
         "规范 5.3、6.2、9"),
    case("T07", "录音过短与 30 秒上限", "确认过短的录音被丢弃，超长的录音自动停止。",
         "状态 IDLE；没有待传录音。",
         ["串口 " + C("press") + "，约 0.8 秒后 " + C("release") + "（录音不足 0.3 秒）。",
          "按住 KEY1 超过 32 秒再松开（或串口 " + C("press") + "，35 秒后 " + C("release") + "）。"],
         ["过短：调试区 " + C("app: Clip dropped: TOO_SHORT") + "；圆点红色闪烁 3 次；不产生待传录音。",
          "超长：第 3 行计时到 30.0s 自动结束，红色 LED 熄灭；录音长 30 秒；松开之前不会开始新的录音。"],
         "规范 5.3"),
    case("T08", "有录音未上传时再录音（BUSY）", "确认不会覆盖未交付的录音。",
         "关闭电脑端程序；先长按录一段音，屏幕第 3 行为 CLIP_PENDING。",
         ["再次长按 KEY1。", "按一下 KEY0。"],
         ["长按：调试区 " + C("app: REC refused: BUSY") + "；圆点红色闪烁 3 次；红色 LED 不亮；原录音仍在（第 5 行不变）。",
          "KEY0：问候照常保存（HELLO waiting 加 1）。"],
         "规范 4、5.3"),
    case("T09", "家人问候：确认、暂停与超时", "确认 KEY0 的两种状态、15 分钟循环节奏和 12 小时超时，以及结果能送达电脑端。",
         "已配对；没有待确认的家人问候。准备串口终端用于快进计时。",
         ["运行 " + C("app.py --app-hello") + "，保持程序运行。", "圆点黄色呼吸时按一下 KEY0。",
          "Ctrl+C 关掉程序后重新运行 " + C("app.py --app-hello") + "；串口输入 " + C("fh 300") + "，然后按一下 KEY0。",
          "串口输入 " + C("fh 600") + "，观察圆点；再输入 " + C("fh 43200") + "。",
          "第三次 " + C("app.py --app-hello") + " 后关闭电脑端程序，在挂坠上按 KEY0 确认，然后重新运行 " + C("app.py") + "。"],
         ["步骤 1：电脑“向挂坠打招呼：OK”；圆点黄色呼吸；屏幕第 6 行末尾 " + C("HI!") + "；调试区 " + C("app: Family says hello (#...)") + "。",
          "步骤 2：圆点立即停止呼吸；调试区 " + C("app: Family hello #... confirmed") + "；<b>没有</b> " + C("HELLO #n saved") + "；电脑“&gt;&gt;&gt; 老人确认收到了你的问候”。",
          "步骤 3：快进后圆点熄灭，第 6 行末尾 " + C("hi(pause)") + "；这时按 KEY0 生成普通问候（" + C("HELLO #n saved") + "），家人问候仍待确认。",
          "步骤 4：" + C("fh 600") + " 后（累计 15 分钟）圆点重新黄色呼吸；" + C("fh 43200") + " 后调试区 " + C("app: Family hello #... timed out") + "，圆点熄灭，电脑“12 小时内没有被确认，挂坠已自动取消”。",
          "步骤 5：重新连接后电脑端补收到“老人确认收到了你的问候”，确认后不再重复出现。",
          "按键2（短按、长按）不影响黄色呼吸；挂坠按 RESET 重启后，待确认的问候继续提示。"],
         "规范 5.3、5.6、8.4"),
    case("T10", "留言下发", "确认留言完整写入挂坠收件箱。",
         "已配对；没有待传录音（第 5 行 " + C("Clip: none") + "）。",
         ["运行 " + C("app.py --send-list send/messages.json") + "。", "等待 6 条全部完成。", "串口输入 " + C("inbox") + "（可选）。"],
         ["电脑：每条显示发送进度，并出现“&gt;&gt;&gt; 留言 #… 已传到挂坠”和“挂坠已保存留言 #…”；22 秒音频总计约 1 分钟内完成。",
          "屏幕：接收时第 6 行 " + C("Msg #… receiving x%") + "；完成后 " + C("List 6  play ON") + "。",
          "屏幕调试区：每条 " + C("app: Receiving message #…") + " → " + C("app: Message #… stored") + "，没有红色错误。",
          "电脑：每次保存后打印 " + C("[播放列表 vN]") + "，6 条按发送顺序排列，版本号逐次加 1。", "灯：完成后圆点黄色闪烁（列表有留言）。"],
         "规范 10.1、10.2"),
    case("T11", "播放列表：按顺序播放、播完删除", "确认短按按列表顺序播放，完整播完才删除，列表空了只响“叮”。",
         "T10 完成，播放列表有 6 条；电脑端程序运行中（用于观察推送的列表）。",
         ["短按 KEY1，等这一条完整播完。", "重复短按，每次都等播完，直到 6 条都播过。", "再短按一次。"],
         ["声音：按列表顺序依次听到 提示音 → 叮咚 → 小旋律 → 扫频 → 短音 → 立体声转换的三音；音调稳定，没有变速和咔哒声。",
          "屏幕：播放时第 6 行 " + C("Msg #… PLAYING  list n") + "；播完后调试区 " + C("app: Message #… played, removed") + "，List 减 1。",
          "电脑：每条“挂坠开始播放留言”→“播放结束：播完（已从列表删除）”，随后推送的列表少一条，版本号加 1。",
          "第 7 次短按：只响“叮”一声，不亮灯；调试区 " + C("app: No message to play") + "。",
          "灯：播放时圆点白色常亮；列表空了以后黄色闪烁消失。"],
         "规范 5.4、10.3"),
    case("T12", "播放中短按停止、长按打断录音（留言保留）", "确认播放中误触不会删掉留言，播放与录音互斥。",
         "播放列表至少有 2 条较长的留言（可串口 " + C("tone 8000") + " 两次）；状态 IDLE。",
         ["短按开始播放第 1 条，播放到一半时再短按。", "再短按一次。", "播放到一半时长按 KEY1 并说话 2 秒，松开。", "播放过程中按一下 KEY0。"],
         ["步骤 1：立即停止，不会自动播下一条；调试区 " + C("app: Playback stopped, message kept") + "；电脑端“播放结束：短按停止（保留）”，列表不变。",
          "步骤 2：从头播放同一条（仍是第 1 条）。",
          "步骤 3：按下的瞬间喇叭停止，0.6 秒后红色 LED 亮并开始录音；电脑端“长按录音打断（保留）”，列表不变；录到的 WAV 里没有喇叭声。",
          "步骤 4：播放不中断，问候正常保存。"],
         "规范 5.4"),
    case("T13", "短按播放开关与“叮”提示", "确认电脑端能关闭短按播放，没有可播放的留言时只响“叮”。",
         "已配对；播放列表至少有 1 条留言。",
         ["运行 " + C("app.py --play-mode off --duration 10") + "，然后短按 KEY1。",
          "运行 " + C("app.py --play-mode on --duration 10") + "，然后短按 KEY1。",
          "运行 " + C("app.py --clear-list --duration 10") + "（清空列表），然后短按 KEY1。"],
         ["OFF：第 6 行显示 " + C("play OFF") + "；短按不播放，只响“叮”一声，不亮灯；调试区 " + C("app: Short-press play is OFF") + "；黄色闪烁提示不出现。",
          "ON：第 6 行 " + C("play ON") + "；短按播放列表第 1 条。",
          "列表为空时短按：调试区 " + C("app: No message to play") + "，响“叮”一声，不亮灯。"],
         "规范 5.4、5.5"),
    case("T14", "上行优先：有录音待传时下发留言", "确认有录音没传完时，留言会等录音传完再发。",
         "关闭电脑端程序；长按录一段音，屏幕为 CLIP_PENDING。",
         ["运行 " + C("app.py --send-tone 3000") + "。"],
         ["电脑：先“下载片段 #n … 收到一段语音”，再“发送留言 #…”。",
          "屏幕调试区：" + C("app: Clip #n delivered to APP") + " 出现在 " + C("app: Receiving message") + " 之前。"],
         "规范 4（上行优先）、10.2"),
    case("T15", "离线补传与离线播放", "确认断开蓝牙时功能照常，重连后补传和同步。",
         "播放列表有 2 条以上留言；电脑端程序已关闭（第 2 行 ADVERTISING）。",
         ["按 3 次 KEY0。", "长按录一段 3 秒的音。", "短按 KEY1 播放 1 条留言。", "运行 " + C("app.py") + "。"],
         ["离线时：问候保存（HELLO waiting 3）、录音保存（CLIP_PENDING）、留言照常播放。",
          "重连后：电脑端收到 3 条问候并依次确认、下载录音；推送的播放列表里已没有播完的那条。",
          "屏幕：HELLO waiting 回到 0，" + C("Clip: none") + "，List 减少 1。"],
         "规范 2.1、5.5"),
    case("T16", "传输中断后续传", "确认上传和下发中途断开后，从已确认的位置继续。",
         "已配对。",
         ["录一段 20 秒以上的音，运行 " + C("app.py") + "，上传到 50% 左右时 Ctrl+C。", "重新运行 " + C("app.py") + "。",
          "运行 " + C("app.py --send send/04_sweep_10s.wav") + "，发送到 50% 左右时 Ctrl+C。", "重新运行 " + C("app.py") + "（不带 --send）。",
          "下发途中按 RESET 重启开发板，再运行 " + C("app.py") + "。"],
         ["上传续传：电脑端“下载片段 #n …从 xxxxx 字节开始”（不是 0），收齐后 CRC 正确。",
          "下发续传：电脑端“发送留言 #… 从 xxxxx 开始”，挂坠最后保存成功，播放完整无断点。",
          "开发板重启后：串口 " + C("inbox") + " 显示该留言为 receiving 和已收字节数，重连后继续发送。"],
         "规范 9、10.2"),
    case("T17", "丢包重传", "确认人为丢包时数据仍然完整。",
         "已配对；有待传录音（用于上行）。",
         ["运行 " + C("app.py --drop-every 25 --send-tone 5000") + "。"],
         ["上行和下行都能完成，CRC 校验通过（电脑端没有“CRC 校验失败”）。",
          "速度比不丢包时慢（下行约 10 KB/s），但没有卡死；挂坠调试区没有红色错误。"],
         "规范 9、10.2"),
    case("T18", "调整顺序、版本号冲突、删除", "确认 APP 能管理挂坠的播放列表，并且不会因为并发操作而错乱。",
         "播放列表有 3 条留言（" + C("--send-tone 1000 --send-tone 1500 --send-tone 2000") + "）。",
         ["记下电脑端打印的列表和版本号 vN。", "运行 " + C("app.py --move 第3条的ID 1 --duration 10") + "。",
          "短按 KEY1。", "运行 " + C("app.py --delete 某条ID --duration 10") + "。",
          "（可选，需要写个小脚本或在上位机调试菜单里）用旧版本号 vN 发 MSG_MOVE。",
          "下发留言直到 8 条或约 45 秒，再下发一条。"],
         ["调序后：推送的列表变为第 3 条排在最前，版本号加 1；调试区 " + C("app: Message #… moved to 1") + "。",
          "短按播放的是调序后的第 1 条。",
          "删除后：推送的列表少一条，版本号加 1；删的是正在播放的那条时先停止（播放结束：被删除）。",
          "旧版本号：返回 STALE_LIST，列表不变，挂坠随即推送最新列表。",
          "超出容量：电脑端“被挂坠拒绝：NO_SPACE”，原有留言一条都不少。"],
         "规范 6.4、10.4"),
    case("T19", "电池电压与分级（RV1）", "确认电压读数和低电量分级、严重低电量时的保护。",
         "P3 跳线帽接 1-2 脚；电脑端程序运行中。",
         ["转动 RV1，观察第 4 行电压从高到低变化。", "调到 CRITICAL 后长按录音、短按播放、按 KEY0。", "调回 normal。"],
         ["屏幕：约 3.75 V 以上 normal；降到 3.65 V 以下变 LOW；3.40 V 以下变 CRITICAL；回升时 3.55 V / 3.75 V 以上才恢复（有回差，连续 3 次采样才切换）。",
          "CRITICAL：录音被拒绝（" + C("REC refused: LOW_BATTERY") + "），播放被拒绝（" + C("Play refused: LOW_BATTERY") + "），圆点红色闪烁 3 次；KEY0 问候照常。",
          "LOW 和 CRITICAL：没有更高优先级的提示时，圆点红色呼吸；回到 normal 后停止。电脑端状态里的电池电压与屏幕一致。"],
         "规范 11"),
    case("T20", "恢复出厂（两键 8 秒）", "确认两键组合恢复出厂，且不会误触发单键功能。",
         "挂坠已绑定，有问候、录音或留言数据。",
         ["同时按住 KEY0 和 KEY1，约 3 秒后松开。", "再同时按住 KEY0 和 KEY1，保持 8 秒以上（或串口 " + C("factory") + "）。",
          "在 Windows 里删除 LuckyLink-XXXX，按 BOOT 唤醒挂坠，2 分钟内运行 " + C("app.py") + "。"],
         ["步骤 1：什么都不发生：不出现 " + C("HELLO #n saved") + "，不录音，红色 LED 不亮。",
          "步骤 2：8 秒时调试区 " + C("Both keys held 8s") + " → " + C("app: Factory reset done") + "，圆点红闪，屏幕显示 " + C("FACTORY RESET") + " 并睡眠。",
          "步骤 3：唤醒后第 2 行 " + C("BLE: PAIRING 120s") + "；重新配对后 HELLO waiting 0、" + C("Clip: none") + "、列表为空、play ON。",
          "录音中途（KEY1 已按住超过 0.6 秒）再按 KEY0 不算组合键，KEY0 照常发问候。"],
         "规范 5.1、7.2"),

]
story.append(PageBreak())

# ---------------- 6 常见问题 ----------------
story += [P("6  常见问题排查", "h1")]
story.append(table([
    ["现象", "原因", "处理"],
    ["电脑端反复“连接中断”，屏幕调试区每次连接后约 0.3 秒就出现 " + C("disconnected, reason 531"),
     "Windows 保留了旧的配对，挂坠这边已经没有（挂坠恢复过出厂，或挂坠已有别的主人时配对过）",
     "在 Windows 蓝牙设置里删除 LuckyLink-XXXX；按 BOOT 唤醒挂坠（如在睡眠）；2 分钟内运行电脑端程序"],
    ["电脑端一直“正在扫描”找不到设备", "开发板没上电、离得太远，或已被另一台电脑连着", "确认屏幕第 2 行是 ADVERTISING；关闭其他电脑上的程序"],
    ["烧录或串口工具报 " + C("Could not open COMx") + " / 拒绝访问", "串口被监视器或别的程序占用", "关闭 VS Code 里的 ESP-IDF 监视器终端和串口助手后重试"],
    ["烧录找不到 COM 口，或口号变了", "CH340 换了 USB 口后 Windows 分配了新口号", "在设备管理器“端口”里看 USB-SERIAL CH340 的口号，用新口号烧录"],
    ["运行电脑端程序报 " + C("No module named 'bleak'"), "用了没装 bleak 的 Python", "在 ESP-IDF 终端里运行，或执行 " + C("python -m pip install bleak")],
    ["长按录音被拒绝 BUSY", "有录音还没传给电脑（CLIP_PENDING），或刚交付的录音存储还在回收", "运行电脑端程序把录音传走；刚上电时等几秒"],
    ["下发留言一直等待“挂坠忙”", "挂坠有录音待上传或正在录音（上行优先）", "等录音上传完成，程序会自动重试"],
    ["下发被拒绝 NO_SPACE", "播放列表满了（约 45 秒或 8 条），挂坠不会自动删除", "先在挂坠上播完几条，或运行 " + C("--delete ID") + " / " + C("--clear-list")],
    ["短按只响“叮”一声，不播放留言", "短按播放为 OFF，或没有留言", "运行 " + C("--play-mode on") + "；用 " + C("tone 2000") + " 生成测试留言"],
    ["电池一直显示 unknown", "P3 跳线帽不在 1-2 脚", "把跳线帽插到 P3 的 1-2 脚"],
    ["升级固件后录音上传 CRC 失败或数据异常", "从 0.1 版固件升级时没有清 NVS，旧索引指向旧分区", "串口 " + C("reset") + "，或按 README 先清 NVS 区再烧录"],
], [52 * mm, 58 * mm, W - 110 * mm]))
story.append(PageBreak())

# ---------------- 7 记录表 ----------------
story += [P("7  测试记录表", "h1")]
story.append(table([
    ["项目", "填写"],
    ["测试日期", ""], ["测试人", ""], ["固件版本 / 提交号", "0.2.0 / "],
    ["开发板编号 / 设备名", "LuckyLink-"], ["电脑与系统", ""],
], [50 * mm, W - 50 * mm]))
story.append(Spacer(1, 10))
story.append(table([["编号", "测试项", "结果（通过 / 不通过 / 跳过）", "问题描述"]] +
                   [[c[0], c[1], "", ""] for c in CASES],
                   [14 * mm, 62 * mm, 40 * mm, W - 116 * mm]))
story += [Spacer(1, 12), P("结论：□ 全部通过　□ 有问题待修复（见问题描述）　　　　签字：____________", "body")]


def on_page(canvas, doc):
    canvas.saveState()
    if doc.page > 1:
        canvas.setFont("YaHei", 8)
        canvas.setFillColor(MUTED)
        canvas.drawString(20 * mm, 12 * mm, "LuckyLink 开发板功能测试手册 · 固件 0.2.0")
        canvas.drawRightString(A4[0] - 20 * mm, 12 * mm, f"第 {doc.page} 页")
        canvas.setStrokeColor(LINE)
        canvas.line(20 * mm, 16 * mm, A4[0] - 20 * mm, 16 * mm)
    canvas.restoreState()


doc = BaseDocTemplate(OUT, pagesize=A4, leftMargin=20 * mm, rightMargin=20 * mm, topMargin=18 * mm,
                      bottomMargin=22 * mm, title="LuckyLink 开发板功能测试手册",
                      author="LuckyLink 课设组", subject="固件 0.2.0 功能测试")
frame = Frame(doc.leftMargin, doc.bottomMargin, doc.width, doc.height, id="main")
doc.addPageTemplates([PageTemplate(id="all", frames=[frame], onPage=on_page)])
doc.build(story)
print("ok", OUT)
