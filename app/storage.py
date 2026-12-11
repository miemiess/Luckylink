"""SQLite 连接仅在创建它的后台线程使用。"""
import os
import sqlite3
import time
from pathlib import Path

from .protocol import MAX_MSG_ID, MIN_PCM, MAX_PCM, crc32, parse_device_profile, validate_info

QUEUED, SENDING, SENT, PLAYED, DELETED, FAILED = (
    "排队", "传输中", "在挂坠列表中", "已播放", "已删除", "失败，可续传"
)
PLAYING, ABSENT = "正在播放", "已播放或已删除"
RENUMBERED = "已重新编号"
RECEIVING, WAIT_COMMIT, COMPLETE, PAUSED = "正在接收", "等待提交回执", "已传到电脑", "已暂停"
CANCELLED = "已取消"


def atomic_write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    temp = path.with_suffix(path.suffix + ".tmp")
    with temp.open("wb") as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())
    temp.replace(path)


class Store:
    def __init__(self, root: Path):
        self.root = root.resolve()
        self.root.mkdir(parents=True, exist_ok=True)
        self.db = sqlite3.connect(self.root / "luckylink.db")
        self.db.row_factory = sqlite3.Row
        self.db.executescript("""
            PRAGMA journal_mode=WAL;
            CREATE TABLE IF NOT EXISTS device (
                device_id TEXT PRIMARY KEY, name TEXT, fw TEXT, last_seen REAL,
                play_enabled INTEGER DEFAULT 1, next_msg_id INTEGER DEFAULT 1,
                next_app_hello_id INTEGER DEFAULT 1, capacity INTEGER, slots INTEGER,
                address TEXT, protocol INTEGER);
            CREATE TABLE IF NOT EXISTS hello (
                device_id TEXT, event_id INTEGER, device_uptime INTEGER, received_at REAL,
                battery_mv INTEGER, PRIMARY KEY(device_id,event_id));
            CREATE TABLE IF NOT EXISTS clip (
                device_id TEXT, clip_id INTEGER, total_bytes INTEGER, crc32 INTEGER,
                part_path TEXT, wav_path TEXT, next_offset INTEGER, state TEXT,
                PRIMARY KEY(device_id,clip_id));
            CREATE TABLE IF NOT EXISTS app_hello (
                device_id TEXT, app_hello_id INTEGER, created_at REAL, state TEXT,
                waited_s INTEGER,
                PRIMARY KEY(device_id,app_hello_id));
            CREATE TABLE IF NOT EXISTS message (
                device_id TEXT, msg_id INTEGER, total_bytes INTEGER, crc32 INTEGER,
                pcm_path TEXT, acked_offset INTEGER, state TEXT, last_synced_at REAL,
                PRIMARY KEY(device_id,msg_id));
            CREATE TABLE IF NOT EXISTS playlist (
                device_id TEXT, msg_id INTEGER, total_bytes INTEGER, remote_state INTEGER,
                position INTEGER, PRIMARY KEY(device_id,msg_id));
        """)
        with self.db:
            columns = {row["name"] for row in self.db.execute("PRAGMA table_info(app_hello)")}
            if "waited_s" not in columns:
                self.db.execute("ALTER TABLE app_hello ADD COLUMN waited_s INTEGER")
            self.db.execute("UPDATE app_hello SET state='待确认' WHERE state='已提示'")
            device_columns = {row["name"] for row in self.db.execute("PRAGMA table_info(device)")}
            if "list_version" not in device_columns:
                self.db.execute("ALTER TABLE device ADD COLUMN list_version INTEGER")
            for col, col_type in (("last_battery_mv", "INTEGER"), ("last_battery_at", "REAL"),
                                  ("last_battery_state", "TEXT"), ("last_battery_status", "INTEGER"),
                                  ("next_proxy_clip_id", "INTEGER DEFAULT 1000001"),
                                  ("variant", "TEXT DEFAULT 'std'"), ("mic", "INTEGER DEFAULT 1")):
                if col not in device_columns:
                    self.db.execute(f"ALTER TABLE device ADD COLUMN {col} {col_type}")
            message_columns = {row["name"] for row in self.db.execute("PRAGMA table_info(message)")}
            if "replaces_id" not in message_columns:
                self.db.execute("ALTER TABLE message ADD COLUMN replaces_id INTEGER")
            if "is_default" not in message_columns:
                self.db.execute("ALTER TABLE message ADD COLUMN is_default INTEGER DEFAULT 0")
            clip_columns = {row["name"] for row in self.db.execute("PRAGMA table_info(clip)")}
            if "is_proxy" not in clip_columns:
                self.db.execute("ALTER TABLE clip ADD COLUMN is_proxy INTEGER DEFAULT 0")
            self.db.execute("UPDATE message SET state=? WHERE state='已传到挂坠'", (SENT,))
            self.db.execute("UPDATE message SET state=? WHERE state='挂坠已删除'", (ABSENT,))

    def rows(self, sql, *args):
        return [dict(row) for row in self.db.execute(sql, args)]

    def execute(self, sql, *args):
        with self.db:
            return self.db.execute(sql, args)

    def register(self, info, address, name):
        validate_info(info, info["protocol"])
        inbox = info.get("inbox", {})
        prof = parse_device_profile(info)
        self.execute("""INSERT INTO device(device_id,name,fw,last_seen,capacity,slots,address,protocol,variant,mic)
            VALUES(?,?,?,?,?,?,?,?,?,?) ON CONFLICT(device_id) DO UPDATE SET
            name=excluded.name, fw=excluded.fw, last_seen=excluded.last_seen,
            capacity=excluded.capacity, slots=excluded.slots, address=excluded.address,
            protocol=excluded.protocol, variant=excluded.variant, mic=excluded.mic""",
            info["device_id"], name, info.get("fw", "未知"),
            time.time(), inbox.get("capacity_bytes", 0), inbox.get("max_msgs", 8), address,
            info["protocol"], prof.variant, int(prof.mic))

    def device(self, key):
        rows = self.rows("SELECT * FROM device WHERE device_id=?", key)
        return rows[0] if rows else {}

    def save_battery(self, key, mv, status_code, main_state, read_at=None):
        self.execute("""UPDATE device SET last_battery_mv=?, last_battery_at=?,
            last_battery_state=?, last_battery_status=? WHERE device_id=?""",
            mv, time.time() if read_at is None else read_at, main_state, status_code, key)

    def hello(self, key, e):
        return self.execute("INSERT OR IGNORE INTO hello VALUES(?,?,?,?,?)",
                            key, e.obj, e.a, time.time(), e.b).rowcount

    def reserve(self, key, column, minimum=1):
        assert column in ("next_msg_id", "next_app_hello_id")
        # 下行留言 msg_id 必须避开 >= 0xFFFF0000 的内置语音保留区间
        limit = MAX_MSG_ID if column == "next_msg_id" else 4294967295
        if minimum > limit:
            raise ValueError("留言编号超出允许范围（须小于 0xFFFF0000）")
        with self.db:
            result = self.db.execute(f"""UPDATE device SET {column}=max({column},?)+1
                WHERE device_id=? AND max({column},?)<=? RETURNING {column}-1""",
                (minimum, key, minimum, limit)).fetchone()
            if result is None:
                raise ValueError("设备编号不存在或对象编号已用尽")
            return result[0]

    def queue_hello(self, key):
        ident = self.reserve(key, "next_app_hello_id")
        self.execute("""INSERT INTO app_hello(device_id,app_hello_id,created_at,state)
                        VALUES(?,?,?,?)""", key, ident, time.time(), QUEUED)

    def hello_result(self, key, e):
        if not e.obj or e.a not in (0, 1) or e.status:
            raise ValueError("家人问候结果无效")
        state = ("已确认", "超时")[e.a]
        with self.db:
            old = self.db.execute("""SELECT state,waited_s FROM app_hello
                WHERE device_id=? AND app_hello_id=?""", (key, e.obj)).fetchone()
            if old and old["state"] in ("已确认", "超时"):
                if (old["state"], old["waited_s"]) != (state, e.b):
                    raise ValueError("重复的家人问候结果内容不一致")
                return False
            # 重连补发可能包含本机从未记录的问候，保留未知的创建时间。
            self.db.execute("""INSERT INTO app_hello(device_id,app_hello_id,state,waited_s)
                VALUES(?,?,?,?) ON CONFLICT(device_id,app_hello_id) DO UPDATE SET
                state=excluded.state, waited_s=excluded.waited_s""", (key, e.obj, state, e.b))
            self.db.execute("""UPDATE app_hello SET state='已结束（后续问候已有结果）'
                WHERE device_id=? AND app_hello_id<? AND state='待确认'""", (key, e.obj))
            self.db.execute("""UPDATE app_hello SET state='已过期'
                WHERE device_id=? AND app_hello_id<? AND state=?""", (key, e.obj, QUEUED))
            self.db.execute("UPDATE device SET next_app_hello_id=max(next_app_hello_id,?) WHERE device_id=?",
                            (e.obj + 1, key))
        return True

    def latest_hello(self, key):
        items = self.rows("""SELECT * FROM app_hello WHERE device_id=? AND state=?
                             ORDER BY app_hello_id DESC""", key, QUEUED)
        if not items:
            return None
        latest = items[0]
        self.execute("""UPDATE app_hello SET state='已过期' WHERE device_id=? AND state=?
                        AND (app_hello_id<>? OR created_at<?)""", key, QUEUED,
                     latest["app_hello_id"], time.time() - 600)
        return latest["app_hello_id"] if latest["created_at"] >= time.time() - 600 else None

    def available(self, key):
        # 已完成或删除的历史不占挂坠容量，本机待发项提前预留空间。
        used = self.rows("""SELECT count(*) n, coalesce(sum(total_bytes),0) size FROM message
            WHERE device_id=? AND state NOT IN (?,?,?,?,?)""",
            key, PLAYED, DELETED, CANCELLED, ABSENT, RENUMBERED)[0]
        dev = self.device(key)
        return max(0, dev["capacity"] - used["size"]), max(0, dev["slots"] - used["n"])

    def reserve_proxy_clip_id(self, key):
        """为展示版电脑代录分配独立编号空间（>= 1000001），不与真实 clip_id 冲突。"""
        with self.db:
            result = self.db.execute("""UPDATE device
                SET next_proxy_clip_id=max(coalesce(next_proxy_clip_id,1000001),1000001)+1
                WHERE device_id=? RETURNING next_proxy_clip_id-1""", (key,)).fetchone()
            if result is None:
                raise ValueError("设备编号不存在")
            return result[0]

    def enqueue(self, key, pcm, minimum_id=1, is_default=False, allow_evict=False):
        if not MIN_PCM <= len(pcm) <= MAX_PCM or len(pcm) % 2:
            raise ValueError("留言须为 0.3 至 30 秒 PCM16")
        free, slots = self.available(key)
        if not allow_evict and (len(pcm) > free or slots == 0):
            raise ValueError("收件箱可用容量不足，请先删除留言（NO_SPACE）")
        ident = self.reserve(key, "next_msg_id", minimum_id)
        path = self.root / "outbox" / key / f"msg_{ident}.pcm"
        atomic_write(path, pcm)
        try:
            self.execute("""INSERT INTO message(device_id,msg_id,total_bytes,crc32,
                pcm_path,acked_offset,state,last_synced_at,is_default) VALUES(?,?,?,?,?,?,?,?,?)""",
                key, ident, len(pcm), crc32(pcm), str(path), 0, QUEUED, None, int(bool(is_default)))
        except BaseException:
            path.unlink(missing_ok=True)
            raise
        return ident

    def earliest_non_default_in_playlist(self, key):
        """返回挂坠播放列表中最早的一条非默认留言 msg_id，没有则返回 None。"""
        rows = self.rows("""SELECT p.msg_id FROM playlist p
            LEFT JOIN message m ON m.device_id=p.device_id AND m.msg_id=p.msg_id
            WHERE p.device_id=? AND p.remote_state<>0 AND coalesce(m.is_default,0)=0
            ORDER BY p.msg_id ASC LIMIT 1""", key)
        return rows[0]["msg_id"] if rows else None

    def create_proxy_clip(self, key, ident, size, crc, wav_path):
        self.execute("""INSERT OR REPLACE INTO clip(
            device_id,clip_id,total_bytes,crc32,part_path,wav_path,next_offset,state,is_proxy)
            VALUES(?,?,?,?,?,?,?,?,1)""",
            key, ident, size, crc, "", str(wav_path), 0, RECEIVING)

    def delete_clip(self, key, ident):
        self.execute("DELETE FROM clip WHERE device_id=? AND clip_id=?", key, ident)

    def renumber_message(self, key, row):
        """只修复 BEGIN 拒绝且从未确认数据的编号，每条留言最多自动修复一次。"""
        if row["acked_offset"] != 0 or row.get("replaces_id") is not None:
            raise ValueError("该留言已有传输进度或已经重新编号")
        pcm = Path(row["pcm_path"]).read_bytes()
        if len(pcm) != row["total_bytes"] or crc32(pcm) != row["crc32"]:
            raise ValueError("本地留言文件校验失败")
        minimum = max(int(time.time()), row["msg_id"] + 1)
        ident = self.reserve(key, "next_msg_id", minimum)
        path = self.root / "outbox" / key / f"msg_{ident}.pcm"
        atomic_write(path, pcm)
        try:
            with self.db:
                updated = self.db.execute("""UPDATE message SET state=? WHERE device_id=? AND msg_id=?
                    AND acked_offset=0 AND replaces_id IS NULL AND state IN (?,?,?)""",
                    (RENUMBERED, key, row["msg_id"], QUEUED, SENDING, FAILED))
                if not updated.rowcount:
                    raise ValueError("留言状态已变化，停止重新编号")
                self.db.execute("""INSERT INTO message(device_id,msg_id,total_bytes,crc32,
                    pcm_path,acked_offset,state,last_synced_at,replaces_id) VALUES(?,?,?,?,?,0,?,?,?)""",
                    (key, ident, len(pcm), row["crc32"], str(path), QUEUED, time.time(), row["msg_id"]))
        except BaseException:
            path.unlink(missing_ok=True)
            raise
        return ident

    def message_state(self, key, ident, state, offset=None):
        self.execute("""UPDATE message SET state=?, acked_offset=coalesce(?,acked_offset),
            last_synced_at=? WHERE device_id=? AND msg_id=?""", state, offset, time.time(), key, ident)

    def reconcile(self, key, items, version):
        now = time.time()
        with self.db:
            for row in self.rows("SELECT * FROM message WHERE device_id=?", key):
                if row["msg_id"] not in items and row["state"] in (SENT, PLAYING):
                    state = ABSENT
                    self.db.execute("UPDATE message SET state=?,last_synced_at=? WHERE device_id=? AND msg_id=?",
                                    (state, now, key, row["msg_id"]))
            self.db.execute("DELETE FROM playlist WHERE device_id=?", (key,))
            for ident, (size, remote, position) in items.items():
                state = (SENDING, SENT, PLAYING)[remote]
                self.db.execute("INSERT INTO playlist VALUES(?,?,?,?,?)",
                                (key, ident, size, remote, position))
                self.db.execute("""INSERT INTO message(device_id,msg_id,total_bytes,crc32,
                    pcm_path,acked_offset,state,last_synced_at) VALUES(?,?,?,NULL,NULL,?,?,?)
                    ON CONFLICT(device_id,msg_id) DO UPDATE SET state=excluded.state,
                    acked_offset=excluded.acked_offset, last_synced_at=excluded.last_synced_at""",
                    (key, ident, size, size if remote else 0, state, now))
            if items:
                self.db.execute("UPDATE device SET next_msg_id=max(next_msg_id,?) WHERE device_id=?",
                                (max(items) + 1, key))
            self.db.execute("UPDATE device SET list_version=? WHERE device_id=?", (version, key))

    def prepare_clip(self, key, ident, size, crc):
        if not ident or not MIN_PCM <= size <= MAX_PCM or size % 2:
            raise ValueError("挂坠上报的录音长度或编号无效")
        folder = self.root / "received" / key
        folder.mkdir(parents=True, exist_ok=True)
        part, wav = (folder / f"clip_{ident}.{ext}" for ext in ("part", "wav"))
        old = self.rows("SELECT * FROM clip WHERE device_id=? AND clip_id=?", key, ident)
        offset = 0
        if old and (size, crc) == (old[0]["total_bytes"], old[0]["crc32"]) and part.exists():
            offset = min(part.stat().st_size, old[0]["next_offset"], size)
            offset -= offset % 2
        with part.open("a+b") as stream:
            stream.truncate(offset)
        self.execute("""INSERT OR REPLACE INTO clip(
            device_id,clip_id,total_bytes,crc32,part_path,wav_path,next_offset,state,is_proxy)
            VALUES(?,?,?,?,?,?,?,?,0)""",
            key, ident, size, crc, str(part), str(wav), offset, RECEIVING)
        return part, wav, offset

    def clip_state(self, key, ident, state, offset):
        self.execute("UPDATE clip SET state=?, next_offset=? WHERE device_id=? AND clip_id=?",
                     state, offset, key, ident)

    def clear_all(self):
        """清空本地数据库与音频目录，用于重置上位机。"""
        import shutil
        with self.db:
            for table in ("playlist", "message", "app_hello", "clip", "hello", "device"):
                self.db.execute(f"DELETE FROM {table}")
        for sub in ("received", "outbox"):
            folder = self.root / sub
            if folder.exists():
                shutil.rmtree(folder, ignore_errors=True)
