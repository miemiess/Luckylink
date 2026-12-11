import struct
import wave
from io import BytesIO

import pytest

from app.protocol import Kind, Op, audio, control, crc32, event, parse_audio, payload_limit, wav_header


@pytest.mark.parametrize("args,vector", [
    ((Op.SESSION_HELLO, 1, 0, 2), "0201010000000000020000000000000000000000"),
    ((Op.ACK_HELLO, 2, 42), "020302002a000000000000000000000000000000"),
    ((Op.AUDIO_ACK, 3, 7, 6), "0212030007000000060000000000000000000000"),
    ((Op.APP_HELLO, 4, 5), "0221040005000000000000000000000000000000"),
    ((Op.ACK_HELLO_RESULT, 8, 5), "0222080005000000000000000000000000000000"),
    ((Op.MSG_BEGIN, 5, 3, 32000, 0x12345678, 8), "0240050003000000007d00007856341208000000"),
    ((Op.SET_PLAY_MODE, 6, 0, 1), "0245060000000000010000000000000000000000"),
    ((Op.MSG_COMMIT, 7, 3, 32000, 0x12345678), "0241070003000000007d00007856341200000000"),
    ((Op.MSG_MOVE, 9, 3, 0, 12), "0246090003000000000000000c00000000000000"),
    ((Op.RGB_TEST, 10, 0, 1, 3000), "02500a000000000001000000b80b000000000000"),
    ((Op.RGB_TEST, 11, 0, 0, 0), "02500b0000000000000000000000000000000000"),
])
def test_control_vectors(args, vector):
    assert control(2, *args) == bytes.fromhex(vector)


@pytest.mark.parametrize("vector,expected", [
    ("02820000010000002a00000040e20100d80e0000", (Kind.HELLO, 1, 42, 123456, 3800)),
    ("028a000007000000030000000600000000000000", (Kind.RX_ACK, 7, 3, 6, 0)),
    ("028800000800000003000000e803000001000000", (Kind.PLAYBACK_STARTED, 8, 3, 1000, 1)),
    ("028e000009000000050000000000000078000000", (Kind.APP_HELLO_RESULT, 9, 5, 0, 120)),
])
def test_event_vectors(vector, expected):
    e = event(bytes.fromhex(vector), 2)
    assert (e.kind, e.seq, e.obj, e.a, e.b) == expected


@pytest.mark.parametrize("ident,vector", [(7, "07000000000000000000e80318fc"), (3, "03000000000000000000e80318fc")])
def test_audio_vectors(ident, vector):
    data = struct.pack("<3h", 0, 1000, -1000)
    assert audio(ident, 0, data, 23) == bytes.fromhex(vector)
    assert parse_audio(bytes.fromhex(vector), 23) == (ident, 0, data)


def test_crc_and_wave():
    assert crc32(b"123456789") == 0xcbf43926
    assert (payload_limit(23), payload_limit(247), payload_limit(512)) == (12, 236, 236)
    header = wav_header(9600)
    assert len(header) == 44
    with wave.open(BytesIO(header + bytes(9600))) as wav:
        assert wav.getparams()[:4] == (1, 2, 16000, 4800)


@pytest.mark.parametrize("fn,args", [(event, (bytes(19), 2)), (event, (bytes(20), 2)),
    (control, (2, Op.PING, 0)), (control, (1, Op.MSG_LIST, 1)), (control, (1, Op.PING, 1)),
    (control, (3, Op.PING, 1)),
    (parse_audio, (bytes(7), 23)), (audio, (1, 1, bytes(2), 23)),
    (audio, (1, 0, bytes(13), 23)), (audio, (0, 0, bytes(4), 23))])
def test_invalid(fn, args):
    with pytest.raises(ValueError):
        fn(*args)


def test_read_battery_control_and_results():
    # 文档 6.1 帧示例（tx_id 12）
    frame = control(2, Op.READ_BATTERY, 12)
    assert frame == bytes.fromhex("02 54 0c 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00")

    ok_raw = struct.pack("<BBBBIIII", 2, Kind.RESULT, 0, 0, 1, 12, Op.READ_BATTERY, 3950)
    ev_ok = event(ok_raw, 2)
    assert (ev_ok.kind, ev_ok.status, ev_ok.obj, ev_ok.a, ev_ok.b) == (Kind.RESULT, 0, 12, Op.READ_BATTERY, 3950)

    unsup_raw = struct.pack("<BBBBIIII", 2, Kind.RESULT, 0, 13, 2, 13, Op.READ_BATTERY, 0)
    ev_unsup = event(unsup_raw, 2)
    assert (ev_unsup.status, ev_unsup.b) == (13, 0)

    io_raw = struct.pack("<BBBBIIII", 2, Kind.RESULT, 0, 10, 3, 14, Op.READ_BATTERY, 4820)
    ev_io = event(io_raw, 2)
    assert (ev_io.status, ev_io.b) == (10, 4820)

