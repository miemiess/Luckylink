import argparse
import sys
from pathlib import Path

from PySide6.QtCore import QLockFile
from PySide6.QtGui import QFont
from PySide6.QtWidgets import QApplication, QMessageBox

from app.ui import Window
from app.worker import Worker


def main():
    parser = argparse.ArgumentParser(description="LuckyLink BLE 测试上位机")
    parser.add_argument("--data-dir", type=Path, default=Path(__file__).resolve().parent / "data",
                        help="SQLite、received 和 outbox 的保存目录")
    args = parser.parse_args()
    app = QApplication(sys.argv[:1])
    app.setApplicationName("LuckyLink")
    app.setStyle("Fusion")
    app.setFont(QFont("Microsoft YaHei UI", 9))
    try:
        args.data_dir.mkdir(parents=True, exist_ok=True)
        lock = QLockFile(str(args.data_dir / "luckylink.lock"))
        if not lock.tryLock(0):
            raise RuntimeError("数据目录正在使用或不可写，请检查已打开的上位机和目录权限")
        worker = Worker(args.data_dir)
    except (RuntimeError, OSError) as exc:
        QMessageBox.critical(None, "启动失败", str(exc))
        return 1
    try:
        window = Window(worker)
        window.show()
        return app.exec()
    finally:
        worker.close()


if __name__ == "__main__":
    sys.exit(main())
