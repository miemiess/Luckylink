"""挂坠配对二维码：按 BLE 读到的 INFO.device_id 生成配对标签 PNG。

出货固件关闭了串口调试命令（BOARD_DEBUG_CONSOLE = 0），上位机连接挂坠读取 INFO.device_id 并落库后，
无论挂坠当前是否在线，均可在此生成单台或全部挂坠的配对二维码。
二维码内容 `luckylink://pair?v=1&id=<device_id>`，标签文件名 `LuckyLink-<device_id>.png`。
"""
import re
import tempfile
from pathlib import Path

DEVICE_ID_RE = re.compile(r"^[0-9a-f]{32}$")
INSTALL_COMMAND = 'python -m pip install "qrcode[png]"'


def validate_device_id(device_id: str) -> str:
    if not isinstance(device_id, str) or not DEVICE_ID_RE.fullmatch(device_id):
        raise ValueError("设备 ID 必须为 32 位小写十六进制")
    return device_id


def qr_payload(device_id: str) -> str:
    validate_device_id(device_id)
    return f"luckylink://pair?v=1&id={device_id}"


def label_name(device_id: str) -> str:
    validate_device_id(device_id)
    return f"LuckyLink-{device_id}.png"


def ble_name(device_id: str) -> str:
    validate_device_id(device_id)
    return f"LuckyLink-{device_id[-4:].upper()}"


def save_qr(device_id: str, output_dir: Path) -> Path:
    """生成单台挂坠的配对二维码 PNG。先写临时文件再原子替换，避免留下损坏图片。"""
    import qrcode
    from qrcode.image.pure import PyPNGImage

    payload = qr_payload(device_id)
    image = qrcode.make(payload, image_factory=PyPNGImage)
    output_dir = Path(output_dir)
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


def save_all_qr(device_ids, output_dir: Path) -> list[Path]:
    """为一组去重后的有效 device_id 批量生成二维码 PNG。"""
    seen = set()
    paths = []
    for ident in device_ids:
        if ident and ident not in seen:
            seen.add(ident)
            paths.append(save_qr(ident, output_dir))
    return paths
