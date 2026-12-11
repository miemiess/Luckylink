import asyncio
import concurrent.futures
import threading
import time
from collections import deque
from contextlib import suppress
from datetime import datetime
from pathlib import Path

from bleak import BleakClient
from PySide6.QtCore import QObject, Signal

from . import ble
from . import production_test as pt
from .audio import Recorder, import_wav
from .connection import AudioGate, DeviceConnection, describe, format_battery
from .link import Rejected
from .protocol import (
    RGB_DEFAULT_MS, RGB_PERIOD_MS, SHOW_PERIOD_MS, Op, decode_show_light,
    decode_show_voices, main_state_name, parse_device_profile, status_name,
)
from .storage import CANCELLED, DELETED, FAILED, QUEUED, SENDING, Store


class Worker(QObject):
    devices_snapshot = Signal(list)           # 全部设备摘要列表
    device_detail = Signal(str, dict)         # (key, 当前设备详情快照)
    all_details = Signal(dict)                # {key: detail} 供展会双手机同时实时刷新
    lines = Signal(list)                      # [(key, prefix, raw, text), ...]
    problem = Signal(str, str)                # (key, 错误或警告说明)
    recording = Signal(bool, list)            # (是否正在录音, 目标设备键列表)
    tested = Signal(str, str, bool, str)      # (key, 功能测试名, 是否成功, 结果说明)
    battery_batch = Signal(list)              # 批量读取电压汇总列表
    batch_result = Signal(str, list)          # (操作标题, 逐台结果列表)
    ptest = Signal(str, dict)                 # (key, 生产测试事件)
    scanning_changed = Signal(bool)           # 是否正在扫描

    def __init__(self, root):
        super().__init__()
        self.root = root
        self.started = threading.Event()
        self.thread = threading.Thread(target=self._run, name="LuckyLink BLE", daemon=True)
        self.thread.start()
        self.started.wait()
        if getattr(self, "startup_error", None):
            raise RuntimeError(f"本地数据库打开失败：{self.startup_error}")

    def _run(self):
        self.loop = asyncio.new_event_loop()
        asyncio.set_event_loop(self.loop)
        try:
            self.db = Store(self.root)
            self.conns: dict[str, DeviceConnection] = {}
            for row in self.db.rows("SELECT * FROM device ORDER BY last_seen DESC"):
                conn = DeviceConnection(
                    self, row["address"] or row["device_id"],
                    name=row["name"], device_id=row["device_id"], phase="已断开",
                )
                self.conns[conn.key] = conn
            self.current_key = next(iter(self.conns), None)
            self.version, self.window = 2, 8
            self.loss = {"up": 0, "down": 0}
            self.max_connections = 5
            self.max_audio = 2
            self.battery_poll_s = 0  # 0=关闭，否则 >= 30 秒
            self.raw_enabled = False
            self.exhibition_active = False
            self.scanning = False
            self.ble_lock = asyncio.Lock()
            self.audio_gate = AudioGate(self.max_audio)
            self.recorder = self.record_timer = None
            self.record_keys = []
            self.pending_logs = deque(maxlen=4000)
            self.dirty = True
            self.ptest_key = self.ptest_device = self.ptest_runner = self.ptest_task = self.ptest_prompt = None
            self.loop.create_task(self.publish_loop())
        except Exception as exc:
            self.startup_error = exc
            self.started.set()
            self.loop.close()
            return
        self.started.set()
        try:
            self.loop.run_forever()
        finally:
            pending = asyncio.all_tasks(self.loop)
            for task in pending:
                task.cancel()
            self.loop.run_until_complete(asyncio.gather(*pending, return_exceptions=True))
            self.loop.run_until_complete(self.loop.shutdown_default_executor())
            self.db.db.close()
            self.loop.close()

    def call(self, action, *args):
        future = asyncio.run_coroutine_threadsafe(self.action(action, *args), self.loop)
        def report(done):
            try:
                done.result()
            except concurrent.futures.CancelledError:
                pass
            except Exception as exc:
                self.problem.emit(self.current_key or "", f"操作失败 · {describe(exc)}")
        future.add_done_callback(report)
        return future

    def changed(self, key=None):
        self.dirty = True

    def log(self, text, raw=False, key="", prefix="[全局]"):
        stamp = datetime.now().strftime("%H:%M:%S.%f")[:-3]
        self.pending_logs.append((key, prefix, raw, f"{stamp}  {prefix}  {text}"))

    def raw(self, direction, data, parsed, key="", prefix="[全局]"):
        if self.raw_enabled:
            self.log(f"{direction}  {data.hex(' ')}  ·  {parsed}", raw=True, key=key, prefix=prefix)

    def bind_device_id(self, conn: DeviceConnection, info: dict):
        """读到 INFO 后，将连接键从临时 address 绑定到唯一 device_id；阻止同 device_id 双连接。"""
        new_id = info["device_id"]
        old_key = conn.key
        existing = self.conns.get(new_id)
        if existing is not None and existing is not conn:
            if existing.is_active:
                raise ValueError(f"设备 {new_id[-4:].upper()} 已有活跃连接，已阻止重复连接")
            if not conn.battery and existing.battery:
                conn.battery = dict(existing.battery)
            self.conns.pop(new_id, None)
        conn.device_id = new_id
        conn.key = new_id
        if not conn.battery:
            conn._load_cached_battery()
        if old_key != new_id:
            self.conns.pop(old_key, None)
            self.conns[new_id] = conn
            if self.current_key == old_key:
                self.current_key = new_id
            if self.ptest_key == old_key:
                self.ptest_key = new_id
            self.record_keys = [new_id if k == old_key else k for k in self.record_keys]
        else:
            self.conns[new_id] = conn

    def get_conn(self, key=None) -> DeviceConnection | None:
        target = key if key is not None else self.current_key
        if target in self.conns:
            return self.conns[target]
        if target:
            for c in self.conns.values():
                if c.address == target or c.device_id == target:
                    return c
        return None

    def require_conn(self, key=None) -> DeviceConnection:
        conn = self.get_conn(key)
        if conn is None:
            raise ValueError("请先选择一台挂坠")
        return conn

    def require_v2(self, key=None) -> DeviceConnection:
        conn = self.require_conn(key)
        dev = self.db.device(conn.device_id) if conn.device_id else {}
        if not conn.device_id or self.version != 2 or dev.get("protocol") != 2:
            raise ValueError(f"{conn.name} 尚未识别为 v2 挂坠，请先连接一次")
        return conn

    def require_ready(self, key=None) -> DeviceConnection:
        conn = self.require_conn(key)
        if not conn.ready:
            raise ValueError(f"{conn.name} 尚未连接并同步完成")
        return conn

    def publish(self):
        summaries = [c.summary() for c in self.conns.values()]
        self.devices_snapshot.emit(summaries)
        if self.exhibition_active:
            self.all_details.emit({c.key: c.detail() for c in self.conns.values()})
        conn = self.get_conn(self.current_key)
        if conn is not None:
            self.device_detail.emit(conn.key, conn.detail())
        else:
            self.device_detail.emit("", dict(
                key="", device_id="", phase="未连接", address="", device={},
                version=self.version, mtu=None, status={}, battery={},
                battery_text="未读取", ready=False, handshake=False, free=(0, 0),
                hello=[], clip=[], message=[], app_hello=[], playlist=[],
            ))
        self.dirty = False

    async def publish_loop(self):
        while True:
            await asyncio.sleep(.18)
            if self.dirty:
                self.publish()
            if self.pending_logs:
                self.lines.emit(list(self.pending_logs))
                self.pending_logs.clear()

    async def action(self, action, *args):
        if action == "init":
            self.changed()
            return
        elif action == "scan":
            if self.scanning:
                return
            self.scanning = True
            self.scanning_changed.emit(True)
            self.log("开始扫描 LuckyLink 挂坠…")
            try:
                async with self.ble_lock:
                    found = await ble.scan()
                for addr, (dev, name) in found.items():
                    existing = next((c for c in self.conns.values() if c.address == addr), None)
                    if existing:
                        existing.ble_device = dev
                        if name != "LuckyLink":
                            existing.name = name
                        if not existing.is_active and not existing.device_id:
                            existing.phase = "扫描到"
                    else:
                        conn = DeviceConnection(self, addr, name=name, ble_device=dev, phase="扫描到")
                        self.conns[conn.key] = conn
                if self.current_key is None and self.conns:
                    self.current_key = next(iter(self.conns))
                if found:
                    self.log(f"扫描完成，发现 {len(found)} 台 LuckyLink 挂坠")
                else:
                    self.log("扫描完成，未发现挂坠（挂坠可能在恢复出厂后的深睡中（按一下任一按键唤醒），或已关机（按 SW3 开机））")
            finally:
                self.scanning = False
                self.scanning_changed.emit(False)
                self.changed()
            return
        elif action == "select":
            conn = self.get_conn(args[0])
            if conn:
                self.current_key = conn.key
                self.changed()
            return
        elif action == "connect":
            conn = self.require_conn(args[0] if args else None)
            if conn.is_active:
                return
            active_count = sum(1 for c in self.conns.values() if c.is_active)
            if active_count >= self.max_connections:
                raise ValueError(
                    f"已达到最大同时连接数上限（{self.max_connections} 台），请先断开其他设备或调大上限"
                )
            self.current_key = conn.key
            conn.start()
            return
        elif action == "disconnect":
            conn = self.require_conn(args[0] if args else None)
            await conn.stop(manual=True)
            conn.log("已手动断开连接")
            return
        elif action == "unpair":
            conn = self.require_conn(args[0] if args else None)
            await conn.stop(manual=True)
            async with self.ble_lock:
                await BleakClient(conn.address).unpair()
            conn.log("已删除 Windows 配对，可在挂坠配对窗口内重新连接")
            return
        elif action == "reset_host":
            await self.stop_all_connections()
            addresses = [c.address for c in self.conns.values() if c.address]
            async with self.ble_lock:
                for addr in addresses:
                    with suppress(Exception):
                        await BleakClient(addr).unpair()
            self.conns.clear()
            self.current_key = None
            self.db.clear_all()
            self.log("上位机已重置：已断开所有连接、尝试删除旧配对并清空本地数据")
            self.changed()
            return
        elif action == "settings":
            self.window, self.loss["up"], self.loss["down"] = args[:3]
            if len(args) >= 6:
                self.max_connections = max(1, int(args[3]))
                self.max_audio = max(1, int(args[4]))
                self.battery_poll_s = 0 if int(args[5]) <= 0 else max(30, int(args[5]))
                await self.audio_gate.set_limit(self.max_audio)
            for c in self.conns.values():
                c.apply_settings()
        elif action == "raw":
            self.raw_enabled = bool(args[0])
            return
        elif action == "exhibition":
            self.exhibition_active = bool(args[0])
            self.changed()
            return
        elif action == "read_battery":
            conn = self.require_ready(args[0] if args else None)
            res = await conn.read_battery()
            if res["ok"]:
                conn.log(f"电池电压 · {res['mv']} mV（{res['mv']/1000:.2f} V，{res['main_state']}）")
            else:
                extra = f"，读数 {res['mv']} mV" if res["mv"] else ""
                conn.log(f"读取电池电压失败 · {res['status_text']}{extra}")
        elif action == "battery_test":
            key = args[0] if args else self.current_key
            await self.function_test(key, "battery", self.battery_test(key))
        elif action == "factory_sleep_test":
            key = args[0] if args else self.current_key
            await self.function_test(key, "factory_sleep", self.factory_sleep_test(key))
        elif action == "factory_sleep":
            key = args[0] if args else self.current_key
            await self._do_factory_sleep(self.require_ready(key))
        elif action == "rgb_test":
            if len(args) == 3:
                key, on, period = args
            else:
                key, on, period = self.current_key, args[0], args[1]
            await self.function_test(key, "rgb", self.rgb_test(key, on, period))
        elif action == "hello":
            conn = self.require_v2(args[0] if args else None)
            self.db.queue_hello(conn.device_id)
            if conn.session:
                conn.session.hello_wake.set()
        elif action == "import":
            key, path = (args[0], args[1]) if len(args) == 2 else (self.current_key, args[0])
            conn = self.require_v2(key)
            pcm = await asyncio.to_thread(import_wav, Path(path))
            self.queue_pcm(conn, pcm)
        elif action == "send_pcm":
            conn = self.require_v2(args[0])
            self.queue_pcm(conn, args[1])
        elif action == "show_light":
            key, mode, color, period = args
            conn = self.require_ready(key)
            reply = await conn.session.cmd(Op.SHOW_LIGHT, 0, int(mode), int(color), int(period))
            m, c = decode_show_light(reply.b)
            conn.session.show_light = {"mode": m, "color": c, "period": int(period)}
            conn.log(f"展示灯效已设置 · 模式 {m}，颜色 #{c:06X}，周期 {period or '默认'} ms")
        elif action == "show_mode":
            key, loop_on = args
            conn = self.require_ready(key)
            val = int(bool(loop_on))
            reply = await conn.session.cmd(Op.SHOW_MODE, 0, val)
            conn.session.show_loop = bool(reply.b)
            if conn.session.show_loop:
                self.db.execute("UPDATE device SET play_enabled=1 WHERE device_id=?", conn.device_id)
                await conn.session.cmd(Op.SET_PLAY_MODE, a=1)
            conn.log(f"循环播放模式：{'开启' if conn.session.show_loop else '关闭'}")
        elif action == "show_voices":
            key, enabled = args
            conn = self.require_ready(key)
            reply = await conn.session.cmd(Op.SHOW_VOICES, 0, int(bool(enabled)))
            v_on, v_cnt, v_dur = decode_show_voices(reply.b)
            conn.session.show_voices = {"enabled": v_on, "count": v_cnt, "duration_s": v_dur}
            conn.log(f"内置语音 {'开' if v_on else '关'}（{v_cnt} 条，{v_dur:.1f} 秒）")
        elif action == "write_default_audio":
            key, paths = args
            conn = self.require_v2(key)
            queued = 0
            for path in paths:
                pcm = await asyncio.to_thread(import_wav, Path(path))
                self.queue_pcm(conn, pcm, is_default=True)
                queued += 1
            conn.log(f"已排队写入 {queued} 条默认音频")
        elif action == "finish_at_limit":
            if self.recorder is not None and self.recorder is args[0]:
                self.log("已达到 30 秒，自动结束录音")
                await self.finish_recording()
        elif action == "record":
            targets = args[0] if args else None
            if self.recorder is None:
                if isinstance(targets, (list, tuple)):
                    conns = [self.require_v2(k) for k in targets]
                    if not conns:
                        raise ValueError("请先选择至少一台 v2 挂坠")
                    self.record_keys = [c.key for c in conns]
                else:
                    conn = self.require_v2(targets)
                    self.record_keys = [conn.key]
                try:
                    self.recorder = Recorder()
                except Exception as exc:
                    self.record_keys = []
                    raise ValueError(f"麦克风启动失败，请检查输入设备和 Windows 麦克风权限 · {exc}") from exc
                self.recording.emit(True, list(self.record_keys))
                self.record_timer = asyncio.get_running_loop().call_later(
                    30, self.call, "finish_at_limit", self.recorder
                )
            else:
                await self.finish_recording()
        elif action == "mode":
            key, enabled = (args[0], args[1]) if len(args) == 2 else (self.current_key, args[0])
            conn = self.require_v2(key)
            self.db.execute("UPDATE device SET play_enabled=? WHERE device_id=?", int(enabled), conn.device_id)
            if conn.ready:
                await conn.session.cmd(Op.SET_PLAY_MODE, a=int(enabled))
        elif action == "retry":
            key, ident = (args[0], args[1]) if len(args) == 2 else (self.current_key, args[0])
            conn = self.require_v2(key)
            self.db.execute("UPDATE message SET state=? WHERE device_id=? AND msg_id=? AND state=?",
                            QUEUED, conn.device_id, ident, FAILED)
            if conn.session:
                conn.session.wake.set()
        elif action == "delete":
            key, ident = (args[0], args[1]) if len(args) == 2 else (self.current_key, args[0])
            await self.edit_message(key, ident)
        elif action == "move":
            key, ident, pos, ver = args if len(args) == 4 else (self.current_key, *args)
            await self.require_ready(key).session.move(ident, pos, ver)
        elif action == "inbox":
            conn = self.require_ready(args[0] if args else None)
            await conn.session.inbox()
        elif action in ("pause", "resume"):
            conn = self.require_conn(args[0] if args else None)
            if not conn.session or not conn.session.handshake_done:
                raise ValueError(f"{conn.name} 请先完成设备握手")
            if action == "pause":
                conn.session.pause()
            else:
                await conn.session.resume()
        elif action == "command":
            if len(args) >= 2 and isinstance(args[0], str):
                key, cmd_args = args[0], args[1:]
            else:
                key, cmd_args = self.current_key, args
            conn = self.require_ready(key)
            reply = await conn.session.cmd(*cmd_args)
            conn.log(f"命令 0x{cmd_args[0]:02X} 成功（OK），返回值 {reply.b}")
            if cmd_args[0] == Op.READ_BATTERY:
                state = main_state_name(conn.session.status.get("bits"))
                now = time.time()
                self.db.save_battery(conn.device_id, reply.b, 0, state, now)
                conn.battery = dict(ok=True, status=0, status_text=status_name(0),
                                    mv=reply.b, main_state=state, read_at=now)
        elif action.startswith("batch_"):
            await self.handle_batch(action[6:], *args)
        elif action.startswith("ptest_"):
            await self.production(action[6:], *args)
        elif action == "shutdown":
            await self.stop_all_connections()
            if self.record_timer:
                self.record_timer.cancel()
            if self.recorder:
                self.recorder.close()
                self.recorder = None
            return
        self.changed()
        conn = self.get_conn(self.current_key)
        if conn and conn.session:
            conn.session.wake.set()

    async def stop_all_connections(self):
        if self.ptest_task and not self.ptest_task.done():
            await self.ptest_abort()
        await asyncio.gather(*(c.stop(manual=True) for c in list(self.conns.values())), return_exceptions=True)

    # ---------------- 功能测试 ----------------

    async def function_test(self, key, name, job):
        conn = self.get_conn(key)
        target_key = conn.key if conn else (key or "")
        try:
            ok, text = await job
        except Exception as exc:
            self.tested.emit(target_key, name, False, describe(exc))
            raise
        self.tested.emit(target_key, name, ok, text)
        if conn:
            conn.log(f"功能测试 · {text}")
        else:
            self.log(f"功能测试 · {text}")

    async def rgb_test(self, key, on, period=0):
        low, high = RGB_PERIOD_MS
        if on and period and not low <= period <= high:
            raise ValueError(f"彩虹一圈时长须为 0（默认）或 {low}～{high} 毫秒")
        conn = self.require_ready(key)
        await conn.session.cmd(Op.RGB_TEST, a=int(bool(on)), b=period if on else 0)
        if on:
            return True, f"RGB 彩虹循环已开始，一圈 {period or RGB_DEFAULT_MS} ms"
        return True, "RGB 彩虹循环已停止，灯效恢复为业务状态"

    async def battery_test(self, key):
        conn = self.require_ready(key)
        res = await conn.read_battery()
        if res["ok"]:
            return True, (f"状态 OK(0) · 电压 {res['mv']} mV（{res['mv']/1000:.2f} V）"
                          f" · 主状态：{res['main_state']}")
        extra = f" · 读数 {res['mv']} mV" if res["mv"] else ""
        return False, f"状态 {res['status']} · {res['status_text']}{extra} · 主状态：{res['main_state']}"

    async def _do_factory_sleep(self, conn: DeviceConnection):
        """恢复出厂并进入深度睡眠（出货装箱）：TEST_MODE(1) -> TEST_MODE(2)，随后断开并删 Windows 配对。"""
        if self.ptest_task and not self.ptest_task.done() and self.ptest_key == conn.key:
            raise ValueError("该挂坠正在进行生产测试，请先停止测试")
        address = conn.address
        await conn.session.cmd(Op.TEST_MODE, a=1)
        await conn.session.cmd(Op.TEST_MODE, a=2)
        await conn.stop(manual=True)
        with suppress(Exception):
            async with self.ble_lock:
                await BleakClient(address).unpair()
        conn.log("已发送恢复出厂并睡眠（出货深睡），已删除 Windows 配对；按挂坠任一按键唤醒")

    async def factory_sleep_test(self, key):
        conn = self.require_ready(key)
        await self._do_factory_sleep(conn)
        return True, "挂坠已恢复出厂并进入深度睡眠，Windows 配对已删除；按挂坠任一按键可唤醒"

    # ---------------- 批量操作 ----------------

    def ready_targets(self, keys):
        targets = []
        seen = set()
        for k in keys:
            c = self.get_conn(k)
            if c and c.ready and c.key not in seen:
                targets.append(c)
                seen.add(c.key)
        if not targets:
            raise ValueError("请先勾选至少一台已就绪的挂坠")
        return targets

    async def _run_batch(self, title, targets, fn):
        async def one(conn):
            try:
                detail = await fn(conn)
                return dict(key=conn.key, device_id=conn.device_id or "", name=conn.name,
                            ok=True, status="OK", detail=detail)
            except Rejected as exc:
                return dict(key=conn.key, device_id=conn.device_id or "", name=conn.name,
                            ok=False, status=status_name(exc.code), detail=str(exc))
            except Exception as exc:
                return dict(key=conn.key, device_id=conn.device_id or "", name=conn.name,
                            ok=False, status="失败/超时", detail=describe(exc))
        results = list(await asyncio.gather(*(one(c) for c in targets)))
        ok_n = sum(1 for r in results if r["ok"])
        self.log(f"批量操作「{title}」完成：{ok_n}/{len(results)} 台成功")
        self.batch_result.emit(title, results)
        return results

    async def handle_batch(self, sub, *args):
        keys = list(args[0]) if args else []
        if sub == "battery":
            targets = self.ready_targets(keys)
            async def one_bat(conn):
                try:
                    res = await conn.read_battery()
                    return dict(
                        key=conn.key, device_id=conn.device_id or "", name=conn.name,
                        mv=res["mv"], status_code=res["status"], status_text=res["status_text"],
                        main_state=res["main_state"], read_at=res["read_at"], ok=res["ok"],
                    )
                except Exception as exc:
                    return dict(
                        key=conn.key, device_id=conn.device_id or "", name=conn.name,
                        mv=0, status_code=-1, status_text=describe(exc),
                        main_state=main_state_name(conn.current_status().get("bits")),
                        read_at=time.time(), ok=False,
                    )
            rows = list(await asyncio.gather(*(one_bat(c) for c in targets)))
            ok_n = sum(1 for r in rows if r["ok"])
            self.log(f"批量读取电压完成：{ok_n}/{len(rows)} 台成功")
            self.battery_batch.emit(rows)
            self.changed()
        elif sub == "status":
            targets = self.ready_targets(keys)
            async def do_status(c):
                await c.session.cmd(Op.GET_STATUS)
                return f"主状态：{main_state_name(c.current_status().get('bits'))}"
            await self._run_batch("读取状态（GET_STATUS）", targets, do_status)
        elif sub == "ping":
            targets = self.ready_targets(keys)
            nonce = int(time.time()) & 0xffffffff
            async def do_ping(c):
                reply = await c.session.cmd(Op.PING, 0, nonce)
                return f"nonce={reply.b}"
            await self._run_batch("PING", targets, do_ping)
        elif sub == "rgb":
            targets = self.ready_targets(keys)
            on, period = bool(args[1]), int(args[2]) if len(args) > 2 else 0
            low, high = RGB_PERIOD_MS
            if on and period and not low <= period <= high:
                raise ValueError(f"彩虹一圈时长须为 0（默认）或 {low}～{high} 毫秒")
            title = "RGB 彩虹开始" if on else "RGB 彩虹停止"
            async def do_rgb(c):
                await c.session.cmd(Op.RGB_TEST, a=int(on), b=period if on else 0)
                return f"{period or RGB_DEFAULT_MS} ms" if on else "已停止"
            await self._run_batch(title, targets, do_rgb)
        elif sub == "hello":
            targets = self.ready_targets(keys)
            async def do_hello(c):
                ident = self.db.reserve(c.device_id, "next_app_hello_id")
                self.db.execute("INSERT INTO app_hello(device_id,app_hello_id,created_at,state) VALUES(?,?,?,?)",
                                c.device_id, ident, time.time(), "待确认")
                try:
                    await c.session.cmd(Op.APP_HELLO, ident)
                except Rejected as exc:
                    self.db.execute("UPDATE app_hello SET state=? WHERE device_id=? AND app_hello_id=?",
                                    str(exc), c.device_id, ident)
                    raise
                except Exception:
                    self.db.execute("UPDATE app_hello SET state=? WHERE device_id=? AND app_hello_id=?",
                                    QUEUED, c.device_id, ident)
                    raise
                c.log(f"批量打个招呼 #{ident} · 待确认")
                return f"问候 #{ident} 已发送"
            await self._run_batch("打个招呼（APP_HELLO）", targets, do_hello)
        elif sub == "mode":
            targets = self.ready_targets(keys)
            enabled = int(bool(args[1]))
            async def do_mode(c):
                self.db.execute("UPDATE device SET play_enabled=? WHERE device_id=?", enabled, c.device_id)
                await c.session.cmd(Op.SET_PLAY_MODE, a=enabled)
                return "开" if enabled else "关"
            await self._run_batch(f"短按播放开关（{'开' if enabled else '关'}）", targets, do_mode)
        elif sub == "import":
            targets = self.ready_targets(keys)
            pcm = await asyncio.to_thread(import_wav, Path(args[1]))
            async def do_enqueue(c):
                ident = self.queue_pcm(c, pcm)
                return f"留言 #{ident} 已入队"
            await self._run_batch("批量导入留言", targets, do_enqueue)
        elif sub == "clear_playlist":
            targets = self.ready_targets(keys)
            async def do_clear(c):
                await self.edit_message(c.key, 0)
                return "已清空"
            await self._run_batch("清空播放列表", targets, do_clear)
        elif sub == "factory_sleep":
            targets = self.ready_targets(keys)
            async def do_sleep(c):
                await self._do_factory_sleep(c)
                return "已恢复出厂并深睡"
            await self._run_batch("恢复出厂并睡眠（出货）", targets, do_sleep)

    # ---------------- 生产测试（单台锁定，不影响其他设备） ----------------

    class _Operator(pt.Operator):
        def __init__(self, worker):
            self.worker = worker

        def prompt(self, text, choices, number=None):
            w = self.worker
            if w.ptest_prompt and not w.ptest_prompt.done():
                w.ptest_prompt.cancel()
            w.ptest_prompt = asyncio.get_running_loop().create_future()
            w.ptest.emit(w.ptest_key or "", dict(type="prompt", text=text, choices=list(choices), number=number))
            return w.ptest_prompt

        def clear(self):
            self.worker.ptest.emit(self.worker.ptest_key or "", dict(type="prompt", text="", choices=[], number=None))

    def _ptest_require_ready(self):
        return self.require_ready(self.ptest_key).session

    async def ptest_reconnect(self, timeout):
        conn = self.require_conn(self.ptest_key)
        old = conn.session
        async with asyncio.timeout(timeout):
            while conn.session is None or conn.session is old or not conn.session.synced:
                await asyncio.sleep(.2)

    def ptest_sessions(self, on):
        conn = self.get_conn(self.ptest_key)
        if conn and conn.session:
            conn.session.test_mode = on
            conn.session.on_test = self.ptest_device.feed if on and self.ptest_device else None
            conn.session.wake.set()

    async def ptest_flow(self, indices):
        key = self.ptest_key or ""
        try:
            await self.ptest_runner.execute(indices)
            r = self.ptest_runner
            failed = [i for i, x in r.results.items() if x.state in (pt.FAIL, pt.ERROR)]
            self.ptest.emit(key, dict(type="ran", overall=r.overall(), failed=failed))
        except asyncio.CancelledError:
            raise
        except Exception as exc:
            conn = self.get_conn(key)
            if conn:
                conn.log(f"生产测试中断 · {describe(exc)}")
            else:
                self.log(f"生产测试中断 · {describe(exc)}")
            self.ptest.emit(key, dict(type="error", text=f"测试中断：{describe(exc)}"))

    async def production(self, action, *args):
        if action == "start":
            if self.ptest_task and not self.ptest_task.done():
                raise ValueError("生产测试正在进行")
            if len(args) == 2:
                target_key, indices = args[0], list(args[1])
            else:
                target_key, indices = self.current_key, list(args[0])
            conn = self.require_ready(target_key)
            self.ptest_key = conn.key
            if self.ptest_runner is None or self.ptest_runner.key != conn.device_id:
                self.ptest_device = pt.DeviceLink(self._ptest_require_ready, self.ptest_reconnect)
                self.ptest_runner = pt.Runner(
                    self.ptest_device, self._Operator(self),
                    lambda ev: self.ptest.emit(self.ptest_key or "", ev), conn.log,
                )
                self.ptest_runner.key = conn.device_id
                self.ptest.emit(conn.key, dict(type="reset"))
            self.ptest_sessions(True)
            self.ptest_task = asyncio.create_task(self.ptest_flow(indices))
        elif action == "answer":
            if self.ptest_prompt and not self.ptest_prompt.done():
                self.ptest_prompt.set_result((args[0], args[1]))
        elif action == "stop":
            await self.ptest_abort()
            self.ptest.emit(self.ptest_key or "", dict(type="error", text="已停止测试，挂坠已退出测试模式"))
        elif action == "finish":
            await self.ptest_finish(bool(args[0]))
        elif action == "close":
            if self.ptest_task and not self.ptest_task.done():
                await self.ptest_abort()

    async def ptest_abort(self):
        task, self.ptest_task = self.ptest_task, None
        if self.ptest_runner:
            self.ptest_runner.stop_requested = True
        if self.ptest_prompt and not self.ptest_prompt.done():
            self.ptest_prompt.cancel()
        conn = self.get_conn(self.ptest_key)
        if conn and conn.ready:
            with suppress(Exception):
                await conn.session.cmd(Op.TEST_STOP)
        if task:
            with suppress(BaseException):
                await asyncio.wait_for(asyncio.shield(task), 5)
            if not task.done():
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)
        conn = self.get_conn(self.ptest_key)
        if conn and conn.ready:
            with suppress(Exception):
                await conn.session.cmd(Op.TEST_MODE, a=pt.MODE_EXIT)
        self.ptest_sessions(False)

    async def ptest_finish(self, reset):
        if self.ptest_task and not self.ptest_task.done():
            raise ValueError("测试还在进行，请等待或先停止")
        runner = self.ptest_runner
        if runner is None or not runner.results:
            raise ValueError("还没有测试结果")
        conn = self.require_ready(self.ptest_key)
        info, address = dict(conn.session.info), conn.address
        overall = await runner.finish(reset)
        path = await asyncio.to_thread(runner.save, Path(self.root) / "test_reports", info, overall, reset)
        conn.log(f"生产测试结束 · {overall} · 报告 {path}")
        self.ptest_sessions(False)
        key = conn.key
        self.ptest_runner = self.ptest_device = self.ptest_key = None
        if reset:
            await conn.stop(manual=True)
            with suppress(Exception):
                async with self.ble_lock:
                    await BleakClient(address).unpair()
            conn.log("挂坠已恢复出厂，已删除 Windows 配对")
        self.ptest.emit(key, dict(type="finished", overall=overall, path=str(path), reset=reset))

    # ---------------- 留言与录音 ----------------

    def queue_pcm(self, conn: DeviceConnection, pcm: bytes, is_default: bool = False):
        dev = self.db.device(conn.device_id) if conn.device_id else {}
        allow_evict = parse_device_profile(dev).is_showcase and (
            self.db.earliest_non_default_in_playlist(conn.device_id) is not None
        )
        ident = self.db.enqueue(
            conn.device_id, pcm, minimum_id=int(time.time()),
            is_default=is_default, allow_evict=allow_evict,
        )
        tag = "默认音频" if is_default else "留言"
        conn.log(f"{tag} #{ident} 已排队 · {len(pcm) / 32000:.2f} 秒")
        self.changed(conn.key)
        if conn.session:
            conn.session.wake.set()
        return ident

    async def finish_recording(self):
        if self.record_timer:
            self.record_timer.cancel()
            self.record_timer = None
        recorder, self.recorder = self.recorder, None
        targets, self.record_keys = list(self.record_keys), []
        try:
            pcm = await asyncio.to_thread(recorder.finish)
            results = []
            for key in targets:
                conn = self.get_conn(key)
                if not conn or not conn.device_id:
                    continue
                try:
                    ident = self.queue_pcm(conn, pcm)
                    results.append(dict(key=conn.key, device_id=conn.device_id, name=conn.name,
                                        ok=True, status="OK", detail=f"留言 #{ident} 已入队"))
                except Exception as exc:
                    results.append(dict(key=conn.key, device_id=conn.device_id, name=conn.name,
                                        ok=False, status="失败", detail=describe(exc)))
            if len(targets) > 1:
                self.batch_result.emit("批量录音留言", results)
            elif results and not results[0]["ok"]:
                raise ValueError(results[0]["detail"])
        finally:
            self.recording.emit(False, [])

    async def edit_message(self, key, ident):
        conn = self.require_v2(key)
        rows = self.db.rows("SELECT state FROM message WHERE device_id=? AND msg_id=?", conn.device_id, ident)
        if ident and not rows:
            raise ValueError("请选择一条留言")
        state = rows[0]["state"] if rows else None
        if ident and conn.session and conn.session.rx_id == ident:
            raise ValueError("留言正在传输，请等待完成或断开连接")
        if state == QUEUED:
            self.db.message_state(conn.device_id, ident, CANCELLED)
            return
        s = self.require_ready(conn.key).session
        affected = self.db.rows("""SELECT msg_id FROM playlist
            WHERE device_id=? AND remote_state<>0 AND (?=0 OR msg_id=?)""", s.key, ident, ident)
        if state in (FAILED, SENDING):
            try:
                await s.cmd(Op.MSG_ABORT, ident)
            except Rejected as exc:
                if exc.code != 7:
                    raise
            self.db.message_state(s.key, ident, DELETED)
        else:
            await s.cmd(Op.MSG_DELETE, ident)
            for row in affected:
                self.db.message_state(s.key, row["msg_id"], DELETED)
        await s.inbox()

    def close(self):
        closing = self.call("shutdown")
        try:
            closing.result(timeout=8)
        except concurrent.futures.TimeoutError:
            closing.cancel()
        finally:
            self.loop.call_soon_threadsafe(self.loop.stop)
            self.thread.join(timeout=10)
