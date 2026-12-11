#!/usr/bin/env python3
"""展示版本内置语音打包（showcase 分支）：把 main/voices/*.wav 转成固件里嵌入的 show_voices.bin。

编译时由 main/CMakeLists.txt 自动调用，一般不用手动运行。手动检查：
    python tools/make_voices.py --out build/show_voices.bin main/voices/*.wav

处理：16 位 PCM WAV（任意采样率、单/双声道）→ 混成单声道 → 重采样到 16 kHz →
去掉首尾静音 → 峰值归一化到约 -2 dBFS → IMA ADPCM（4 位，约 8 KB/秒）。
文件按文件名排序，就是挂坠轮流播放的顺序。

输出格式（小端），固件 main/service/voices.c 解码：
    头 8 字节：  "LLV1"  u16 条数  u16 每块样本数（320 = 20 ms）
    目录每条 8 字节：u32 第一块的偏移（从文件开头算）  u32 样本数
    数据块：     i16 预测值  u8 步长索引  u8 0  然后每块样本数/2 字节（每样本 4 位，低半字节在前）
每块都带解码器状态，可以从任意块开始解码。
"""
import argparse
import array
import math
import struct
import sys
import wave
from pathlib import Path

SAMPLE_RATE = 16000
BLOCK_SAMPLES = 320
MIN_MS, MAX_MS = 300, 30000        # 与留言相同：每条 0.3～30 秒
MAX_VOICES = 16
MAX_BLOB_BYTES = 320 * 1024        # 应用分区 1 MiB，给代码和 OTA 留余量（约 39 秒语音）
SILENCE = 300                      # 首尾静音阈值（PCM16 幅度）
PEAK = int(32767 * 0.8)

STEP_TABLE = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
    73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408,
    449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630,
    9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767]
INDEX_TABLE = [-1, -1, -1, -1, 2, 4, 6, 8]


