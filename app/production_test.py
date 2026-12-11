"""生产测试引擎：按顺序测试挂坠的全部硬件（固件协议见 DNES3_Demo/Docs/生产测试.md）。

与界面无关：设备操作经 DeviceLink（包装当前 BLE 会话），人工确认经 Operator（由窗口实现）。
固件只回测量值，合格门限都在本文件的 LIMITS 里，改门限不用改固件。
新增一项：在 STEPS 里加一个 Step，并写一个 async 函数 (ctx) -> (结果, 测量值, 说明)。
"""
import asyncio
import csv
import random
import time
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path

from .link import Rejected
from .protocol import Kind, Op

# ---------------- 协议常量 ----------------

MODE_EXIT, MODE_ENTER, MODE_EXIT_RESET = 0, 1, 2
RESULT_NONE, RESULT_PASS, RESULT_FAIL = 0, 1, 2
KEY_HELLO, KEY_VOICE, KEY_BOOT = 1, 2, 4
KEY_NAMES = {KEY_HELLO: "按键1", KEY_VOICE: "按键2", KEY_BOOT: "BOOT"}


class Item:
    SYS_INFO, PARTITIONS, NVS, FLASH, RSSI, REC_LED, RGB = 1, 2, 3, 4, 5, 6, 7
    MIC, TONE, LOOPBACK, BATTERY, BAT_CAL, BAT_LOAD = 8, 9, 10, 11, 12, 13


ST_OK, ST_BAD_ARGUMENT, ST_BUSY, ST_CRC, ST_IO, ST_UNSUPPORTED, ST_TIMEOUT = 0, 3, 5, 9, 10, 13, 15

# 判定结果
PASS, FAIL, NA, SKIP, ERROR = "通过", "不通过", "未开启", "跳过", "错误"

# ---------------- 合格门限（初值【待实测】：先在好板上跑一遍再定）----------------

LIMITS = {
    "hw_name": "luckylink-pcb-v1",
    "mtu_min": 100,
    "flash_min": 4 * 1024 * 1024,
    "heap_min": 30_000,                 # 最小空闲堆（字节）
    "app_slot_min": 1024 * 1024,
    "data_part_min": 960_000,           # clips / inbox
    "ping_count": 20,
    "ping_avg_ms": 150,
    "rssi_min": -70,                    # dBm，1 m 内
    "key_timeout_s": 15,
    "mic_noise_db": (-95.0, -45.0),     # 安静时 RMS dBFS 范围
    "mic_dc_max": 2000,
    "mic_zero_ratio_max": 0.5,          # 零值样本比例上限（数据线断开时接近 1）
    "mic_voice_gain_db": 20.0,          # 说话时最大窗口 RMS 比底噪高
    "mic_clip_ratio_max": 0.01,
    "tones_hz": (500, 1000, 2000),
    "loopback_hz": 1000,
    "loopback_gain_db": 20.0,           # 放音时该频率比静音时高
    "loopback_min_db": -60.0,           # 放音时该频率的绝对电平下限
    "battery_tolerance_mv": 50,
    "bat_drop_max_mv": 200,
    "reset_timeout_s": 60,
}

# esp_reset_reason_t 中表示异常的复位原因
BAD_RESETS = {4: "异常重启（PANIC）", 5: "中断看门狗", 6: "任务看门狗", 7: "看门狗", 9: "掉电复位",
              14: "电源毛刺", 15: "CPU 锁死"}
RESET_NAMES = {0: "未知", 1: "上电/复位键", 2: "外部引脚", 3: "软件重启", 8: "深睡唤醒", 11: "USB",
               **BAD_RESETS}


def s32(value):
    return value - (1 << 32) if value & 0x80000000 else value


def db(value):
    return s32(value) / 100


# ---------------- 设备与操作员接口 ----------------

@dataclass
class Report:
    item: int
    status: int
    fields: dict = field(default_factory=dict)

    def f(self, index, part=0, signed=False):
        value = self.fields.get(index, (0, 0))[part]
        return s32(value) if signed else value


