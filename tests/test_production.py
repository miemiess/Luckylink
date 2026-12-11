import asyncio
import csv
import struct

import pytest

from app import production_test as pt
from app.protocol import Event, Kind, Op, event


def u(value):
    return value & 0xFFFFFFFF


GOOD = {
    pt.Item.SYS_INFO: [(4 << 20, 2 | (2 << 16)), (1, 5000), (200_000, 150_000), (0, 0), (0, 0)],
    pt.Item.PARTITIONS: [(4 << 20, 0), (0x20000, 0x100000), (0x120000, 0x100000), (0xF0000, 0xF0000)],
    pt.Item.NVS: [(0, 1200)],
    pt.Item.FLASH: [(0xEF000, 0), (20_000, 10_000), (2_000, 0)],
    pt.Item.RSSI: [(u(-50), 0)],
    pt.Item.REC_LED: [(2, 0)],
    pt.Item.LOOPBACK: [(u(-9000), u(-3000)), (u(-7000), u(-2500))],
}


class FakeSession:
    def __init__(self, device, overrides=None, battery=True):
        self.device, self.overrides, self.battery = device, overrides or {}, battery
        self.info = {"protocol": 2, "hw": "luckylink-pcb-v1", "fw": "0.3.0", "device_id": "ab" * 16}
        self.transport = type("T", (), {"mtu": 247})()
        self.ops = []
        self.seq = 0
        self.cal = None

    def fields(self, item, a, b):
        if item in self.overrides:
            return self.overrides[item]
        if item == pt.Item.MIC:
            if a == 1000:
                return ST_OK, [(u(-7000), 300), (u(5), 0), (10, 16000), (u(-6500), 0)]
            return ST_OK, [(u(-4000), 20000), (u(3), 0), (0, 48000), (u(-2000), 0)]
        if item in (pt.Item.BATTERY, pt.Item.BAT_CAL, pt.Item.BAT_LOAD):
            if not self.battery:
                return pt.ST_UNSUPPORTED, []
            if item == pt.Item.BAT_CAL:
                self.cal = a
            if item == pt.Item.BAT_LOAD:
                return ST_OK, [(3900, 3800)]
            mv = self.cal or 3920
            return ST_OK, [(3900, mv), (10000 if not self.cal else 10050, 0), (int(bool(self.cal)), 1)]
        if item in (pt.Item.RGB, pt.Item.TONE):
            return ST_OK, [(a, b)]
        return ST_OK, GOOD[item]

    async def cmd(self, op, obj=0, a=0, b=0, c=0):
        self.ops.append((op, obj, a, b, c))
        if op == Op.TEST_RUN:
            status, fields = self.fields(obj, a, b)
            asyncio.get_running_loop().call_soon(self.report, obj, status, fields)
        return Event(2, Kind.RESULT, 0, 0, 0, 1, op, a)

    def report(self, item, status, fields):
        fields = fields or [(0, 0)]
        for i, (a, b) in enumerate(fields):
            final = 0x80000000 if i == len(fields) - 1 else 0
            self.seq += 1
            self.device.feed(Event(2, Kind.TEST_REPORT, 0, status, self.seq, item | i << 8 | final, a, b))


ST_OK = pt.ST_OK


class FakeOperator(pt.Operator):
    def __init__(self, device, answers=None):
        self.device, self.answers = device, answers or {}
        self.texts = []

    def prompt(self, text, choices, number=None):
        self.texts.append(text)
        future = asyncio.get_running_loop().create_future()
        loop = asyncio.get_running_loop()
        if choices == (pt.SKIP,):
            if "复位键" in text:
                return future
            want = 4 if "BOOT" in text else 3 if "同时" in text else 1 if "按键1" in text else 2
            loop.call_later(.01, self.device.inputs.put_nowait, (want, want, 1))
            loop.call_later(1.7 if want == 3 else .02, self.device.inputs.put_nowait, (0, want, 2))
            return future
        for key, answer in self.answers.items():
            if key in text:
                future.set_result(answer)
                return future
        if number is not None:
            future.set_result(("比对", number + 10))
        else:
            future.set_result((choices[0], None))
        return future


def make(overrides=None, battery=True, answers=None):
    device = pt.DeviceLink(lambda: session)

    async def reconnect(timeout):
        await asyncio.sleep(0)
    device.reconnect = reconnect
    session = FakeSession(device, overrides, battery)
    operator = FakeOperator(device, answers)
    events = []
    runner = pt.Runner(device, operator, events.append, lambda text: None)
    return runner, session, operator, events


