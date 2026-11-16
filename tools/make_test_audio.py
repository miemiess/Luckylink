#!/usr/bin/env python3
"""生成下行留言用的测试音频和清单，放到 send/ 目录。

    python tools/make_test_audio.py

生成的 WAV 都是 16 位 PCM。大部分是 16 kHz 单声道（和挂坠的格式一致）；
另有一个 44.1 kHz 立体声文件，用来检查电脑端脚本的格式转换。
清单 send/messages.json 列出要发送的文件，供 luckylink_app.py --send-list 使用。
"""
import json
import math
import struct
import wave
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "send"

# 音名 -> 频率（Hz）
NOTES = {"C5": 523.25, "D5": 587.33, "E5": 659.25, "F5": 698.46, "G5": 783.99,
         "A5": 880.00, "B5": 987.77, "C6": 1046.50, "-": 0.0}


def tone(freq: float, ms: int, rate: int, volume: float = 0.3) -> list:
    """一个音符：正弦波，开头结尾各 10 ms 淡入淡出，避免咔哒声。"""
    count = rate * ms // 1000
    fade = rate // 100
    out = []
    for i in range(count):
        gain = min(1.0, i / fade, (count - 1 - i) / fade) if fade else 1.0
        value = math.sin(2 * math.pi * freq * i / rate) if freq else 0.0
        out.append(int(32767 * volume * gain * value))
    return out


def melody(notes: str, beat_ms: int, rate: int) -> list:
    samples = []
    for note in notes.split():
        samples += tone(NOTES[note], beat_ms, rate)
    return samples


def sweep(start: float, end: float, ms: int, rate: int) -> list:
    """线性扫频，听得出有没有变速或断续。"""
    count = rate * ms // 1000
    phase = 0.0
    out = []
    for i in range(count):
        freq = start + (end - start) * i / count
        phase += 2 * math.pi * freq / rate
        out.append(int(32767 * 0.25 * math.sin(phase)))
    return out


def write_wav(name: str, samples: list, rate: int = 16000, channels: int = 1):
    frames = bytearray()
    for value in samples:
        frames += struct.pack("<h", value) * channels
    with wave.open(str(OUT / name), "wb") as wav:
        wav.setnchannels(channels)
        wav.setsampwidth(2)
        wav.setframerate(rate)
        wav.writeframes(bytes(frames))


def main():
    OUT.mkdir(exist_ok=True)
    files = [
        ("01_beep_1s.wav", "提示音 1 秒", "最短的正常留言", tone(880, 1000, 16000)),
        ("02_chime_3s.wav", "叮咚 3 秒", "上行音阶，听得出顺序",
         melody("C5 E5 G5 C6 - G5 E5 C5", 375, 16000)),
        ("03_melody_6s.wav", "小旋律 6 秒", "一段简单旋律",
         melody("E5 E5 F5 G5 G5 F5 E5 D5 C5 C5 D5 E5 E5 D5 D5 -", 375, 16000)),
        ("04_sweep_10s.wav", "扫频 10 秒", "300 Hz 到 3 kHz，检查变速或断续",
         sweep(300, 3000, 10000, 16000)),
        ("05_short_0p4s.wav", "短音 0.4 秒", "接近 0.3 秒下限", tone(660, 400, 16000)),
    ]
    manifest = []
    for name, label, note, samples in files:
        write_wav(name, samples)
        manifest.append({"file": name, "label": label, "note": note,
                         "seconds": round(len(samples) / 16000, 2)})

    # 44.1 kHz 立体声：电脑端脚本要把它转成 16 kHz 单声道
    stereo = melody("G5 E5 C5 -", 400, 44100)
    write_wav("06_stereo_44k_1.6s.wav", stereo, rate=44100, channels=2)
    manifest.append({"file": "06_stereo_44k_1.6s.wav", "label": "立体声 44.1kHz",
                     "note": "检查电脑端的重采样和混单声道", "seconds": 1.6})

    (OUT / "messages.json").write_text(
        json.dumps({"description": "LuckyLink 下行留言测试清单，按顺序发送。"
                                   "用法：python tools/luckylink_app.py --send-list send/messages.json",
                    "messages": manifest}, ensure_ascii=False, indent=2),
        encoding="utf-8")
    total = sum(item["seconds"] for item in manifest)
    print(f"已生成 {len(manifest)} 个文件到 {OUT}，合计 {total:.1f} 秒")


if __name__ == "__main__":
    main()
