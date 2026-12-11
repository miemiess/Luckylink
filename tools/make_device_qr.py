#!/usr/bin/env python3
"""从 LuckyLink 产品板的 Type-C 串口读取设备 ID 并生成二维码 PNG。"""

import argparse
import re
import tempfile
import time
from pathlib import Path


USB_SERIAL_JTAG_ID = (0x303A, 0x1001)
UID_REPLY = re.compile(rb"LUCKYLINK_UID=([0-9a-f]{32})\r?")
DEFAULT_OUTPUT_DIR = Path("received/labels")
INSTALL_COMMAND = 'python -m pip install pyserial "qrcode[png]"'


def list_device_ports() -> list[str]:
    from serial.tools.list_ports import comports

    return sorted(p.device for p in comports() if (p.vid, p.pid) == USB_SERIAL_JTAG_ID)


def detect_port() -> str:
    ports = list_device_ports()
    if len(ports) == 1:
        return ports[0]
    if ports:
        raise RuntimeError(f"找到多个 ESP32 USB 串口（{', '.join(ports)}），请用 --port 指定挂坠的串口。")
    raise RuntimeError("未找到 ESP32 USB 串口。请插上挂坠并唤醒，或用 --port 指定串口。")


def read_device_id(port: str) -> str:
    from serial import Serial, SerialException

    connection = Serial(baudrate=115200, timeout=0.15, write_timeout=1)
    # 打开 USB Serial/JTAG 前保持控制线不置位，避免进入下载模式或复位。
    connection.dtr = False
    connection.rts = False
    connection.port = port

    try:
        with connection:
            connection.reset_input_buffer()
            next_request = time.monotonic()
            deadline = next_request + 5
            pending = b""
            while (now := time.monotonic()) < deadline:
                if now >= next_request:
                    connection.write(b"uid\r")
                    next_request = now + 1

                lines = (pending + connection.read(256)).split(b"\n")
                pending = lines.pop()[:256]  # 限制未换行的串口日志占用的内存。
                for line in lines:
                    match = UID_REPLY.fullmatch(line)
                    if match:
                        return match[1].decode("ascii")
    except SerialException as error:
        raise RuntimeError(f"无法读取 {port}。请检查 USB 数据线和串口占用。({error})") from error

    raise RuntimeError(f"{port} 未返回 UID。请确认挂坠已启动且固件支持 uid 命令。")


def save_qr(device_id: str, output_dir: Path) -> Path:
    import qrcode
    from qrcode.image.pure import PyPNGImage

    payload = f"luckylink://pair?v=1&id={device_id}"
    image = qrcode.make(payload, image_factory=PyPNGImage)
    output_dir.mkdir(parents=True, exist_ok=True)
    output = output_dir / f"LuckyLink-{device_id}.png"
    # 写完再替换目标文件，以免中断时留下不能扫码的标签。
    file = tempfile.NamedTemporaryFile(dir=output_dir, suffix=".tmp", delete=False)
    temporary_path = Path(file.name)
    try:
        with file:
            image.save(file)
        temporary_path.replace(output)
    finally:
        temporary_path.unlink(missing_ok=True)
    return output


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="指定串口，例如 COM7，默认自动识别")
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_OUTPUT_DIR,
                        help="PNG 保存目录，默认 received/labels")
    args = parser.parse_args()

    try:
        port = args.port or detect_port()
        print(f"正在从 {port} 读取设备 UID…", flush=True)
        device_id = read_device_id(port)
        output = save_qr(device_id, args.output_dir)
    except ImportError:
        parser.exit(1, f"请先安装依赖：{INSTALL_COMMAND}\n")
    except (OSError, RuntimeError) as error:
        parser.exit(1, f"{error}\n")

    print(f"UID {device_id}\n二维码已保存到 {output.resolve()}")


if __name__ == "__main__":
    main()
