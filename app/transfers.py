import asyncio
import os
from pathlib import Path

from .link import Rejected
from .protocol import (Kind, Op, audio, crc32, parse_audio, payload_limit, wav_header)
from .storage import (COMPLETE, PAUSED, RECEIVING, SENDING, WAIT_COMMIT, atomic_write)


class Busy(Exception):
    """挂坠需先完成上行。"""


class Paused(Exception):
    """用户或挂坠暂停传输。"""


class TransferError(ValueError):
    pass


def receipt(kind, ident, size, crc):
    return lambda e: (e.kind, e.obj, e.a, e.b) == (kind, ident, size, crc)


async def commit_clip(s, ident, size, crc, part):
    await s.cmd(Op.COMMIT_CLIP, ident, size, crc, until=receipt(Kind.CLIP_COMMITTED, ident, size, crc))
    s.db.clip_state(s.key, ident, COMPLETE, size)
    Path(part).unlink(missing_ok=True)
    s.log(f"录音 #{ident} 已传到电脑")


async def download(s, meta):
    ident, size, crc = meta
    window = s.window
    for attempt in range(3):
        part, wav, offset = s.db.prepare_clip(s.key, ident, size, crc)
        s.audio_q = asyncio.Queue(maxsize=128)
        try:
            if offset < size:
                await s.cmd(Op.START_UPLOAD, ident, offset, window)
                with part.open("r+b") as stream:
                    await receive_pcm(s, stream, ident, size, offset, window)
            pcm = part.read_bytes()
            if len(pcm) == size and crc32(pcm) == crc:
                atomic_write(wav, wav_header(size) + pcm)
                s.db.clip_state(s.key, ident, WAIT_COMMIT, size)
                await commit_clip(s, ident, size, crc, part)
                return
            await s.cmd(Op.PAUSE_UPLOAD, ident)
            s.db.clip_state(s.key, ident, PAUSED, 0)
            part.unlink(missing_ok=True)
            s.log(f"录音 #{ident} CRC 不一致，将从头接收")
        finally:
            s.audio_q = None
    raise TransferError("连续三次录音 CRC 校验失败")


async def receive_pcm(s, stream, ident, size, offset, window):
    count = 0
    last_ack = offset
    clock = asyncio.get_running_loop().time
    progress_at = clock()
    while offset < size:
        if s.pause_requested:
            raise Paused()
        if clock() - progress_at > 5 * s.ack_timeout:
            raise TransferError("上行连续五个窗口没有进展")
        try:
            packet = await asyncio.wait_for(s.audio_q.get(), s.ack_timeout)
        except TimeoutError:
            packet = b""  # 最后一包或整个窗口丢失，重报连续点。
        need_ack = not packet
        if packet is None:
            raise Paused()
        if packet:
            obj, start, pcm = parse_audio(packet, s.transport.mtu)
            if obj != ident or start + len(pcm) > size:
                raise TransferError("音频包编号错误或越界")
            if start == offset:
                stream.seek(offset)
                stream.write(pcm)
                offset += len(pcm)
                count += 1
                progress_at = clock()
            elif start < offset:
                stream.seek(start)
                if start + len(pcm) > offset or stream.read(len(pcm)) != pcm:
                    raise TransferError("重复音频包与已写入内容冲突")
                need_ack = True
            else:
                need_ack = True
        if count >= (window + 1) // 2 or need_ack or offset == size:
            if offset != last_ack:
                stream.flush()
                os.fsync(stream.fileno())
                s.db.clip_state(s.key, ident, RECEIVING, offset)
                last_ack = offset
                s.changed()
            await s.cmd(Op.AUDIO_ACK, ident, offset)
            count = 0


async def send_message(s, row):
    ident, size, crc = (row[k] for k in ("msg_id", "total_bytes", "crc32"))
    pcm = Path(row["pcm_path"]).read_bytes()
    if len(pcm) != size or crc32(pcm) != crc:
        raise TransferError("本地留言文件大小或校验值已改变")
    window = s.window
    s.db.message_state(s.key, ident, SENDING)
    s.changed()
    for attempt in range(3):
        s.rx_id, s.rx_q = ident, asyncio.Queue()
        try:
            await s.cmd(Op.MSG_BEGIN, ident, size, crc, window)
            first = await next_ack(s, 10)
            if first.kind == Kind.MSG_STORED:
                if not receipt(Kind.MSG_STORED, ident, size, crc)(first):
                    raise TransferError("重复提交回执与本地留言不匹配")
                return
            if first.a > size or first.a % 2:
                raise TransferError("挂坠返回了无效的续传偏移")
            await send_windows(s, ident, pcm, first.a, window)
            await s.cmd(Op.MSG_COMMIT, ident, size, crc, until=receipt(Kind.MSG_STORED, ident, size, crc))
            return
        except Rejected as exc:
            if exc.code == 5:
                raise Busy() from exc
            if exc.code != 9 or attempt == 2:
                raise
            s.log(f"留言 #{ident} CRC 校验失败，将重新发送")
            s.db.message_state(s.key, ident, SENDING, 0)
        finally:
            s.rx_id, s.rx_q = None, None


async def next_ack(s, timeout):
    item = await asyncio.wait_for(s.rx_q.get(), timeout)
    if item is None or s.down_blocked:
        raise Busy()
    return item


async def send_windows(s, ident, pcm, acked, window):
    chunk = min(payload_limit(s.transport.mtu), s.write_limit)
    cursor = high_water = acked
    ends = []
    retries = 0
    clock = asyncio.get_running_loop().time
    deadline = clock() + s.ack_timeout
    s.db.message_state(s.key, ident, SENDING, acked)
    while acked < len(pcm):
        while cursor < len(pcm) and len(ends) < window:
            if s.down_blocked:
                raise Busy()
            data = pcm[cursor:cursor + chunk]
            packet = audio(ident, cursor, data, s.transport.mtu)
            s.raw("→ RX_AUDIO", packet[:8], f"留言 #{ident} 偏移 {cursor}，{len(data)} 字节")
            if not s.drop("down"):
                try:
                    await s.transport.write_audio(packet)
                except Exception as exc:
                    s.link.fail(f"蓝牙音频写入中断：{exc}")
                    raise
            cursor += len(data)
            ends.append(cursor)
            high_water = max(high_water, cursor)
        try:
            remaining = deadline - clock()
            if remaining <= 0:
                raise TimeoutError
            ack = await next_ack(s, remaining)
        except TimeoutError:
            retries += 1
            if retries >= 5:
                raise TransferError("下行连续五次未获进展，保留文件供续传") from None
            cursor = acked
            ends.clear()
            deadline = clock() + s.ack_timeout
            continue
        # 合并已经排队的 ACK，避免旧回执使刚推进的窗口反复回退。
        acks = [ack]
        while not s.rx_q.empty():
            acks.append(await next_ack(s, s.ack_timeout))
        if any(item.kind != Kind.RX_ACK or item.a > high_water or item.a % 2 for item in acks):
            raise TransferError("挂坠返回了越界或无效的 RX_ACK")
        next_offset = max(item.a for item in acks)
        if next_offset > acked:
            acked = next_offset
            cursor = max(cursor, acked)
            ends = [end for end in ends if end > acked]
            deadline = clock() + s.ack_timeout
            retries = 0
            s.db.message_state(s.key, ident, SENDING, acked)
            s.changed()
        elif next_offset == acked:
            cursor = acked
            ends.clear()