def load_wav(path: Path, normalize: bool) -> list[int]:
    with wave.open(str(path), "rb") as wav:
        if wav.getsampwidth() != 2 or wav.getcomptype() != "NONE":
            raise ValueError(f"{path.name}：只支持 16 位 PCM WAV")
        channels, rate = wav.getnchannels(), wav.getframerate()
        raw = wav.readframes(wav.getnframes())
    samples = array.array("h")
    samples.frombytes(raw)
    if sys.byteorder == "big":
        samples.byteswap()
    mono = [sum(samples[i:i + channels]) // channels for i in range(0, len(samples), channels)]
    if rate > SAMPLE_RATE:
        # 降采样：对每个输出样本覆盖的输入区间取平均（简单的抗混叠）
        step = rate / SAMPLE_RATE
        out = []
        for i in range(int(len(mono) / step)):
            a, b = int(i * step), max(int((i + 1) * step), int(i * step) + 1)
            seg = mono[a:b]
            out.append(sum(seg) // len(seg))
        mono = out
    elif rate < SAMPLE_RATE and mono:
        step = rate / SAMPLE_RATE
        out = []
        for i in range(int(len(mono) / step)):
            pos = i * step
            j = int(pos)
            nxt = mono[j + 1] if j + 1 < len(mono) else mono[j]
            out.append(int(mono[j] + (nxt - mono[j]) * (pos - j)))
        mono = out
    # 去掉首尾静音，各留 50 ms
    loud = [i for i, s in enumerate(mono) if abs(s) > SILENCE]
    if loud:
        pad = SAMPLE_RATE // 20
        mono = mono[max(0, loud[0] - pad):loud[-1] + pad]
    if normalize and mono:
        peak = max(abs(s) for s in mono)
        if peak > 0:
            mono = [s * PEAK // peak for s in mono]
    return [max(-32768, min(32767, s)) for s in mono]


def adpcm_encode(samples: list[int]) -> bytes:
    """IMA ADPCM 分块编码，每块前写入当前解码器状态。"""
    pred, index = 0, 0
    out = bytearray()
    for start in range(0, len(samples), BLOCK_SAMPLES):
        block = samples[start:start + BLOCK_SAMPLES]
        block += [0] * (BLOCK_SAMPLES - len(block))
        out += struct.pack("<hBB", pred, index, 0)
        nibbles = []
        for s in block:
            step = STEP_TABLE[index]
            diff = s - pred
            code = 0
            if diff < 0:
                code, diff = 8, -diff
            delta = step >> 3
            if diff >= step:
                code |= 4
                diff -= step
                delta += step
            if diff >= step >> 1:
                code |= 2
                diff -= step >> 1
                delta += step >> 1
            if diff >= step >> 2:
                code |= 1
                delta += step >> 2
            pred = pred - delta if code & 8 else pred + delta
            pred = max(-32768, min(32767, pred))
            index = max(0, min(88, index + INDEX_TABLE[code & 7]))
            nibbles.append(code)
        out += bytes(nibbles[i] | nibbles[i + 1] << 4 for i in range(0, BLOCK_SAMPLES, 2))
    return bytes(out)


def adpcm_decode(data: bytes, count: int) -> list[int]:
    """与固件相同的解码，用于自检。"""
    out = []
    block_bytes = 4 + BLOCK_SAMPLES // 2
    for b in range(0, len(data), block_bytes):
        pred, index, _ = struct.unpack_from("<hBB", data, b)
        for byte in data[b + 4:b + block_bytes]:
            for code in (byte & 0x0F, byte >> 4):
                step = STEP_TABLE[index]
                delta = step >> 3
                if code & 4:
                    delta += step
                if code & 2:
                    delta += step >> 1
                if code & 1:
                    delta += step >> 2
                pred = pred - delta if code & 8 else pred + delta
                pred = max(-32768, min(32767, pred))
                index = max(0, min(88, index + INDEX_TABLE[code & 7]))
                out.append(pred)
    return out[:count]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", required=True, help="输出的 show_voices.bin")
    parser.add_argument("--no-normalize", action="store_true", help="不做峰值归一化")
    parser.add_argument("wavs", nargs="*", help="按文件名排序后依次编号")
    args = parser.parse_args()

    paths = sorted((Path(p) for p in args.wavs), key=lambda p: p.name)
    if len(paths) > MAX_VOICES:
        print(f"make_voices: 最多 {MAX_VOICES} 条，现在 {len(paths)} 条", file=sys.stderr)
        return 1
    voices = []
    for path in paths:
        try:
            pcm = load_wav(path, not args.no_normalize)
        except (ValueError, wave.Error, OSError) as exc:
            print(f"make_voices: {path.name}：{exc}", file=sys.stderr)
            return 1
        ms = len(pcm) * 1000 // SAMPLE_RATE
        if not MIN_MS <= ms <= MAX_MS:
            print(f"make_voices: {path.name} 去掉静音后 {ms} ms，须在 {MIN_MS}～{MAX_MS} ms",
                  file=sys.stderr)
            return 1
        encoded = adpcm_encode(pcm)
        # 自检：解码后的信噪比（IMA ADPCM 人声一般 20～30 dB）
        decoded = adpcm_decode(encoded, len(pcm))
        noise = sum((a - b) ** 2 for a, b in zip(pcm, decoded)) or 1
        snr = 10 * math.log10(sum(s * s for s in pcm) / noise or 1)
        voices.append((path.name, pcm, encoded, snr))

    header = struct.pack("<4sHH", b"LLV1", len(voices), BLOCK_SAMPLES)
    offset = len(header) + 8 * len(voices)
    directory, data = bytearray(), bytearray()
    for _, pcm, encoded, _ in voices:
        directory += struct.pack("<II", offset + len(data), len(pcm))
        data += encoded
    blob = header + bytes(directory) + bytes(data)
    if len(blob) > MAX_BLOB_BYTES:
        print(f"make_voices: 共 {len(blob) // 1024} KiB，超过上限 {MAX_BLOB_BYTES // 1024} KiB"
              f"（约 {MAX_BLOB_BYTES // 8200} 秒），请删减语音", file=sys.stderr)
        return 1
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    if not out.exists() or out.read_bytes() != blob:
        out.write_bytes(blob)
    total_ms = 0
    for i, (name, pcm, _, snr) in enumerate(voices):
        ms = len(pcm) * 1000 // SAMPLE_RATE
        total_ms += ms
        print(f"make_voices: #{i + 1} {name} {ms / 1000:.1f} s（信噪比 {snr:.0f} dB）")
    print(f"make_voices: {len(voices)} 条内置语音，共 {total_ms / 1000:.1f} s，{len(blob) // 1024} KiB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
