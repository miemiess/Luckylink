"""单台挂坠的连接生命周期与音频并发门控。"""
import asyncio
import time
from contextlib import asynccontextmanager, suppress
from datetime import datetime

from . import ble
from .protocol import main_state_name, parse_device_profile, status_name
from .session import Session
from .storage import RECEIVING, SENDING


def describe(exc):
    if isinstance(exc, BaseExceptionGroup):
        return "；".join(describe(e) for e in exc.exceptions)
    return str(exc) or type(exc).__name__


def format_battery(battery, with_state=True):
    """格式化最近一次 READ_BATTERY 读数；未读过或 0 mV 时不显示 0 V。"""
    if not battery:
        return "未读取"
    status = battery.get("status")
    mv = battery.get("mv") or 0
    read_at = battery.get("read_at")
    stamp = datetime.fromtimestamp(read_at).strftime("%H:%M:%S") if read_at else ""
    state = battery.get("main_state") or ""
    if status == 0 and mv > 0:
        tail = f"{stamp} 读取" if stamp else "已读取"
        if with_state and state and state != "—":
            tail += f" · {state}"
        return f"{mv / 1000:.2f} V（{tail}）"
    if status == 13:
        return f"不支持（UNSUPPORTED，{stamp}）" if stamp else "不支持（UNSUPPORTED）"
    if status == 10:
        extra = f" {mv} mV，" if mv else ""
        return f"读取异常（IO_ERROR，{extra}{stamp}）" if stamp else f"读取异常（IO_ERROR{extra}）"
    if status is not None and status != 0:
        return f"{status_name(status)}"
    return "未读取"


class AudioGate:
    """限制同时进行音频传输（上行下载 / 下行发送）的设备数，小命令不受此限制。"""

    def __init__(self, limit=2):
        self.limit = max(1, int(limit))
        self.active = 0
        self.cond = asyncio.Condition()

    async def set_limit(self, limit):
        async with self.cond:
            self.limit = max(1, int(limit))
            self.cond.notify_all()

    @asynccontextmanager
    async def acquire(self, on_wait=None):
        waiting = False
        async with self.cond:
            while self.active >= self.limit:
                if not waiting and on_wait:
                    waiting = True
                    on_wait(True)
                await self.cond.wait()
            if waiting and on_wait:
                on_wait(False)
            self.active += 1
        try:
            yield
        finally:
            async with self.cond:
                self.active -= 1
                self.cond.notify_all()


