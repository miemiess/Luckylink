"""挂坠配对二维码：经 Type-C 串口（USB Serial/JTAG）发调试命令 uid 读设备 ID，生成标签 PNG。

挂坠固件的调试命令 `uid` 回一行 `LUCKYLINK_UID=<32 位小写 hex>`，与 BLE INFO 的 device_id 相同。
二维码内容 `luckylink://pair?v=1&id=<device_id>`，与固件工程 tools/make_device_qr.py 一致。
"""
import re
import tempfile
import time
from pathlib import Path

USB_SERIAL_JTAG_ID = (0x303A, 0x1001)
UID_REPLY = re.compile(rb"LUCKYLINK_UID=([0-9a-f]{32})\r?")
INSTALL_COMMAND = 'python -m pip install pyserial "qrcode[png]"'


def qr_payload(device_id: str) -> str:
    return f"luckylink://pair?v=1&id={device_id}"


def label_name(device_id: str) -> str:
    return f"LuckyLink-{device_id}.png"


def list_device_ports() -> list[str]:
    """只列出 ESP32-S3 原生 USB 串口（VID 303A / PID 1001）。"""
    from serial.tools.list_ports import comports

    return sorted(p.device for p in comports() if (p.vid, p.pid) == USB_SERIAL_JTAG_ID)


def read_device_id(port: str, timeout_s: float = 5.0, serial_factory=None) -> str:
    """每秒发一次 uid，直到读到回复或超时。打开串口时不置 DTR/RTS，避免复位挂坠或进入下载模式。"""
    from serial import Serial, SerialException

    connection = (serial_factory or Serial)(baudrate=115200, timeout=0.15, write_timeout=1)
    connection.dtr = False
    connection.rts = False
    connection.port = port
    try:
        with connection:
            connection.reset_input_buffer()
            next_request = time.monotonic()
            deadline = next_request + timeout_s
            pending = b""
            while (now := time.monotonic()) < deadline:
                if now >= next_request:
                    connection.write(b"uid\r")
                    next_request = now + 1
                lines = (pending + connection.read(256)).split(b"\n")
                pending = lines.pop()[:256]     # 限制没有换行的日志占用的内存
                for line in lines:
                    match = UID_REPLY.fullmatch(line)
                    if match:
                        return match[1].decode("ascii")
    except SerialException as error:
        raise RuntimeError(f"无法读取 {port}：请检查 USB 数据线，并关闭占用该串口的监视器。（{error}）") from error
    raise RuntimeError(f"{port} 没有返回 UID：请确认挂坠已开机（睡眠中的挂坠先按一下按键唤醒），固件支持 uid 命令。")


def save_qr(device_id: str, output_dir: Path) -> Path:
    """生成二维码 PNG。先写临时文件再替换，中断时不会留下扫不出的标签。"""
    import qrcode
    from qrcode.image.pure import PyPNGImage

    image = qrcode.make(qr_payload(device_id), image_factory=PyPNGImage)
    output_dir.mkdir(parents=True, exist_ok=True)
    output = output_dir / label_name(device_id)
    file = tempfile.NamedTemporaryFile(dir=output_dir, suffix=".tmp", delete=False)
    temporary_path = Path(file.name)
    try:
        with file:
            image.save(file)
        temporary_path.replace(output)
    finally:
        temporary_path.unlink(missing_ok=True)
    return output