class DeviceError(RuntimeError):
    pass


class DeviceLink:
    """把测试命令和测试事件包装成可等待的调用。session() 返回当前已同步的会话。"""

    def __init__(self, session, reconnect=None):
        self.session = session
        self.reconnect = reconnect
        self.reports = asyncio.Queue()
        self.inputs = asyncio.Queue()

    def feed(self, e):
        if e.kind == Kind.TEST_REPORT:
            self.reports.put_nowait(e)
        elif e.kind == Kind.TEST_INPUT:
            self.inputs.put_nowait((e.obj, e.a, e.b))

    @property
    def info(self):
        return self.session().info

    @property
    def mtu(self):
        return self.session().transport.mtu

    async def command(self, op, obj=0, a=0, b=0, c=0):
        return await self.session().cmd(op, obj, a, b, c)

    async def run(self, item, a=0, b=0, c=0, timeout=10.0):
        while not self.reports.empty():
            self.reports.get_nowait()
        await self.command(Op.TEST_RUN, item, a, b, c)
        report = Report(item, ST_OK)
        async with asyncio.timeout(timeout):
            while True:
                e = await self.reports.get()
                if e.obj & 0xFF != item:
                    continue
                report.status = e.status
                report.fields[(e.obj >> 8) & 0xFF] = (e.a, e.b)
                if e.obj & 0x80000000:
                    return report

    def clear_inputs(self):
        while not self.inputs.empty():
            self.inputs.get_nowait()

    async def next_input(self):
        return await self.inputs.get()


class Operator:
    """由界面实现：显示提示并返回 (所选按钮, 输入的数值或 None)。"""

    def prompt(self, text, choices, number=None) -> asyncio.Future:
        raise NotImplementedError

    def clear(self):
        pass


# ---------------- 测试项 ----------------

@dataclass
class Step:
    title: str
    hardware: str
    mode: str           # 自动 / 半自动 / 人工
    run: object


class Context:
    def __init__(self, device, operator, log):
        self.device, self.operator, self.log = device, operator, log
        self.noise_db = None        # 麦克风底噪，供“有声”一项比较

    async def ask(self, text, choices=(PASS, FAIL, "重测"), number=None):
        return await self.operator.prompt(text, tuple(choices), number)

    async def confirm(self, text, action):
        """先执行 action（可重复），再请操作员判定。"""
        while True:
            await action()
            choice, _ = await self.ask(text)
            if choice != "重测":
                return choice

    async def run(self, item, a=0, b=0, c=0, timeout=10.0):
        report = await self.device.run(item, a, b, c, timeout)
        if report.status == ST_TIMEOUT:
            raise DeviceError("测试项被中止")
        return report


def status_fail(report, what=""):
    names = {ST_IO: "硬件读写失败", ST_CRC: "数据校验不一致", ST_BUSY: "设备忙",
             ST_UNSUPPORTED: "不支持", ST_BAD_ARGUMENT: "参数无效"}
    return FAIL, "", f"{what}{names.get(report.status, f'状态 {report.status}')}"


def judge(problems):
    return (FAIL, "；".join(problems)) if problems else (PASS, "")


async def step_handshake(ctx):
    info, mtu = ctx.device.info, ctx.device.mtu
    problems = []
    if info.get("protocol") != 2:
        problems.append(f"协议 {info.get('protocol')}")
    if info.get("hw") not in (None, LIMITS["hw_name"]):
        problems.append(f"硬件型号 {info.get('hw')}")
    if mtu < LIMITS["mtu_min"]:
        problems.append(f"MTU {mtu} < {LIMITS['mtu_min']}")
    verdict, note = judge(problems)
    return verdict, f"固件 {info.get('fw', '—')} · 协议 v{info.get('protocol')} · MTU {mtu}", note


