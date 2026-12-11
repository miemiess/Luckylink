"""每次 BLE 连接创建一个 Session。事件分发和所有事务在同一 asyncio 循环内运行。"""
import asyncio
import time
from collections import deque
from contextlib import asynccontextmanager
from pathlib import Path

from .link import Link, Rejected
from .protocol import Kind, Op, crc32, main_state_name, status_name, wav_header
from .storage import ABSENT, DELETED, FAILED, PAUSED, PLAYED, PLAYING, QUEUED, SENDING, SENT, WAIT_COMMIT
from .transfers import Busy, Paused, TransferError, commit_clip, download, send_message


class Session:
    ack_timeout = 2.0

    def __init__(self, transport, db, key, version, log, raw, changed, ready=lambda: None,
                 audio_gate=None, on_factory_reset=None):
        self.transport, self.db, self.key, self.version = transport, db, key, version
        self.log, self.raw, self.changed, self.on_ready = log, raw, changed, ready
        self.audio_gate = audio_gate
        self.on_factory_reset = on_factory_reset
        self.link = Link(transport, version, self.event, raw, log)
        self.cmd = self.link.command
        self.window = 8
        self.loss = {"up": 0, "down": 0}
        self.counts = {"up": 0, "down": 0}
        self.write_limit = getattr(transport, "write_limit", 236)
        self.wake = asyncio.Event()
        self.hello_wake = asyncio.Event()
        self.hellos = deque()
        self.hello_results = deque()
        self.handshake_done = False
        self.synced = False
        self.meta = self.rx_id = self.rx_q = self.audio_q = self.items = None
        self.items = {}
        self.playlist_lock = asyncio.Lock()
        self.pause_requested = self.down_blocked = False
        self.paused_id = None
        self.status = {}
        self.list_lock = asyncio.Lock()
        self.info = {}
        self.transfer_wait = ""
        # 生产测试：test_mode 时暂停自动上传、下发；测试事件交给 on_test
        self.test_mode = False
        self.on_test = None

    @property
    def is_idle(self):
        return (self.synced and not self.test_mode
                and (self.status.get("bits", 0) & 255) == 1
                and self.audio_q is None and self.rx_id is None and self.meta is None)

    @asynccontextmanager
    async def audio_slot(self, label):
        if self.audio_gate is None:
            yield
            return
        def on_wait(waiting):
            self.transfer_wait = f"等待带宽（{label}）" if waiting else ""
            self.changed()
        async with self.audio_gate.acquire(on_wait=on_wait):
            yield

    async def read_battery(self):
        """发送 READ_BATTERY (0x54)，返回结构化结果；仅连接异常向上抛出。"""
        state = main_state_name(self.status.get("bits"))
        now = time.time()
        try:
            reply = await self.cmd(Op.READ_BATTERY)
        except Rejected as exc:
            return dict(ok=False, status=exc.code, status_text=status_name(exc.code),
                        mv=exc.arg1, main_state=state, read_at=now)
        self.db.save_battery(self.key, reply.b, 0, state, now)
        self.changed()
        return dict(ok=True, status=0, status_text=status_name(0),
                    mv=reply.b, main_state=state, read_at=now)

    def drop(self, direction):
        self.counts[direction] += 1
        every = self.loss[direction]
        return every > 0 and self.counts[direction] % every == 0

    def audio(self, data):
        if self.audio_q is None:
            return
        self.raw("← AUDIO", data[:8], f"录音 #{int.from_bytes(data[:4], 'little')} "
                 f"偏移 {int.from_bytes(data[4:8], 'little')}，{len(data)-8} 字节")
        if not self.drop("up") and not self.audio_q.full():
            self.audio_q.put_nowait(bytes(data))

    def block_down(self):
        self.down_blocked = True
        if self.rx_q is not None:
            self.rx_q.put_nowait(None)

    def event(self, e):
        kind = e.kind
        if kind == Kind.HELLO:
            if self.db.hello(self.key, e):
                self.log(f"挂坠向你打招呼 · #{e.obj} · {e.b} mV")
            self.hellos.append(e.obj)
            self.hello_wake.set()
        elif kind == Kind.APP_HELLO_RESULT:
            if self.db.hello_result(self.key, e):
                text = "对方已看到你的问候" if e.a == 0 else "12小时内未确认"
                self.log(f"家人问候 #{e.obj} · {text} · 等待 {e.b} 秒")
            # 数据库事务提交成功之后才确认，重复回执也重新 ACK。
            self.hello_results.append(e.obj)
            self.hello_wake.set()
        elif kind == Kind.STATUS:
            self.status.update(bits=e.b, mv=e.a, pending=e.obj)
            self.down_blocked = (e.b & 255) in (2, 3, 4, 5) or bool(e.b & (1 << 18))
            if self.version == 2:
                self.status["list_count"] = e.b >> 24
        elif kind == Kind.CLIP_META:
            self.meta = (e.obj, e.a, e.b)
            self.block_down()
        elif kind in (Kind.RECORD_STARTED, Kind.RECORD_STOPPED):
            self.block_down()
            self.status["bits"] = (self.status.get("bits", 0) & ~255) | (2 if kind == Kind.RECORD_STARTED else 3)
            self.log(f"挂坠{'开始' if kind == Kind.RECORD_STARTED else '结束'}录音 #{e.obj}")
        elif kind == Kind.UPLOAD_PAUSED:
            if self.audio_q is not None and not self.audio_q.full():
                self.audio_q.put_nowait(None)
        elif kind in (Kind.RX_ACK, Kind.MSG_STORED):
            if self.rx_q is not None and self.rx_id == e.obj:
                self.rx_q.put_nowait(e)
        elif kind == Kind.INBOX_ITEM:
            state, position = e.b & 255, (e.b >> 8) & 255
            if (not e.obj or e.status or e.b >> 16 or state not in (0, 1, 2)
                    or e.obj in self.items or e.a % 2 or not 9600 <= e.a <= 960000
                    or (state == 0 and position != 255) or (state != 0 and position >= 8)):
                raise ValueError("播放列表项无效")
            self.items[e.obj] = (e.a, state, position)
        elif kind == Kind.PLAYLIST:
            positions = sorted(pos for _, state, pos in self.items.values() if state != 0)
            if (e.status or e.a not in (0, 1) or e.b > 8 or len(self.items) > 8
                    or positions != list(range(e.b))
                    or sum(state == 0 for _, state, _ in self.items.values()) > 1
                    or sum(state == 2 for _, state, _ in self.items.values()) > 1):
                raise ValueError("播放列表不完整或条数、位置无效")
            self.db.reconcile(self.key, self.items, e.obj)
            self.items = {}
            self.status.update(list_count=e.b, list_version=e.obj, remote_play=e.a)
        elif kind == Kind.PLAYBACK_STARTED:
            self.db.message_state(self.key, e.obj, PLAYING)
            self.status["list_count"] = e.b
            self.log(f"挂坠开始播放留言 #{e.obj}")
        elif kind == Kind.PLAYBACK_FINISHED:
            reason = ("播完，已从列表删除", "短按停止，保留", "长按录音打断，保留", "播放错误，保留", "被APP删除")
            self.db.message_state(self.key, e.obj, {0: PLAYED, 4: DELETED}.get(e.b, SENT))
            self.log(f"留言 #{e.obj} 播放结束 · {reason[e.b] if e.b < len(reason) else '未知原因'}")
        elif kind in (Kind.TEST_REPORT, Kind.TEST_INPUT):
            if self.on_test:
                self.on_test(e)
            return
        elif kind == Kind.FACTORY_RESET:
            self.log("挂坠已恢复出厂，所有数据已清空，请删除 Windows 旧配对后重新绑定")
            if self.on_factory_reset:
                self.on_factory_reset()
            self.link.fail("挂坠已恢复出厂")
            return
        elif kind == Kind.ERROR:
            self.log(f"设备错误 · {status_name(e.status)} · 对象 {e.obj}，模块 {e.a}，诊断 {e.b}")
            if e.status == 5 and self.rx_id is not None and e.obj in (0, self.rx_id):
                self.block_down()
        self.changed()
        self.wake.set()

    async def inbox(self):
        async with self.list_lock:
            await self.cmd(Op.MSG_LIST, until=lambda e: e.kind == Kind.PLAYLIST)

    async def move(self, ident, position, version):
        # 连续点击调序时逐条发送，过期版本交给挂坠拒绝并推送最新列表。
        async with self.playlist_lock:
            try:
                await self.cmd(Op.MSG_MOVE, ident, position, version)
            except Rejected as exc:
                if exc.code != 16:
                    raise
                self.log("播放列表已更新，请按最新顺序重新调序（STALE_LIST）")
            await self.inbox()

    async def greetings(self):
        while True:
            self.hello_wake.clear()
            while self.hellos:
                await self.cmd(Op.ACK_HELLO, self.hellos.popleft())
            while self.hello_results:
                await self.cmd(Op.ACK_HELLO_RESULT, self.hello_results.popleft())
            if self.version == 2 and (ident := self.db.latest_hello(self.key)):
                self.db.execute("""UPDATE app_hello SET state='待确认'
                    WHERE device_id=? AND app_hello_id=? AND state=?""", self.key, ident, QUEUED)
                self.changed()
                try:
                    await self.cmd(Op.APP_HELLO, ident)
                except Rejected as exc:
                    self.db.execute("""UPDATE app_hello SET state=? WHERE device_id=?
                        AND app_hello_id=? AND state='待确认'""", str(exc), self.key, ident)
                except BaseException:
                    self.db.execute("""UPDATE app_hello SET state=? WHERE device_id=?
                        AND app_hello_id=? AND state='待确认'""", QUEUED, self.key, ident)
                    raise
                state = self.db.rows("SELECT state FROM app_hello WHERE device_id=? AND app_hello_id=?",
                                     self.key, ident)[0]["state"]
                self.log(f"家人问候 #{ident} · {state}")
                self.changed()
            await self.hello_wake.wait()

    async def status_poll(self):
        while True:
            await asyncio.sleep(10)
            await self.cmd(Op.GET_STATUS)
            if (self.status.get("pending") and self.meta is None and self.audio_q is None
                    and not self.test_mode):
                await self.cmd(Op.LIST_CLIP)

    async def handle_clip(self):
        meta = self.meta
        ident = meta[0]
        self.pause_requested = False
        try:
            async with self.audio_slot("下载"):
                await download(self, meta)
            self.meta = None
            await self.cmd(Op.GET_STATUS, until=lambda e: e.kind == Kind.STATUS)
        except (Paused, ValueError, Rejected, OSError) as exc:
            if self.link.lost.is_set():
                raise
            self.paused_id = ident
            self.log(f"录音 #{ident} 已暂停 · {exc or '可点击继续接收'}")
            rows = self.db.rows("SELECT * FROM clip WHERE device_id=? AND clip_id=?", self.key, ident)
            if rows and rows[0]["state"] != WAIT_COMMIT:
                self.db.clip_state(self.key, ident, PAUSED, rows[0]["next_offset"])
            try:
                await self.cmd(Op.PAUSE_UPLOAD, ident)
            except Rejected as error:
                self.log(str(error))
            await self.cmd(Op.LIST_CLIP)
        self.changed()

    async def recover_commits(self):
        for row in self.db.rows("SELECT * FROM clip WHERE device_id=? AND state=?", self.key, WAIT_COMMIT):
            ident, size, crc = row["clip_id"], row["total_bytes"], row["crc32"]
            wav = Path(row["wav_path"])
            data = wav.read_bytes() if wav.is_file() else b""
            if len(data) != size + 44 or data[:44] != wav_header(size) or crc32(data[44:]) != crc:
                self.log(f"录音 #{ident} 本地 WAV 校验失败，等待重新接收")
                self.db.clip_state(self.key, ident, PAUSED, 0)
                continue
            try:
                await commit_clip(self, ident, size, crc, row["part_path"])
                if self.meta and self.meta[0] == ident:
                    self.meta = None
                    await self.cmd(Op.GET_STATUS, until=lambda e: e.kind == Kind.STATUS)
            except Rejected as exc:
                self.log(f"录音 #{ident} 提交回执待确认 · {exc}")

    async def drain_one(self):
        rows = self.db.rows("""SELECT * FROM message WHERE device_id=? AND state IN (?,?,?)
                             AND pcm_path IS NOT NULL ORDER BY msg_id LIMIT 1""",
                             self.key, QUEUED, SENDING, FAILED)
        if not rows or rows[0]["state"] == FAILED:
            return False
        row = rows[0]
        ident = row["msg_id"]
        try:
            async with self.audio_slot("发送"):
                await send_message(self, row)
            self.db.execute("""UPDATE message SET state=CASE WHEN state IN (?,?) THEN ? ELSE state END,
                            acked_offset=total_bytes WHERE device_id=? AND msg_id=?""",
                            SENDING, QUEUED, SENT, self.key, ident)
            # MSG_BEGIN 的墓碑回执也表示已送达，拉取实际列表以区分已经消失的条目。
            await self.inbox()
            self.log(f"留言 #{ident} 已传到挂坠")
        except Busy:
            self.down_blocked = True
            self.log(f"留言 #{ident} 等待挂坠完成录音或上行（BUSY）")
            return False
        except (Rejected, TransferError, TimeoutError, OSError) as exc:
            if self.link.lost.is_set():
                raise
            if (isinstance(exc, Rejected) and exc.code == 3 and exc.opcode == Op.MSG_BEGIN
                    and row["acked_offset"] == 0 and row.get("replaces_id") is None):
                await self.inbox()
                remote = self.db.rows("SELECT msg_id FROM playlist WHERE device_id=? AND msg_id=?",
                                      self.key, ident)
                if not remote and 1 <= self.window <= 8:
                    new_id = self.db.renumber_message(self.key, row)
                    self.log(f"留言 #{ident} 编号已被设备使用，保留音频并重新编号为 #{new_id}，将再次发送")
                    return True
            self.db.message_state(self.key, ident, FAILED)
            self.log(f"留言 #{ident} 发送失败 · {exc or '等待挂坠确认超时'}")
            return False
        finally:
            self.changed()
        return True

    async def run(self):
        await self.transport.subscribe(self.link.notification, self.audio)
        await self.cmd(Op.SESSION_HELLO, a=2, until=lambda e: e.kind == Kind.PLAYLIST)
        if "bits" not in self.status:
            raise ConnectionError("握手缺少 STATUS 通知")
        self.handshake_done = True
        while self.hellos:
            await self.cmd(Op.ACK_HELLO, self.hellos.popleft())
        async with asyncio.TaskGroup() as tasks:
            tasks.create_task(self.greetings())
            tasks.create_task(self.status_poll())
            await self.recover_commits()
            pending = self.status.get("pending")
            if pending and not self.meta:
                await self.cmd(Op.LIST_CLIP, until=lambda e: e.kind == Kind.CLIP_META and e.obj == pending)
            else:
                await self.cmd(Op.LIST_CLIP)
            if self.meta and self.meta[0] != self.paused_id:
                await self.handle_clip()
            if self.version == 2:
                await self.inbox()
            self.synced = True
            self.on_ready()
            apply_mode = self.version == 2
            while True:
                self.wake.clear()
                if self.test_mode:
                    await self.wake.wait()
                    continue
                if self.meta and self.meta[0] != self.paused_id:
                    await self.handle_clip()
                    continue
                if self.version == 2 and not self.down_blocked and not self.meta:
                    if await self.drain_one():
                        continue
                if apply_mode:
                    await self.cmd(Op.SET_PLAY_MODE, a=self.db.device(self.key)["play_enabled"])
                    apply_mode = False
                await self.wake.wait()

    def pause(self):
        self.pause_requested = True
        if self.audio_q is not None and not self.audio_q.full():
            self.audio_q.put_nowait(None)

    async def resume(self):
        self.paused_id = None
        await self.cmd(Op.LIST_CLIP)
        self.wake.set()
