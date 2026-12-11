import queue
from pathlib import Path

import numpy as np
import sounddevice as sd
import soundfile as sf

from .protocol import RATE


def convert(samples, rate):
    if rate <= 0 or not 0.3 <= len(samples) / rate <= 30:
        raise ValueError("留言时长须在 0.3 至 30 秒之间")
    mono = np.asarray(samples, dtype=np.float64)
    if mono.ndim == 2:
        mono = mono.mean(axis=1)
    if mono.ndim != 1 or not np.isfinite(mono).all():
        raise ValueError("音频样本格式无效")
    if rate != RATE:
        count = round(len(mono) * RATE / rate)
        mono = np.interp(np.arange(count) * rate / RATE, np.arange(len(mono)), mono)
    return np.clip(np.rint(mono * 32768), -32768, 32767).astype("<i2").tobytes()


def import_wav(path: Path):
    with sf.SoundFile(path) as source:
        if source.format not in {"WAV", "WAVEX", "RF64"}:
            raise ValueError("请选择 WAV 文件")
        if not 0.3 <= len(source) / source.samplerate <= 30:
            raise ValueError("导入失败，WAV 时长须在 0.3 至 30 秒之间")
        return convert(source.read(dtype="float32", always_2d=True), source.samplerate)


class Recorder:
    def __init__(self):
        self.blocks = queue.SimpleQueue()
        self.rate = int(sd.query_devices(kind="input")["default_samplerate"])
        self.stream = sd.InputStream(samplerate=self.rate, channels=1, dtype="float32",
                                     callback=self.capture)
        try:
            self.stream.start()
        except BaseException:
            self.stream.close()
            raise

    def capture(self, data, frames, timing, status):
        self.blocks.put((data.copy(), bool(status.input_overflow)))

    def close(self):
        self.stream.close()

    def finish(self):
        try:
            self.stream.stop()
        finally:
            self.close()
        blocks = []
        while not self.blocks.empty():
            samples, overflow = self.blocks.get()
            if overflow:
                raise ValueError("麦克风输入溢出，请重新录音")
            blocks.append(samples)
        if not blocks:
            raise ValueError("未收到麦克风数据")
        return convert(np.concatenate(blocks)[:self.rate * 30], self.rate)