async def step_sys_info(ctx):
    r = await ctx.run(Item.SYS_INFO)
    flash, rev = r.f(0), r.f(0, 1)
    reason, uptime = r.f(1), r.f(1, 1)
    heap, heap_min = r.f(2), r.f(2, 1)
    last, last_mask, last_time = r.f(3), r.f(3, 1), r.f(4)
    problems = []
    if flash < LIMITS["flash_min"]:
        problems.append(f"Flash {flash >> 20} MB")
    if heap_min < LIMITS["heap_min"]:
        problems.append(f"最小空闲堆 {heap_min} B")
    if reason in BAD_RESETS:
        problems.append(f"上次复位原因：{BAD_RESETS[reason]}")
    verdict, note = judge(problems)
    history = {1: "上次测试：通过", 2: f"上次测试：不通过（位图 0x{last_mask:x}）"}.get(last, "首次测试")
    if last and last_time:
        history += f"，{datetime.fromtimestamp(last_time):%Y-%m-%d %H:%M}"
    value = (f"Flash {flash >> 20} MB · 芯片 v{(rev & 0xFFFF) // 100}.{(rev & 0xFFFF) % 100} · "
             f"复位 {RESET_NAMES.get(reason, reason)} · 运行 {uptime // 1000} s · 堆 {heap // 1024}/{heap_min // 1024} KB")
    return verdict, value, "；".join(filter(None, [note, history]))


async def step_partitions(ctx):
    r = await ctx.run(Item.PARTITIONS)
    if r.status != ST_OK:
        return status_fail(r, "分区缺失：")
    flags = r.f(0, 1)
    run_addr, run_size, tgt_addr, tgt_size = r.f(1), r.f(1, 1), r.f(2), r.f(2, 1)
    clips, inbox = r.f(3), r.f(3, 1)
    problems = []
    if min(run_size, tgt_size) < LIMITS["app_slot_min"]:
        problems.append("OTA 槽不足 1 MB")
    if min(clips, inbox) < LIMITS["data_part_min"]:
        problems.append("录音或收件箱分区不足")
    verdict, note = judge(problems)
    extra = "；当前固件待确认（OTA 后首次启动）" if flags & 1 else ""
    value = (f"运行槽 0x{run_addr:x}/{run_size // 1024} KB · 备用槽 0x{tgt_addr:x}/{tgt_size // 1024} KB · "
             f"clips {clips // 1024} KB · inbox {inbox // 1024} KB")
    return verdict, value, note + extra


async def step_nvs(ctx):
    r = await ctx.run(Item.NVS)
    if r.status != ST_OK:
        return status_fail(r)
    return PASS, f"32 字节写读一致 · {r.f(0, 1) / 1000:.1f} ms", ""


async def step_flash(ctx):
    r = await ctx.run(Item.FLASH, timeout=25)
    if r.status == ST_BUSY:
        return FAIL, "", "录音槽正在后台擦除，稍后重测"
    if r.status != ST_OK:
        return status_fail(r, f"偏移 0x{r.f(0):x}：")
    return (PASS, f"偏移 0x{r.f(0):x} · 擦 {r.f(1) / 1000:.1f} ms · 写 {r.f(1, 1) / 1000:.1f} ms · "
            f"读 {r.f(2) / 1000:.1f} ms", "")


async def step_ping(ctx):
    times = []
    for _ in range(LIMITS["ping_count"]):
        nonce = random.randrange(1, 2**32)
        start = time.perf_counter()
        await ctx.device.command(Op.PING, a=nonce)
        times.append((time.perf_counter() - start) * 1000)
    avg, worst = sum(times) / len(times), max(times)
    verdict, note = judge([f"平均 {avg:.0f} ms 超过 {LIMITS['ping_avg_ms']} ms"]
                          if avg > LIMITS["ping_avg_ms"] else [])
    return verdict, f"{len(times)} 次无丢包 · 平均 {avg:.0f} ms · 最大 {worst:.0f} ms", note


async def step_rssi(ctx):
    r = await ctx.run(Item.RSSI)
    if r.status != ST_OK:
        return status_fail(r)
    rssi = r.f(0, signed=True)
    verdict, note = judge([f"低于 {LIMITS['rssi_min']} dBm（检查天线）"] if rssi < LIMITS["rssi_min"] else [])
    return verdict, f"{rssi} dBm", note