def test_full_run_passes_and_reports():
    runner, session, operator, events = make()
    asyncio.run(runner.execute(range(len(pt.STEPS))))
    states = {i: r.state for i, r in runner.results.items()}
    assert all(s == pt.PASS for s in states.values()), {pt.STEPS[i].title: (s, runner.results[i].note)
                                                        for i, s in states.items() if s != pt.PASS}
    assert runner.overall() == pt.PASS and runner.failed_mask() == 0
    assert session.ops[0][:3] == (Op.TEST_MODE, 0, pt.MODE_ENTER)
    assert any(op[0] == Op.RGB_TEST and op[2] == 0 for op in session.ops)   # 彩虹最后关闭
    assert len([e for e in events if e["type"] == "step" and e["state"] == "进行中"]) == len(pt.STEPS)


def test_failures_are_collected_in_mask():
    overrides = {
        pt.Item.LOOPBACK: (ST_OK, [(u(-9000), u(-8000)), (u(-7000), u(-6900))]),
        pt.Item.FLASH: (pt.ST_CRC, [(0xEF000, 12), (1, 1), (1, 0)]),
    }
    runner, *_ = make(overrides, answers={"录音灯": (pt.FAIL, None)})
    steps = [i for i, s in enumerate(pt.STEPS) if s.title in ("Flash 擦写", "录音灯 LED3", "声学回环")]
    asyncio.run(runner.execute(steps))
    assert {runner.results[i].state for i in steps} == {pt.FAIL}
    assert runner.failed_mask() == sum(1 << i for i in steps)
    assert runner.overall() == pt.FAIL


def test_battery_disabled_is_not_a_failure():
    runner, *_ = make(battery=False)
    steps = [i for i, s in enumerate(pt.STEPS) if s.title in ("电池电压", "带载压降")]
    asyncio.run(runner.execute(steps))
    assert [runner.results[i].state for i in steps] == [pt.NA, pt.NA]
    assert runner.overall() == pt.PASS


def test_battery_calibration_writes_reference():
    runner, session, *_ = make(answers={"万用表": ("比对并校准", 3950)})
    index = next(i for i, s in enumerate(pt.STEPS) if s.title == "电池电压")
    asyncio.run(runner.execute([index]))
    assert (Op.TEST_RUN, pt.Item.BAT_CAL, 3950, 0, 0) in session.ops
    assert runner.results[index].state == pt.PASS


def test_wrong_key_fails():
    runner, session, operator, _ = make()
    index = next(i for i, s in enumerate(pt.STEPS) if s.title.startswith("按键1"))

    def prompt(text, choices, number=None):
        future = asyncio.get_running_loop().create_future()
        loop = asyncio.get_running_loop()
        loop.call_later(.01, runner.device.inputs.put_nowait, (3, 3, 1))     # 两个键一起
        loop.call_later(.02, runner.device.inputs.put_nowait, (0, 3, 1))
        return future
    operator.prompt = prompt
    asyncio.run(runner.execute([index]))
    assert runner.results[index].state == pt.FAIL and "按键2" in runner.results[index].note


def test_finish_sends_result_and_saves_csv(tmp_path):
    runner, session, *_ = make(overrides={pt.Item.RSSI: (ST_OK, [(u(-90), 0)])})
    index = next(i for i, s in enumerate(pt.STEPS) if s.title == "BLE 信号")

    async def go():
        await runner.execute([index])
        return await runner.finish(reset=True)
    overall = asyncio.run(go())
    assert overall == pt.FAIL
    op, stamp, mode, result, mask = session.ops[-1]
    assert (op, mode, result, mask) == (Op.TEST_MODE, pt.MODE_EXIT_RESET, pt.RESULT_FAIL, 1 << index)
    assert stamp > 1_700_000_000
    path = runner.save(tmp_path, dict(session.info, name="LuckyLink-ABCD"), overall, True)
    rows = list(csv.reader(path.open(encoding="utf-8-sig")))
    assert rows[3][:2] == ["总结果", pt.FAIL]
    assert rows[6 + index][4] == pt.FAIL


def test_test_events_parse():
    frame = struct.pack("<BBBBIIII", 2, 0x92, 0, 0, 7, 0x80000105, 1, 2)
    e = event(frame, 2)
    assert e.kind == Kind.TEST_REPORT and e.obj & 0xFF == 5 and e.obj >> 31
    assert event(struct.pack("<BBBBIIII", 2, 0x93, 0, 0, 8, 1, 1, 3), 2).kind == Kind.TEST_INPUT
    assert event(struct.pack("<BBBBIIII", 2, 0x91, 0, 0, 9, 1, 0, 0), 2).kind == Kind.OTA_PROGRESS
