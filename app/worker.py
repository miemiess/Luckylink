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
from .audio import Recorder, import_wav
from . import production_test as pt
from .protocol import RGB_DEFAULT_MS, RGB_PERIOD_MS, Op
from .session import Session
from .storage import CANCELLED, DELETED, FAILED, QUEUED, SENDING, Store


def describe(exc):
    if isinstance(exc, BaseExceptionGroup):
        return "；".join(describe(e) for e in exc.exceptions)
    return str(exc) or type(exc).__name__


class Worker(QObject):
    snapshot = Signal(dict)
    devices = Signal(list)
    lines = Signal(list)
    problem = Signal(str)
    recording = Signal(bool)
    tested = Signal(str, bool, str)  # 功能测试名称、是否成功、结果说明
    ptest = Signal(dict)             # 生产测试进度、提示和结果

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
            self.known = self.db.rows("SELECT * FROM device ORDER BY last_seen DESC")
            self.key = self.known[0]["device_id"] if self.known else None
            self.address = self.known[0]["address"] if self.known else None
            self.found = {}
            self.phase = "未连接"
            self.version, self.window = 2, 8
            self.loss = {"up": 0, "down": 0}
            self.raw_enabled = False
            self.session = self.connection = self.recorder = self.record_timer = None
            self.pending_logs = deque(maxlen=3000)
            self.dirty = True
            self.life_lock = asyncio.Lock()
            self.ptest_device = self.ptest_runner = self.ptest_task = self.ptest_prompt = None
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
                self.problem.emit(f"操作失败 · {describe(exc)}")
        future.add_done_callback(report)
        return future

    def changed(self):
        self.dirty = True

    def log(self, text, raw=False):
        stamp = datetime.now().strftime("%H:%M:%S.%f")[:-3]
        self.pending_logs.append((raw, f"{stamp}   {text}"))

    def raw(self, direction, data, parsed):
        if self.raw_enabled:
            self.log(f"{direction}  {data.hex(' ')}  ·  {parsed}", True)

    def choices(self):
        devices = {r["address"]: r["name"] for r in self.db.rows("SELECT * FROM device ORDER BY last_seen DESC")}
        for addr, (_, name) in self.found.items():
            if name != "LuckyLink" or addr not in devices:
                devices[addr] = name
        self.devices.emit(list(devices.items()))

    def publish(self):
        key = self.key
        s = self.session
        snap = dict(phase=self.phase, address=self.address, device=self.db.device(key) if key else {},
                    version=self.version, mtu=s.transport.mtu if s else None,
                    status=dict(s.status) if s else {}, ready=bool(s and s.synced),
                    handshake=bool(s and s.handshake_done),
                    free=self.db.available(key) if key else (0, 0))
        for table, sort in (("hello", "received_at"), ("clip", "clip_id"),
                            ("message", "msg_id"), ("app_hello", "app_hello_id"),
                            ("playlist", "position")):
            direction = "ASC" if table == "playlist" else "DESC"
            snap[table] = self.db.rows(f"SELECT * FROM {table} WHERE device_id=? ORDER BY {sort} {direction}", key)
        self.snapshot.emit(snap)
        self.dirty = False

    async def publish_loop(self):
        while True:
            await asyncio.sleep(.18)
            if self.dirty:
                self.publish()
            if self.pending_logs:
                self.lines.emit(list(self.pending_logs))
                self.pending_logs.clear()

    def state(self, phase):
        self.phase = phase
        self.changed()

    async def stop_connection(self):
        task, self.connection = self.connection, None
        if task:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
        self.session = None
        self.state("未连接")

    async def supervise(self, address):
        delay = 1
        drops = 0
        while True:
            started = time.monotonic()
            disconnected = asyncio.Event()
            device, name = self.found.get(address, (address, self.db.device(self.key)["name"] if self.key else "LuckyLink"))
            transport = ble.BleTransport(device, disconnected)
            tasks = []
            try:
                info = await transport.info(self.version)
                if self.key is not None and info["device_id"] != self.key:
                    raise ValueError("此地址的设备身份已改变，请重新扫描并核对设备")
                self.key = info["device_id"]
                if name == "LuckyLink":
                    name = "LuckyLink-" + self.key[-4:].upper()
                self.db.register(info, address, name)
                self.choices()
                s = Session(transport, self.db, self.key, self.version, self.log, self.raw,
                            self.changed, lambda: self.state("已连接"))
                s.window, s.loss = self.window, self.loss.copy()
                s.info = dict(info, name=name, address=address)
                if self.ptest_device:
                    # 生产测试中途重连（复位键测试）：新会话同样暂停自动收发
                    s.test_mode, s.on_test = True, self.ptest_device.feed
                self.session = s
                self.state("正在对齐")
                tasks = [asyncio.create_task(s.run()), asyncio.create_task(disconnected.wait()),
                         asyncio.create_task(s.link.lost.wait())]
                done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
                if tasks[0] in done:
                    tasks[0].result()
                raise ConnectionError(s.link.reason)
            except ValueError as exc:
                self.problem.emit(f"连接失败 · {exc}")
                self.log(str(exc))
                return
            except Exception as exc:
                self.log(f"连接中断 · {describe(exc)}")
                drops = drops + 1 if time.monotonic() - started < 5 else 0
                if drops == 2:
                    self.problem.emit("连续快速断开，请删除 Windows 旧配对，然后长按 BOOT 5 秒重新绑定")
            finally:
                if self.session:
                    self.session.link.fail("连接已关闭")
                for task in tasks:
                    task.cancel()
                await asyncio.gather(*tasks, return_exceptions=True)
                with suppress(Exception):
                    await transport.client.disconnect()
                self.session = None
                self.state("未连接")
            self.state("正在重连")
            if time.monotonic() - started > 30:
                delay = 1
            await asyncio.sleep(delay)
            delay = min(delay * 2, 10)

    def require_v2(self):
        if not self.key or self.version != 2 or self.db.device(self.key)["protocol"] != 2:
            raise ValueError("请先连接并识别一台 v2 挂坠")

    def require_ready(self):
        if not self.session or not self.session.synced:
            raise ValueError("请先连接设备并等待同步完成")
        return self.session

    async def action(self, action, *args):
        if action == "init":
            self.choices()
        elif action == "scan":
            self.state("正在扫描")
            try:
                self.found = await ble.scan()
                self.log(f"扫描完成，发现 {len(self.found)} 台 LuckyLink 挂坠")
            finally:
                self.choices()
                self.state("未连接")
        elif action in ("connect", "disconnect", "unpair"):
            async with self.life_lock:
                await self.stop_connection()
                if action == "connect":
                    self.select(args[0])
                    self.state("正在连接")
                    self.connection = asyncio.create_task(self.supervise(args[0]))
                elif action == "unpair":
                    await BleakClient(args[0]).unpair()
                    self.log("已删除 Windows 配对，可在挂坠配对窗口内重新连接")
        elif action == "select":
            if self.phase == "未连接":
                self.select(args[0])
        elif action == "settings":
            self.window, self.loss["up"], self.loss["down"] = args
            if self.session:
                self.session.window, self.session.loss = self.window, self.loss.copy()
        elif action == "raw":
            self.raw_enabled = args[0]
        elif action == "hello":
            self.require_v2()
            self.db.queue_hello(self.key)
            if self.session:
                self.session.hello_wake.set()
        elif action == "import":
            self.require_v2()
            key = self.key
            pcm = await asyncio.to_thread(import_wav, Path(args[0]))
            self.queue_pcm(key, pcm)
        elif action == "finish_at_limit":
            if self.recorder is not None and self.recorder is args[0]:
                self.log("已达到 30 秒，自动结束录音")
                await self.finish_recording()
        elif action == "record":
            self.require_v2()
            if self.recorder is None:
                self.record_key = self.key
                try:
                    self.recorder = Recorder()
                except Exception as exc:
                    raise ValueError(f"麦克风启动失败，请检查输入设备和 Windows 麦克风权限 · {exc}") from exc
                self.recording.emit(True)
                self.record_timer = asyncio.get_running_loop().call_later(
                    30, self.call, "finish_at_limit", self.recorder)
            else:
                await self.finish_recording()
        elif action == "mode":
            self.require_v2()
            self.db.execute("UPDATE device SET play_enabled=? WHERE device_id=?", int(args[0]), self.key)
            if self.session and self.session.synced:
                await self.session.cmd(Op.SET_PLAY_MODE, a=int(args[0]))
        elif action == "retry":
            self.require_v2()
            self.db.execute("UPDATE message SET state=? WHERE device_id=? AND msg_id=? AND state=?",
                            QUEUED, self.key, args[0], FAILED)
        elif action == "delete":
            await self.edit_message(action, args[0])
        elif action == "move":
            await self.require_ready().move(*args)
        elif action == "inbox":
            await self.require_ready().inbox()
        elif action in ("pause", "resume"):
            if not self.session or not self.session.handshake_done:
                raise ValueError("请先完成设备握手")
            if action == "pause":
                self.session.pause()
            else:
                await self.session.resume()
        elif action == "rgb_test":
            await self.function_test("rgb", self.rgb_test(*args))
        elif action.startswith("ptest_"):
            await self.production(action[6:], *args)
        elif action == "command":
            reply = await self.require_ready().cmd(*args)
            self.log(f"命令 0x{args[0]:02X} 成功（OK），返回值 {reply.b}")
        elif action == "shutdown":
            await self.stop_connection()
            if self.record_timer:
                self.record_timer.cancel()
            if self.recorder:
                self.recorder.close()
                self.recorder = None
            return
        self.changed()
        if self.session:
            self.session.wake.set()

    async def function_test(self, name, job):
        """执行一项功能测试，把结果同时送回功能测试窗口和通信日志。"""
        try:
            text = await job
        except Exception as exc:
            self.tested.emit(name, False, describe(exc))
            raise
        self.tested.emit(name, True, text)
        self.log(f"功能测试 · {text}")

    async def rgb_test(self, on, period=0):
        low, high = RGB_PERIOD_MS
        if on and period and not low <= period <= high:
            raise ValueError(f"彩虹一圈时长须为 0（默认）或 {low}～{high} 毫秒")
        await self.require_ready().cmd(Op.RGB_TEST, a=int(bool(on)), b=period if on else 0)
        if on:
            return f"RGB 彩虹循环已开始，一圈 {period or RGB_DEFAULT_MS} ms"
        return "RGB 彩虹循环已停止，灯效恢复为业务状态"

    # ---------------- 生产测试 ----------------

    class _Operator(pt.Operator):
        def __init__(self, worker):
            self.worker = worker

        def prompt(self, text, choices, number=None):
            w = self.worker
            if w.ptest_prompt and not w.ptest_prompt.done():
                w.ptest_prompt.cancel()
            w.ptest_prompt = asyncio.get_running_loop().create_future()
            w.ptest.emit(dict(type="prompt", text=text, choices=list(choices), number=number))
            return w.ptest_prompt

        def clear(self):
            self.worker.ptest.emit(dict(type="prompt", text="", choices=[], number=None))

    async def ptest_reconnect(self, timeout):
        old = self.session
        async with asyncio.timeout(timeout):
            while self.session is None or self.session is old or not self.session.synced:
                await asyncio.sleep(.2)

    def ptest_sessions(self, on):
        if self.session:
            self.session.test_mode = on
            self.session.on_test = self.ptest_device.feed if on and self.ptest_device else None
            self.session.wake.set()

    async def ptest_flow(self, indices):
        try:
            await self.ptest_runner.execute(indices)
            r = self.ptest_runner
            failed = [i for i, x in r.results.items() if x.state in (pt.FAIL, pt.ERROR)]
            self.ptest.emit(dict(type="ran", overall=r.overall(), failed=failed))
        except asyncio.CancelledError:
            raise
        except Exception as exc:
            self.log(f"生产测试中断 · {describe(exc)}")
            self.ptest.emit(dict(type="error", text=f"测试中断：{describe(exc)}"))

    async def production(self, action, *args):
        if action == "start":
            if self.ptest_task and not self.ptest_task.done():
                raise ValueError("生产测试正在进行")
            s = self.require_ready()
            if self.ptest_runner is None or self.ptest_runner.key != s.key:
                self.ptest_device = pt.DeviceLink(self.require_ready, self.ptest_reconnect)
                self.ptest_runner = pt.Runner(self.ptest_device, self._Operator(self),
                                              self.ptest.emit, self.log)
                self.ptest_runner.key = s.key
                self.ptest.emit(dict(type="reset"))
            self.ptest_sessions(True)
            self.ptest_task = asyncio.create_task(self.ptest_flow(list(args[0])))
        elif action == "answer":
            if self.ptest_prompt and not self.ptest_prompt.done():
                self.ptest_prompt.set_result((args[0], args[1]))
        elif action == "stop":
            await self.ptest_abort()
            self.ptest.emit(dict(type="error", text="已停止测试，挂坠已退出测试模式"))
        elif action == "finish":
            await self.ptest_finish(bool(args[0]))
        elif action == "close":
            if self.ptest_task and not self.ptest_task.done():
                await self.ptest_abort()

    async def ptest_abort(self):
        # 不直接取消正在等 RESULT 的命令（那会让链路重新同步）：先让当前项在挂坠上中止，
        # 等测试流程在两项之间自行结束，超时才强制取消
        task, self.ptest_task = self.ptest_task, None
        if self.ptest_runner:
            self.ptest_runner.stop_requested = True
        if self.ptest_prompt and not self.ptest_prompt.done():
            self.ptest_prompt.cancel()
        s = self.session
        if s and s.synced:
            with suppress(Exception):
                await s.cmd(Op.TEST_STOP)
        if task:
            with suppress(BaseException):
                await asyncio.wait_for(asyncio.shield(task), 5)
            if not task.done():
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)
        s = self.session
        if s and s.synced:
            with suppress(Exception):
                await s.cmd(Op.TEST_MODE, a=pt.MODE_EXIT)
        self.ptest_sessions(False)

    async def ptest_finish(self, reset):
        if self.ptest_task and not self.ptest_task.done():
            raise ValueError("测试还在进行，请等待或先停止")
        runner = self.ptest_runner
        if runner is None or not runner.results:
            raise ValueError("还没有测试结果")
        s = self.require_ready()
        info, address = dict(s.info), s.info.get("address")
        overall = await runner.finish(reset)
        path = await asyncio.to_thread(runner.save, Path(self.root) / "test_reports", info, overall, reset)
        self.log(f"生产测试结束 · {overall} · 报告 {path}")
        self.ptest_sessions(False)
        self.ptest_runner = self.ptest_device = None
        if reset:
            # 挂坠恢复出厂后删除了绑定：断开并删除 Windows 配对，避免反复重连
            async with self.life_lock:
                await self.stop_connection()
            with suppress(Exception):
                await BleakClient(address).unpair()
            self.log("挂坠已恢复出厂，已删除 Windows 配对")
        self.ptest.emit(dict(type="finished", overall=overall, path=str(path), reset=reset))

    def select(self, address):
        if self.recorder and address != self.address:
            raise ValueError("请先结束当前录音")
        self.address = address
        rows = self.db.rows("SELECT device_id FROM device WHERE address=? ORDER BY last_seen DESC", address)
        self.key = rows[0]["device_id"] if rows else None

    def queue_pcm(self, key, pcm):
        ident = self.db.enqueue(key, pcm, minimum_id=int(time.time()))
        self.log(f"留言 #{ident} 已排队 · {len(pcm) / 32000:.2f} 秒")
        self.changed()
        if self.session and self.session.key == key:
            self.session.wake.set()

    async def finish_recording(self):
        self.record_timer.cancel()
        recorder, self.recorder = self.recorder, None
        try:
            pcm = await asyncio.to_thread(recorder.finish)
            self.queue_pcm(self.record_key, pcm)
        finally:
            self.recording.emit(False)

    async def edit_message(self, action, ident):
        rows = self.db.rows("SELECT state FROM message WHERE device_id=? AND msg_id=?", self.key, ident)
        if ident and not rows:
            raise ValueError("请选择一条留言")
        state = rows[0]["state"] if rows else None
        if ident and self.session and self.session.rx_id == ident:
            raise ValueError("留言正在传输，请等待完成或断开连接")
        if action == "delete" and state == QUEUED:
            self.db.message_state(self.key, ident, CANCELLED)
            return
        s = self.require_ready()
        affected = self.db.rows("""SELECT msg_id FROM playlist
            WHERE device_id=? AND remote_state<>0 AND (?=0 OR msg_id=?)""", s.key, ident, ident)
        if state in (FAILED, SENDING):
            from .link import Rejected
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