async def step_rec_led(ctx):
    choice = await ctx.confirm("看录音灯（红色小灯）：是否 常亮约 2 秒 → 熄灭 → 闪 3 次？",
                               lambda: ctx.run(Item.REC_LED, 2, timeout=10))
    return choice, "亮 2 s → 灭 → 闪 3 次", ""


async def step_rgb(ctx):
    async def show():
        for color in (0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF):
            await ctx.run(Item.RGB, color, 1000)
    choice = await ctx.confirm("看中央 RGB 灯：是否依次为 红 → 绿 → 蓝 → 白？", show)
    note = "红绿对调时改固件 BOARD_RGB_ORDER_GRB" if choice == FAIL else ""
    return choice, "红 · 绿 · 蓝 · 白 各 1 秒", note


async def step_rainbow(ctx):
    await ctx.device.command(Op.RGB_TEST, a=1, b=3000)
    try:
        choice, _ = await ctx.ask("看中央 RGB 灯：彩虹是否依次 红→黄→绿→青→蓝→品红 循环，无乱色闪烁？")
        while choice == "重测":
            choice, _ = await ctx.ask("继续观察彩虹，确认结果：")
    finally:
        await ctx.device.command(Op.RGB_TEST, a=0)
    return choice, "一圈 3 秒", ""


async def wait_keys(ctx, want, text, hold_s=0):
    """提示操作员按键，等到 want 中的键全部按下再全部松开。"""
    ctx.device.clear_inputs()
    skip = ctx.operator.prompt(text, (SKIP,))
    seen, edges, wrong, held_at = 0, 0, 0, None
    deadline = time.monotonic() + LIMITS["key_timeout_s"] + hold_s
    try:
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                return FAIL, "", f"{LIMITS['key_timeout_s']} 秒内没有完成按键"
            get = asyncio.ensure_future(ctx.device.next_input())
            done, _ = await asyncio.wait({get, skip}, timeout=left, return_when=asyncio.FIRST_COMPLETED)
            if skip in done:
                get.cancel()
                return SKIP, "", "操作员跳过"
            if get not in done:
                get.cancel()
                continue
            pressed, changed, raw = get.result()
            edges += raw
            wrong |= pressed & ~want
            seen |= pressed & want
            if pressed & want == want and held_at is None:
                held_at = time.monotonic()
            if seen == want and pressed == 0:
                held = time.monotonic() - held_at if held_at else 0
                if wrong:
                    names = "、".join(n for b, n in KEY_NAMES.items() if wrong & b)
                    return FAIL, "", f"误按或串键：{names}"
                if hold_s and held < hold_s * 0.8:
                    return FAIL, "", f"同时按住只有 {held:.1f} 秒"
                note = f"原始跳变 {edges} 次（抖动参考）"
                return PASS, f"按下并松开{'，同时按住 %.1f 秒' % held if hold_s else ''}", note
    finally:
        if not skip.done():
            skip.cancel()
        ctx.operator.clear()


def key_step(want, text, hold_s=0):
    async def run(ctx):
        return await wait_keys(ctx, want, text, hold_s)
    return run


def mic_summary(r):
    rms, peak, dc, clipped = r.f(0, signed=True) / 100, r.f(0, 1), r.f(1, signed=True), r.f(1, 1)
    zeros, total, win, overflow = r.f(2), r.f(2, 1), r.f(3, signed=True) / 100, r.f(3, 1)
    return rms, peak, dc, clipped, zeros, max(total, 1), win, overflow


async def step_mic_noise(ctx):
    _, _ = await ctx.ask("保持周围安静，然后点“开始”采集 1 秒底噪。", ("开始",))
    r = await ctx.run(Item.MIC, 1000)
    if r.status != ST_OK:
        return status_fail(r)
    rms, peak, dc, clipped, zeros, total, _, overflow = mic_summary(r)
    lo, hi = LIMITS["mic_noise_db"]
    problems = []
    if zeros / total > LIMITS["mic_zero_ratio_max"] or peak == 0:
        problems.append("数据几乎全为 0（检查麦克风 SD/时钟线）")
    if not lo <= rms <= hi:
        problems.append(f"底噪 {rms:.1f} dBFS 不在 {lo}～{hi}")
    if abs(dc) > LIMITS["mic_dc_max"]:
        problems.append(f"直流偏移 {dc}")
    if overflow:
        problems.append("DMA 溢出")
    ctx.noise_db = rms
    verdict, note = judge(problems)
    return verdict, f"底噪 {rms:.1f} dBFS · 峰值 {peak} · 直流 {dc} · 零值 {100 * zeros / total:.0f}%", note


