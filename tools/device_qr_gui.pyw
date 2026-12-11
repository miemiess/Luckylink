"""读取 LuckyLink 串口 UID 并预览配对二维码的 Windows 小窗口。"""

import os
import tkinter as tk
from pathlib import Path
from queue import Empty, SimpleQueue
from threading import Thread
from tkinter import ttk

from make_device_qr import DEFAULT_OUTPUT_DIR, INSTALL_COMMAND, list_device_ports, read_device_id, save_qr


OUTPUT_DIR = Path(__file__).resolve().parent.parent / DEFAULT_OUTPUT_DIR


def main() -> None:
    root = tk.Tk()
    root.title("LuckyLink 二维码")
    root.minsize(380, 1)
    root.resizable(False, False)

    port = tk.StringVar(root)
    uid = tk.StringVar(root)
    status = tk.StringVar(root)
    results = SimpleQueue()
    preview_image = None

    content = ttk.Frame(root, padding=20)
    content.pack(fill="both", expand=True)

    port_row = ttk.Frame(content)
    port_row.pack(fill="x")
    ttk.Label(port_row, text="串口").pack(side="left", padx=(0, 10))
    port_box = ttk.Combobox(port_row, textvariable=port, width=18, state="readonly")
    port_box.pack(side="left", fill="x", expand=True)
    refresh_button = ttk.Button(port_row, text="刷新", width=8)
    refresh_button.pack(side="left", padx=(8, 0))

    generate_button = ttk.Button(content, text="读取并生成二维码")
    generate_button.pack(fill="x", pady=(12, 14))

    preview_frame = tk.Frame(content, width=230, height=230, highlightthickness=1,
                             highlightbackground="#cbd5e1")
    preview_frame.pack()
    preview_frame.pack_propagate(False)
    preview = tk.Label(preview_frame, text="读取后显示二维码", background="white", foreground="#475569")
    preview.pack(fill="both", expand=True)

    uid_row = ttk.Frame(content)
    uid_row.pack(fill="x", pady=(14, 10))
    ttk.Label(uid_row, text="设备 UID").pack(side="left", padx=(0, 10))
    ttk.Entry(uid_row, textvariable=uid, width=33, font=("Consolas", 10),
              state="readonly").pack(side="left", fill="x", expand=True)

    folder_button = ttk.Button(content, text="打开标签目录")
    folder_button.pack(fill="x")
    if not OUTPUT_DIR.is_dir():
        folder_button.state(["disabled"])
    ttk.Label(content, textvariable=status, wraplength=340).pack(anchor="w", pady=(12, 0))

    def clear_preview() -> None:
        nonlocal preview_image
        preview.configure(image="", text="读取后显示二维码")
        preview_image = None
        uid.set("")

    def port_changed(event=None) -> None:
        clear_preview()
        generate_button.configure(state="normal" if port.get() else "disabled")
        if port.get():
            status.set(f"标签保存到 {DEFAULT_OUTPUT_DIR.as_posix()}")

    def refresh_ports() -> None:
        try:
            ports = list_device_ports()
        except ImportError:
            ports = []
            message = f"请先在终端安装依赖。\n{INSTALL_COMMAND}"
        except OSError as error:
            ports = []
            message = f"读取串口列表失败。{error}"
        else:
            message = "请选择挂坠的串口。" if ports else "插上挂坠后，点击「刷新」。"

        port_box.configure(values=ports)
        if len(ports) == 1:
            port.set(ports[0])
        elif port.get() not in ports:
            port.set("")
        port_changed()
        if not port.get():
            status.set(message)

    def read_and_save(serial_port: str) -> None:
        try:
            device_id = read_device_id(serial_port)
            results.put((device_id, save_qr(device_id, OUTPUT_DIR)))
        except Exception as error:
            results.put(error)

    def poll_result() -> None:
        nonlocal preview_image
        try:
            result = results.get_nowait()
        except Empty:
            root.after(60, poll_result)
            return

        port_box.configure(state="readonly")
        refresh_button.state(["!disabled"])
        generate_button.state(["!disabled"])
        if isinstance(result, ImportError):
            status.set(f"请先在终端安装依赖。\n{INSTALL_COMMAND}")
        elif isinstance(result, Exception):
            status.set(str(result))
        else:
            device_id, output = result
            uid.set(device_id)
            folder_button.state(["!disabled"])
            try:
                preview_image = tk.PhotoImage(master=root, file=str(output)).subsample(2)
                preview.configure(image=preview_image, text="")
                status.set(f"已保存到 {DEFAULT_OUTPUT_DIR.as_posix()}")
            except tk.TclError:
                status.set("PNG 已保存。可通过「打开标签目录」查看。")

    def generate() -> None:
        serial_port = port.get()
        clear_preview()
        status.set(f"正在从 {serial_port} 读取设备 UID…")
        port_box.configure(state="disabled")
        refresh_button.state(["disabled"])
        generate_button.state(["disabled"])
        Thread(target=read_and_save, args=(serial_port,), daemon=True).start()
        root.after(60, poll_result)

    def open_folder() -> None:
        try:
            os.startfile(OUTPUT_DIR)
        except OSError as error:
            status.set(f"打开标签目录失败。{error}")

    port_box.bind("<<ComboboxSelected>>", port_changed)
    refresh_button.configure(command=refresh_ports)
    generate_button.configure(command=generate)
    folder_button.configure(command=open_folder)
    refresh_ports()
    root.mainloop()


if __name__ == "__main__":
    main()