class DeviceConnection:
    """一台挂坠的独立连接、会话、状态缓存与自动重连监督器。"""
    BACKOFF = (2, 5, 10, 30)

    def __init__(self, worker, address, name="LuckyLink", device_id=None, ble_device=None, phase="已断开"):
        self.worker = worker
        self.address = address
        self.device_id = device_id
        self.key = device_id or address
        self.name = name or "LuckyLink"
        self.ble_device = ble_device or address
        self.phase = phase
        self.session: Session | None = None
        self.task: asyncio.Task | None = None
        self.manual_disconnect = False
        self.mtu = None
        self.status = {}
        self.battery = {}
        self.drops = 0
        self._load_cached_battery()

    def _load_cached_battery(self):
        if not self.device_id:
            return
        dev = self.worker.db.device(self.device_id)
        if dev and dev.get("last_battery_at") is not None:
            self.battery = dict(
                ok=dev.get("last_battery_status") == 0,
                status=dev.get("last_battery_status"),
                mv=dev.get("last_battery_mv") or 0,
                main_state=dev.get("last_battery_state") or "—",
                read_at=dev.get("last_battery_at"),
            )

    @property
    def short_id(self):
        if self.device_id:
            return self.device_id[-4:].upper()
        cleaned = self.address.replace(":", "").replace("-", "")
        return cleaned[-4:].upper() if cleaned else "----"

    @property
    def tag(self):
        return f"[{self.short_id}]"

    @property
    def ready(self):
        return bool(self.session and self.session.synced)

    @property
    def is_active(self):
        return self.phase in ("连接中", "配对中", "同步中", "就绪", "重连中")

    def log(self, text, raw=False):
        self.worker.log(text, raw=raw, key=self.key, prefix=self.tag)

    def raw(self, direction, data, parsed):
        self.worker.raw(direction, data, parsed, key=self.key, prefix=self.tag)

    def set_phase(self, phase):
        if self.phase != phase:
            self.phase = phase
            self.worker.changed(self.key)

    def start(self):
        if self.task and not self.task.done():
            return
        self.manual_disconnect = False
        self.drops = 0
        self.set_phase("连接中")
        self.task = asyncio.create_task(self.supervise(), name=f"conn-{self.short_id}")

    async def stop(self, manual=True):
        self.manual_disconnect = manual
        task, self.task = self.task, None
        if task:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
        self.session = None
        self.mtu = None
        self.status = {}
        self.set_phase("已断开")

    def apply_settings(self):
        if self.session:
            self.session.window = self.worker.window
            self.session.loss = self.worker.loss.copy()

    async def read_battery(self):
        if not self.ready:
            raise ValueError(f"{self.name} 尚未就绪")
        result = await self.session.read_battery()
        self.battery = dict(result)
        self.worker.changed(self.key)
        return result

    async def battery_poll_loop(self, session):
        last_read = 0.0
        while True:
            await asyncio.sleep(1.0)
            interval = self.worker.battery_poll_s
            if interval < 30:
                continue
            now = time.monotonic()
            if now - last_read < interval:
                continue
            if not session.is_idle:
                continue
            last_read = now
            try:
                res = await self.read_battery()
                if res["ok"]:
                    self.log(f"定时读取电压 · {res['mv']} mV（{res['mv']/1000:.2f} V，{res['main_state']}）")
                else:
                    self.log(f"定时读取电压失败 · {res['status_text']}")
            except Exception as exc:
                self.log(f"定时读取电压中断 · {describe(exc)}")

    async def supervise(self):
        backoff_idx = 0
        try:
            while not self.manual_disconnect:
                started = time.monotonic()
                disconnected = asyncio.Event()
                transport = ble.BleTransport(self.ble_device, disconnected)
                if hasattr(transport, "on_phase"):
                    transport.on_phase = self.set_phase
                tasks = []
                try:
                    # Windows WinRT 并发 connect/pair 容易失败，串行化连接与读 INFO 阶段
                    async with self.worker.ble_lock:
                        self.set_phase("连接中")
                        info = await transport.info(self.worker.version)
                    if self.device_id is not None and info["device_id"] != self.device_id:
                        raise ValueError("此地址的设备身份已改变，请重新扫描并核对设备")
                    self.worker.bind_device_id(self, info)
                    if self.name == "LuckyLink":
                        self.name = "LuckyLink-" + self.device_id[-4:].upper()
                    self.worker.db.register(info, self.address, self.name)
                    self.mtu = getattr(transport, "mtu", None)
                    self.worker.changed(self.key)

                    def handle_factory_reset():
                        self.manual_disconnect = True
                        self.worker.problem.emit(
                            self.key,
                            f"{self.tag} {self.name} 已恢复出厂，请点「删配对」（或在 Windows 蓝牙设置中删除旧配对），"
                            "确认蓝灯闪烁后在 120 秒内重新连接",
                        )

                    s = Session(
                        transport, self.worker.db, self.device_id, self.worker.version,
                        self.log, self.raw, lambda: self.worker.changed(self.key),
                        lambda: self.set_phase("就绪"), audio_gate=self.worker.audio_gate,
                        on_factory_reset=handle_factory_reset,
                        on_error=lambda text: self.worker.problem.emit(self.key, f"{self.tag} {text}"),
                    )
                    s.window, s.loss = self.worker.window, self.worker.loss.copy()
                    s.info = dict(info, name=self.name, address=self.address)
                    if self.worker.ptest_key == self.key and self.worker.ptest_device:
                        s.test_mode, s.on_test = True, self.worker.ptest_device.feed
                    self.session = s
                    self.set_phase("同步中")
                    tasks = [
                        asyncio.create_task(s.run()),
                        asyncio.create_task(disconnected.wait()),
                        asyncio.create_task(s.link.lost.wait()),
                        asyncio.create_task(self.battery_poll_loop(s)),
                    ]
                    done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
                    if tasks[0] in done:
                        tasks[0].result()
                    if tasks[3] in done:
                        tasks[3].result()
                    raise ConnectionError(s.link.reason)
                except asyncio.CancelledError:
                    raise
                except ValueError as exc:
                    self.worker.problem.emit(self.key, f"{self.tag} 连接失败 · {exc}")
                    self.log(str(exc))
                    return
                except Exception as exc:
                    self.log(f"连接中断 · {describe(exc)}")
                    self.drops = self.drops + 1 if time.monotonic() - started < 5 else 0
                    if self.drops == 2:
                        self.worker.problem.emit(
                            self.key,
                            f"{self.tag} {self.name} 连续快速断开，请点「删配对」（或在 Windows 蓝牙设置中删除该设备），"
                            "确认挂坠蓝灯闪烁（没闪请按一下任一按键），在 120 秒内重新连接配对",
                        )
                finally:
                    if self.session:
                        self.status = dict(self.session.status)
                        self.session.link.fail("连接已关闭")
                    for t in tasks:
                        t.cancel()
                    await asyncio.gather(*tasks, return_exceptions=True)
                    with suppress(Exception):
                        await transport.client.disconnect()
                    self.session = None
                    self.mtu = None
                    if self.manual_disconnect:
                        self.set_phase("已断开")
                if self.manual_disconnect:
                    break
                self.set_phase("重连中")
                if time.monotonic() - started > 30:
                    backoff_idx = 0
                delay = self.BACKOFF[min(backoff_idx, len(self.BACKOFF) - 1)]
                backoff_idx = min(backoff_idx + 1, len(self.BACKOFF) - 1)
                await asyncio.sleep(delay)
        finally:
            self.session = None
            if self.phase != "已断开":
                self.set_phase("已断开")

    def transfer_text(self):
        s = self.session
        if not s:
            return "—"
        if s.transfer_wait:
            return s.transfer_wait
        if (s.audio_q is not None or s._proxy_clip_id is not None) and self.device_id:
            rows = self.worker.db.rows(
                "SELECT next_offset, total_bytes FROM clip WHERE device_id=? AND state=? ORDER BY clip_id DESC LIMIT 1",
                self.device_id, RECEIVING,
            )
            if rows:
                pct = 100 * rows[0]["next_offset"] // max(1, rows[0]["total_bytes"])
                return f"下载 {pct}%"
            return "下载中"
        if s.rx_id is not None and self.device_id:
            rows = self.worker.db.rows(
                "SELECT acked_offset, total_bytes FROM message WHERE device_id=? AND msg_id=?",
                self.device_id, s.rx_id,
            )
            if rows:
                pct = 100 * rows[0]["acked_offset"] // max(1, rows[0]["total_bytes"])
                return f"发送 {pct}%"
            return "发送中"
        return "—"

    def current_status(self):
        return dict(self.session.status) if self.session else dict(self.status)

    def summary(self):
        st = self.current_status()
        dev = self.worker.db.device(self.device_id) if self.device_id else {}
        bits = st.get("bits")
        list_count = st.get("list_count")
        if list_count is None and self.device_id:
            list_count = len(self.worker.db.rows(
                "SELECT msg_id FROM playlist WHERE device_id=? AND remote_state<>0", self.device_id
            ))
        return dict(
            key=self.key,
            device_id=self.device_id or "",
            short_id=self.short_id,
            address=self.address,
            name=dev.get("name") or self.name,
            fw=dev.get("fw") or "—",
            protocol=dev.get("protocol") or 0,
            phase=self.phase,
            ready=self.ready,
            active=self.is_active,
            main_state=main_state_name(bits),
            battery=dict(self.battery),
            battery_text=format_battery(self.battery, with_state=True),
            mtu=self.mtu,
            transfer=self.transfer_text(),
            list_count=list_count if list_count is not None else "—",
        )

    def detail(self):
        s = self.session
        key = self.device_id
        dev = self.worker.db.device(key) if key else {}
        prof = parse_device_profile(s.info if s and s.info else dev)
        snap = dict(
            key=self.key,
            device_id=key or "",
            phase=self.phase,
            address=self.address,
            device=dev,
            version=self.worker.version,
            mtu=self.mtu,
            status=self.current_status(),
            battery=dict(self.battery),
            battery_text=format_battery(self.battery, with_state=True),
            ready=self.ready,
            handshake=bool(s and s.handshake_done),
            free=self.worker.db.available(key) if key and dev else (0, 0),
            is_showcase=prof.is_showcase,
            device_type=prof.label,
            device_kind=prof.kind,
            proxy_mic=prof.proxy_mic,
            show_light=dict(s.show_light) if s else {"mode": 0, "color": 0, "period": 0},
            show_loop=bool(s.show_loop) if s else False,
            show_voices=dict(s.show_voices) if s else {"enabled": False, "count": 0, "duration_s": 0.0},
        )
        for table, sort in (("hello", "received_at"), ("clip", "clip_id"),
                            ("message", "msg_id"), ("app_hello", "app_hello_id"),
                            ("playlist", "position")):
            direction = "ASC" if table == "playlist" else "DESC"
            snap[table] = (
                self.worker.db.rows(f"SELECT * FROM {table} WHERE device_id=? ORDER BY {sort} {direction}", key)
                if key else []
            )
        return snap