async def step_mic_voice(ctx):
    await ctx.ask("下一步采集 3 秒：点“开始”后立即对着麦克风说话或拍手。", ("开始",))
    r = await ctx.run(Item.MIC, 3000)
    if r.status != ST_OK:
        return status_fail(r)
    rms, peak, _, clipped, _, total, win, _ = mic_summary(r)
    noise = ctx.noise_db if ctx.noise_db is not None else LIMITS["mic_noise_db"][1]
    problems = []
    if win - noise < LIMITS["mic_voice_gain_db"]:
        problems.append(f"声音只比底噪高 {win - noise:.1f} dB")
    if clipped / total > LIMITS["mic_clip_ratio_max"]:
        problems.append(f"削顶 {100 * clipped / total:.1f}%")
    verdict, note = judge(problems)
    return verdict, f"最大 {win:.1f} dBFS（底噪 {noise:.1f}）· 峰值 {peak} · 削顶 {clipped}", note


async def step_tones(ctx):
    async def play():
        for hz in LIMITS["tones_hz"]:
            r = await ctx.run(Item.TONE, hz, 1000, 0, timeout=6)
            if r.status != ST_OK:
                raise DeviceError(f"{hz} Hz 放音失败（状态 {r.status}）")
    choice = await ctx.confirm("听喇叭：是否听到三个由低到高的音，且没有破音？", play)
    return choice, " / ".join(f"{hz} Hz" for hz in LIMITS["tones_hz"]), ""


async def step_loopback(ctx):
    r = await ctx.run(Item.LOOPBACK, LIMITS["loopback_hz"], 1000, timeout=10)
    if r.status != ST_OK:
        return status_fail(r)
    off, on = r.f(0, signed=True) / 100, r.f(0, 1, signed=True) / 100
    problems = []
    if on - off < LIMITS["loopback_gain_db"]:
        problems.append(f"放音只比静音高 {on - off:.1f} dB")
    if on < LIMITS["loopback_min_db"]:
        problems.append(f"放音时电平 {on:.1f} dBFS 过低")
    verdict, note = judge(problems)
    return verdict, f"{LIMITS['loopback_hz']} Hz：静音 {off:.1f} → 放音 {on:.1f} dBFS", note


async def step_idle_noise(ctx):
    choice, _ = await ctx.ask("贴近喇叭听 5 秒：不放音时是否没有底噪、嘀嗒声？")
    while choice == "重测":
        choice, _ = await ctx.ask("再听一次，确认结果：")
    return choice, "", ""


async def step_battery(ctx):
    r = await ctx.run(Item.BATTERY)
    if r.status == ST_UNSUPPORTED:
        return NA, "", "固件未开启电压读取（BOARD_BAT_ENABLED = 0）"
    if r.status != ST_OK:
        return status_fail(r)
    mv = r.f(0, 1)
    choice, ref = await ctx.ask(f"挂坠读数 {mv} mV。用万用表测 BAT 电压后输入：",
                                ("比对", "比对并校准", SKIP), number=mv)
    if choice == SKIP or not ref:
        return SKIP, f"挂坠 {mv} mV", "未比对万用表"
    if choice == "比对并校准":
        cal = await ctx.run(Item.BAT_CAL, ref)
        if cal.status != ST_OK:
            return status_fail(cal, "校准失败：")
        r = await ctx.run(Item.BATTERY)
        mv = r.f(0, 1)
    diff = mv - ref
    verdict, note = judge([f"相差 {diff:+d} mV"] if abs(diff) >= LIMITS["battery_tolerance_mv"] else [])
    cal_text = f" · 增益 {r.f(1) / 10000:.4f} 偏移 {r.f(1, 1, signed=True):+d} mV" if r.f(2) else " · 未校准"
    return verdict, f"挂坠 {mv} mV · 万用表 {ref} mV（{diff:+d}）{cal_text}", note


