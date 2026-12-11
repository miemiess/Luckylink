"""每次 BLE 连接创建一个 Session。事件分发和所有事务在同一 asyncio 循环内运行。"""
import asyncio
import random
import time
from collections import deque
from contextlib import asynccontextmanager, suppress
from pathlib import Path

from .audio import Recorder
from .link import Link, Rejected
from .protocol import (
    MIN_PCM, RATE, SHOW_QUERY, SHOW_RECORD_LIMIT, SHOW_RECORD_START, SHOW_RECORD_STOP,
    Kind, Op, builtin_voice_index, crc32, decode_show_light, decode_show_voices,
    main_state_name, parse_device_profile, status_name, wav_header,
)
from .storage import (
    ABSENT, COMPLETE, DELETED, FAILED, PAUSED, PLAYED, PLAYING, QUEUED, RECEIVING, SENDING, SENT,
    WAIT_COMMIT, atomic_write,
)
from .transfers import Busy, Paused, TransferError, commit_clip, download, send_message


class Session:
    ack_timeout = 2.0

    def __init__(self, transport, db, key, version, log, raw, changed, ready=lambda: None,
                 audio_gate=None, on_factory_reset=None, on_error=None, recorder_factory=None):
        self.transport, self.db, self.key, self.version = transport, db, key, version
        self.log, self.raw, self.changed, self.on_ready = log, raw, changed, ready
        self.audio_gate = audio_gate
        self.on_factory_reset = on_factory_reset
        self.on_error = on_error
        self._recorder_factory = recorder_factory or Recorder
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
        # 展示版状态与电脑代录
        self.show_light = {"mode": 0, "color": 0, "period": 0}
        self.show_loop = False
        self.show_voices = {"enabled": False, "count": 0, "duration_s": 0.0, "supported": True}
        self._proxy_recorder = None
        self._proxy_seq = None
        self._proxy_task: asyncio.Task | None = None
        self._proxy_clip_id = None
        self.proxy_fake_speed = 1.0  # 测试可设为 0 跳过真实等待
        # 生产测试：test_mode 时暂停自动上传、下发；测试事件交给 on_test
        self.test_mode = False
        self.on_test = None

    @property
    def profile(self):
        return parse_device_profile(self.info)

    @property
    def is_showcase(self):
        return self.profile.is_showcase

    @property
    def use_proxy_mic(self):
        return self.profile.proxy_mic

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
            voice_idx = builtin_voice_index(e.obj)
            self.status["list_count"] = e.b
            if voice_idx is not None:
                self.log(f"播放内置语音 {voice_idx}")
            else:
                self.db.message_state(self.key, e.obj, PLAYING)
                self.log(f"挂坠开始播放留言 #{e.obj}")
        elif kind == Kind.PLAYBACK_FINISHED:
            reason = ("播完，已从列表删除", "短按停止，保留", "长按录音打断，保留", "播放错误，保留", "被APP删除")
            voice_idx = builtin_voice_index(e.obj)
            if voice_idx is not None:
                v_reason = ("播完", "短按切换", "长按录音打断", "播放错误", "已停止")
                self.log(f"播放内置语音 {voice_idx} 结束 · {v_reason[e.b] if e.b < len(v_reason) else '未知原因'}")
            elif self.show_loop and e.b == 0:
                # 循环模式下播完不删除，等待设备推送最新播放列表为准
                self.db.message_state(self.key, e.obj, SENT)
                self.log(f"留言 #{e.obj} 播放结束 · 播完（循环模式保留）")
            else:
                self.db.message_state(self.key, e.obj, {0: PLAYED, 4: DELETED}.get(e.b, SENT))
                self.log(f"留言 #{e.obj} 播放结束 · {reason[e.b] if e.b < len(reason) else '未知原因'}")
        elif kind == Kind.SHOW_RECORD:
            self._handle_show_record(e)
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

    async def evict_non_default(self):
        """删除挂坠播放列表中最早的一条非默认留言，返回被删的 msg_id 或 None。"""
        victim = self.db.earliest_non_default_in_playlist(self.key)
        if victim is None:
            return None
        await self.cmd(Op.MSG_DELETE, victim)
        self.db.message_state(self.key, victim, DELETED)
        await self.inbox()
        self.log(f"收件箱已满，已自动删除最早的非默认留言 #{victim} 以腾出空间")
        return victim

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
                while True:
                    try:
                        await send_message(self, row)
                        break
                    except Rejected as exc:
                        if exc.code == 6 and not self.link.lost.is_set():
                            evicted = await self.evict_non_default()
                            if evicted is not None:
                                continue
                            raise Rejected(6, exc.opcode, exc.arg1) from None
                        raise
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
            if isinstance(exc, Rejected) and exc.code == 6:
                msg = f"留言 #{ident} 发送失败 · 收件箱已满且仅剩默认音频，请先删除部分默认音频（NO_SPACE）"
                self.log(msg)
                if self.on_error:
                    self.on_error(msg)
            else:
                self.log(f"留言 #{ident} 发送失败 · {exc or '等待挂坠确认超时'}")
            return False
        finally:
            self.changed()
        return True

    # ---------------- 展示版：查询与电脑代录 ----------------

    async def query_showcase(self):
        if not self.is_showcase:
            return
        try:
            reply_light = await self.cmd(Op.SHOW_LIGHT, a=SHOW_QUERY)
            mode, color = decode_show_light(reply_light.b)
            self.show_light = {"mode": mode, "color": color, "period": self.show_light.get("period", 0)}
        except Rejected as exc:
            if exc.code != 13:
                raise
            self.log("固件不支持 SHOW_LIGHT，已跳过查询")
        try:
            reply_mode = await self.cmd(Op.SHOW_MODE, a=SHOW_QUERY)
            self.show_loop = bool(reply_mode.b)
        except Rejected as exc:
            if exc.code != 13:
                raise
            self.log("固件不支持 SHOW_MODE，已跳过查询")
        try:
            reply_voices = await self.cmd(Op.SHOW_VOICES, a=SHOW_QUERY)
            v_on, v_cnt, v_dur = decode_show_voices(reply_voices.b)
            self.show_voices = {"enabled": v_on, "count": v_cnt, "duration_s": v_dur, "supported": True}
        except Rejected as exc:
            if exc.code != 13:
                raise
            self.show_voices = {"enabled": False, "count": 0, "duration_s": 0.0, "supported": False}
            self.log("当前固件不支持内置语音（SHOW_VOICES），已自动跳过")
        self.changed()

    def _set_main_state(self, code):
        self.status["bits"] = (self.status.get("bits", 0) & ~255) | (code & 255)

    def _handle_show_record(self, e):
        if not self.use_proxy_mic:
            return
        seq, action, duration_ms = e.obj, e.a, e.b
        if action == SHOW_RECORD_START:
            if self._proxy_recorder is not None:
                self._proxy_recorder.close()
                self._proxy_recorder = None
            try:
                self._proxy_recorder = self._recorder_factory()
            except Exception as exc:
                msg = f"麦克风不可用，无法开始录音：{exc}"
                self.log(msg)
                if self.on_error:
                    self.on_error(msg)
                return
            self._proxy_seq = seq
            self._set_main_state(2)  # RECORDING，与真实挂坠录音中保持一致
            self.log("挂坠开始录音")
        elif action in (SHOW_RECORD_STOP, SHOW_RECORD_LIMIT):
            rec, self._proxy_recorder = self._proxy_recorder, None
            self._proxy_seq = None
            if rec is None:
                return
            try:
                pcm = rec.finish()
            except Exception as exc:
                self._set_main_state(1)
                msg = f"录音结束读取失败：{exc}"
                self.log(msg)
                if self.on_error:
                    self.on_error(msg)
                return
            target_ms = min(30000, duration_ms)
            if target_ms < 300:
                self._set_main_state(1)
                self.log("录音不足 300 毫秒，已丢弃（TOO_SHORT）")
                return
            target_bytes = (target_ms * RATE * 2 // 1000) & ~1
            if len(pcm) > target_bytes:
                # 裁掉多出的头尾，保留与挂坠计时一致的长度
                extra = (len(pcm) - target_bytes) & ~1
                head_trim = (extra // 2) & ~1
                pcm = pcm[head_trim:head_trim + target_bytes]
            pcm = pcm[:len(pcm) & ~1]
            if len(pcm) < MIN_PCM:
                self._set_main_state(1)
                self.log("录音不足 300 毫秒，已丢弃（TOO_SHORT）")
                return
            self._set_main_state(3)  # FINALIZING
            self.log("挂坠结束录音")
            if self._proxy_task and not self._proxy_task.done():
                self._proxy_task.cancel()
            clip_id = self.db.reserve_proxy_clip_id(self.key)
            self._proxy_task = asyncio.create_task(self._proxy_upload(clip_id, pcm))

    async def _proxy_upload(self, clip_id, pcm: bytes):
        size = len(pcm)
        crc = crc32(pcm)
        wav = self.db.root / "received" / self.key / f"clip_{clip_id}.wav"
        self._proxy_clip_id = clip_id
        self.db.create_proxy_clip(self.key, clip_id, size, crc, wav)
        self._set_main_state(5)  # UPLOADING
        self.changed()
        try:
            speed = self.proxy_fake_speed
            if speed > 0:
                # 约 0.5 秒准备 + 每秒音频 0.4~0.6 秒传输（带随机抖动）
                await asyncio.sleep(random.uniform(0.45, 0.55) * speed)
                if self.link.lost.is_set():
                    raise asyncio.CancelledError
                dur_s = size / (RATE * 2)
                total_t = dur_s * random.uniform(0.4, 0.6) * speed
                steps = max(6, min(28, int(total_t / 0.12) + 4))
                weights = [random.uniform(0.6, 1.4) for _ in range(steps)]
                w_sum = sum(weights)
                done_bytes = 0
                for idx, w in enumerate(weights, 1):
                    await asyncio.sleep(total_t * (w / w_sum))
                    if self.link.lost.is_set():
                        raise asyncio.CancelledError
                    done_bytes = size if idx == steps else min(size - 2, (int(size * idx / steps) & ~1))
                    self.db.clip_state(self.key, clip_id, RECEIVING, done_bytes)
                    self.changed()
            if self.link.lost.is_set():
                raise asyncio.CancelledError
            atomic_write(wav, wav_header(size) + pcm)
            self.db.clip_state(self.key, clip_id, COMPLETE, size)
            self._set_main_state(1)  # IDLE
            self.log(f"录音 #{clip_id} 已传到电脑")
            self.changed()
        except asyncio.CancelledError:
            self.db.delete_clip(self.key, clip_id)
            self._set_main_state(1)
            self.changed()
            raise
        finally:
            if self._proxy_clip_id == clip_id:
                self._proxy_clip_id = None

    def cleanup_proxy(self):
        if self._proxy_recorder is not None:
            with suppress(Exception):
                self._proxy_recorder.close()
            self._proxy_recorder = None
        if self._proxy_task and not self._proxy_task.done():
            self._proxy_task.cancel()
        if self._proxy_clip_id is not None:
            with suppress(Exception):
                self.db.delete_clip(self.key, self._proxy_clip_id)
            self._proxy_clip_id = None

    async def run(self):
        try:
            await self.transport.subscribe(self.link.notification, self.audio)
            await self.cmd(Op.SESSION_HELLO, a=2, until=lambda e: e.kind == Kind.PLAYLIST)
            if "bits" not in self.status:
                raise ConnectionError("握手缺少 STATUS 通知")
            self.handshake_done = True
            while self.hellos:
                await self.cmd(Op.ACK_HELLO, self.hellos.popleft())
            if self.is_showcase:
                await self.query_showcase()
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
        finally:
            self.cleanup_proxy()

    def pause(self):
        self.pause_requested = True
        if self.audio_q is not None and not self.audio_q.full():
            self.audio_q.put_nowait(None)

    async def resume(self):
        self.paused_id = None
        await self.cmd(Op.LIST_CLIP)
        self.wake.set()
