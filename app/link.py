import asyncio
from typing import Protocol

from .protocol import Kind, Op, control, event, status_name


class Transport(Protocol):
    mtu: int

    async def subscribe(self, on_event, on_audio): ...
    async def write_control(self, data: bytes): ...
    async def write_audio(self, data: bytes): ...


class Rejected(RuntimeError):
    def __init__(self, code, opcode=None, arg1=0):
        command = ""
        if opcode is not None:
            try:
                command = f"（{Op(opcode).name}）"
            except ValueError:
                command = f"（0x{opcode:02X}）"
        super().__init__("挂坠拒绝" + command + "：" + status_name(code))
        self.code = code
        self.opcode = opcode
        self.arg1 = arg1


class Link:
    """单连接控制通道。RESULT 和后续通知可能在 GATT 写返回前全部到达。"""
    timeout = 2.0
    follow_timeout = 5.0

    def __init__(self, transport: Transport, version, receive, raw, log):
        self.transport, self.version = transport, version
        self.receive, self.raw, self.log = receive, raw, log
        self.lock = asyncio.Lock()
        self.tx = 0
        self.seq = None
        self.result = self.follow = None
        self.op = self.until = None
        self.lost = asyncio.Event()
        self.reason = "蓝牙连接已中断"

    def fail(self, reason):
        self.reason = str(reason)
        self.lost.set()

    def notification(self, data):
        if self.lost.is_set():
            return
        try:
            e = event(data, self.version)
            self.raw("← EVENT", data, f"{e.kind.name} id={e.obj} arg={e.a},{e.b} {status_name(e.status)}")
            if self.seq is not None and e.seq != (self.seq + 1) % 2**32:
                self.log(f"通知序号跳变 {self.seq} → {e.seq}")
                self.fail("设备通知丢失，重新连接以获取完整播放列表")
                return
            self.seq = e.seq
            if e.kind == Kind.RESULT:
                if self.result and not self.result.done() and (e.obj, e.a) == (self.tx, self.op):
                    self.result.set_result(e)
                return
            self.receive(e)
            if (self.follow and not self.follow.done() and self.result.done()
                    and self.result.result().status == 0 and self.until(e)):
                self.follow.set_result(e)
        except Exception as exc:
            self.fail(f"接收通知失败：{exc}")

    async def command(self, op, obj=0, a=0, b=0, c=0, *, until=None):
        async with self.lock:
            if self.lost.is_set():
                raise ConnectionError(self.reason)
            self.tx = self.tx % 65535 + 1
            frame = control(self.version, op, self.tx, obj, a, b, c)
            self.op, self.until = op, until
            loop = asyncio.get_running_loop()
            self.result = loop.create_future()
            self.follow = loop.create_future() if until else None
            try:
                for attempt in range(4):
                    try:
                        opname = Op(op).name
                    except ValueError:
                        opname = hex(op)
                    self.raw("→ CONTROL", frame, f"{opname} tx={self.tx} id={obj} arg={a},{b},{c}")
                    try:
                        async with asyncio.timeout(self.timeout):
                            await self.transport.write_control(frame)
                            reply = await asyncio.shield(self.result)
                        break
                    except TimeoutError:
                        if attempt == 3:
                            raise ConnectionError("控制命令连续超时，将重连并重新同步")
                        self.log(f"控制命令超时，使用原 tx={self.tx} 重发（{attempt + 1}/3）")
                if self.lost.is_set():
                    raise ConnectionError(self.reason)
                if reply.status:
                    raise Rejected(reply.status, op, reply.b)
                if op == Op.PING and reply.b != a:
                    raise ValueError("PING 返回的 nonce 不一致")
                if self.follow:
                    try:
                        follow = await asyncio.wait_for(self.follow, self.follow_timeout)
                        if self.lost.is_set():
                            raise ConnectionError(self.reason)
                        return follow
                    except TimeoutError:
                        raise ConnectionError("缺少命令后续通知，需要重新同步") from None
                return reply
            except Rejected:
                raise
            except asyncio.CancelledError:
                # 写可能已经生效，此连接不再分配新事务。
                self.fail("命令已中断，将重新同步")
                raise
            except Exception as exc:
                self.fail(exc)
                raise
            finally:
                self.result.cancel()
                if self.follow:
                    self.follow.cancel()
                self.result = self.follow = self.op = self.until = None