async def step_bat_load(ctx):
    r = await ctx.run(Item.BAT_LOAD, 2000, timeout=10)
    if r.status == ST_UNSUPPORTED:
        return NA, "", "固件未开启电压读取"
    if r.status != ST_OK:
        return status_fail(r)
    idle, loaded = r.f(0), r.f(0, 1)
    drop = idle - loaded
    verdict, note = judge([f"压降 {drop} mV 超过 {LIMITS['bat_drop_max_mv']} mV"]
                          if drop > LIMITS["bat_drop_max_mv"] else [])
    return verdict, f"空载 {idle} mV → 放音 {loaded} mV（压降 {drop} mV）", note


async def step_reset_key(ctx):
    if ctx.device.reconnect is None:
        return SKIP, "", "当前环境不支持重连"
    skip = ctx.operator.prompt("按一下复位键（SW2），挂坠会重启并自动重连。", (SKIP,))
    waiting = asyncio.ensure_future(ctx.device.reconnect(LIMITS["reset_timeout_s"]))
    try:
        done, _ = await asyncio.wait({waiting, skip}, return_when=asyncio.FIRST_COMPLETED)
        if skip in done:
            return SKIP, "", "操作员跳过"
        waiting.result()
    except TimeoutError:
        return FAIL, "", f"{LIMITS['reset_timeout_s']} 秒内没有重启并重连"
    finally:
        waiting.cancel()
        if not skip.done():
            skip.cancel()
        ctx.operator.clear()
    await ctx.device.command(Op.TEST_MODE, a=MODE_ENTER)
    r = await ctx.run(Item.SYS_INFO)
    reason, uptime = r.f(1), r.f(1, 1)
    verdict, note = judge([] if reason in (1, 2) else [f"复位原因 {RESET_NAMES.get(reason, reason)}"])
    return verdict, f"已重连 · 复位原因 {RESET_NAMES.get(reason, reason)} · 运行 {uptime // 1000} s", note


STEPS = (
    Step("连接与握手", "BLE", "自动", step_handshake),
    Step("系统信息", "ESP32-S3", "自动", step_sys_info),
    Step("分区与 OTA 槽", "Flash", "自动", step_partitions),
    Step("NVS 读写", "Flash", "自动", step_nvs),
    Step("Flash 擦写", "Flash（clips 末扇区）", "自动", step_flash),
    Step("BLE 时延", "射频", "自动", step_ping),
    Step("BLE 信号", "天线", "自动", step_rssi),
    Step("录音灯 LED3", "GPIO48", "人工", step_rec_led),
    Step("RGB 纯色", "WS2812 GPIO47", "人工", step_rgb),
    Step("RGB 彩虹", "WS2812 GPIO47", "人工", step_rainbow),
    Step("按键1（SW5）", "GPIO17", "半自动", key_step(KEY_HELLO, "按下并松开 按键1（SW5）")),
    Step("按键2（SW4）", "GPIO18", "半自动", key_step(KEY_VOICE, "按下并松开 按键2（SW4）")),
    Step("双键同按", "GPIO17/18", "半自动",
         key_step(KEY_HELLO | KEY_VOICE, "同时按住 按键1 和 按键2 约 2 秒后松开", hold_s=2)),
    Step("BOOT 键（SW1）", "GPIO0", "半自动", key_step(KEY_BOOT, "按下并松开 BOOT 键（SW1）")),
    Step("麦克风底噪", "ICS-43434 I2S0", "自动", step_mic_noise),
    Step("麦克风有声", "ICS-43434 I2S0", "半自动", step_mic_voice),
    Step("喇叭单音", "MAX98357A I2S1", "人工", step_tones),
    Step("声学回环", "喇叭 → 麦克风", "自动", step_loopback),
    Step("空闲杂音", "功放", "人工", step_idle_noise),
    Step("电池电压", "ADC1_CH0 GPIO1", "半自动", step_battery),
    Step("带载压降", "电池 / IP5306", "自动", step_bat_load),
    Step("复位键（SW2）", "EN", "半自动", step_reset_key),
)


@dataclass
class StepResult:
    state: str = ""
    value: str = ""
    note: str = ""


class Runner:
    """顺序执行测试项。emit(dict) 把进度交给界面；结果保留在 results 里，可只重测部分项。"""

    def __init__(self, device, operator, emit, log):
        self.ctx = Context(device, operator, log)
        self.device, self.operator, self.emit, self.log = device, operator, emit, log
        self.results = {}
        self.started = None
        self.stop_requested = False

    def failed_mask(self):
        mask = 0
        for index, result in self.results.items():
            if result.state in (FAIL, ERROR):
                mask |= 1 << index
        return mask

    def overall(self):
        states = [r.state for r in self.results.values()]
        if any(s in (FAIL, ERROR) for s in states):
            return FAIL
        return PASS if states else ""

    async def enter(self):
        await self.device.command(Op.TEST_MODE, a=MODE_ENTER)

    async def execute(self, indices):
        self.started = self.started or datetime.now()
        self.stop_requested = False
        await self.enter()
        for index in indices:
            if self.stop_requested:
                break
            step = STEPS[index]
            self.emit(dict(type="step", index=index, state="进行中", value="", note=""))
            try:
                state, value, note = await step.run(self.ctx)
            except (DeviceError, Rejected, TimeoutError) as exc:
                state, value, note = ERROR, "", str(exc) or "等待挂坠回应超时"
            except Exception as exc:
                # 连接中断等：记下这一项并停止本轮（挂坠断线后已自动退出测试模式）
                self.results[index] = StepResult(ERROR, "", str(exc) or type(exc).__name__)
                self.emit(dict(type="step", index=index, state=ERROR, value="", note=str(exc)))
                raise
            result = self.results[index] = StepResult(state, value, note)
            self.log(f"生产测试 · {index:02d} {step.title} · {state} · {value} {note}".rstrip())
            self.emit(dict(type="step", index=index, state=state, value=value, note=note))

    async def finish(self, reset):
        """退出测试模式并把结果写进挂坠；reset=True 时挂坠随后恢复出厂并深睡（任一键唤醒，出货装箱用）。"""
        overall = self.overall()
        code = {PASS: RESULT_PASS, FAIL: RESULT_FAIL}.get(overall, RESULT_NONE)
        await self.device.command(Op.TEST_MODE, int(time.time()), MODE_EXIT_RESET if reset else MODE_EXIT,
                                  code, self.failed_mask() & 0xFFFFFFFF)
        return overall

    def save(self, folder: Path, info, overall, reset):
        folder.mkdir(parents=True, exist_ok=True)
        stamp = datetime.now()
        path = folder / f"{info.get('device_id', 'unknown')}_{stamp:%Y%m%d_%H%M%S}.csv"
        with path.open("w", newline="", encoding="utf-8-sig") as handle:
            writer = csv.writer(handle)
            writer.writerow(["设备", info.get("name", ""), "ID", info.get("device_id", "")])
            writer.writerow(["固件", info.get("fw", ""), "硬件", info.get("hw", "")])
            writer.writerow(["开始", f"{self.started or stamp:%Y-%m-%d %H:%M:%S}",
                             "结束", f"{stamp:%Y-%m-%d %H:%M:%S}"])
            writer.writerow(["总结果", overall or "未完成", "恢复出厂", "是" if reset else "否"])
            writer.writerow([])
            writer.writerow(["序号", "测试项", "硬件", "方式", "结果", "测量值", "说明"])
            for index, step in enumerate(STEPS):
                r = self.results.get(index, StepResult("未测"))
                writer.writerow([index, step.title, step.hardware, step.mode, r.state, r.value, r.note])
        return path
