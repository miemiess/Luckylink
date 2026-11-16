# DNESP32S3 JTAG 下载与调试配置教程

> 参考：《DNESP32S3 使用指南-IDF 版 V1.7》6.3.2 节、《DNESP32S3 V1.0 硬件参考手册》
> 环境：ESP-IDF v5.5.6 + VS Code ESP-IDF 插件，工程 `NimBLE_GATT_Server`

---

## 1. 原理简介

ESP32-S3 芯片内置 **USB-Serial-JTAG** 控制器，USB 的 D-/D+ 固定在 **GPIO19 / GPIO20**。
DNESP32S3 板上标 **USB（USB_SLAVE / JTAG）** 的那个 Type-C 口就直连这两根线，
所以 **不需要外部调试器**（如 ESP-PROG），一根 USB 线即可完成：

| 功能 | 说明 |
|------|------|
| 烧录 | 通过 OpenOCD 或 esptool 下载固件，自动进入下载模式，无需按 BOOT |
| 调试 | OpenOCD + GDB：断点、单步、变量监视、寄存器、反汇编 |
| 日志 | 本工程已开启 USB-Serial-JTAG 作为 **次要控制台**，该口也能看到日志 |

板上两个 Type-C 口的区别：

| 接口 | 芯片 | 用途 |
|------|------|------|
| USB_UART | CH340C | 主供电口、串口下载、串口日志（需插 P4 跳线帽 1-3、2-4） |
| USB（JTAG） | ESP32-S3 原生 USB | JTAG 下载与在线调试、USB 日志 |

> 建议调试时 **两根线都插**：USB_UART 供电 + 看日志，USB 口做 JTAG。

---

## 2. 驱动

Windows 10/11 一般会自动识别，设备管理器中出现：

- `通用串行总线设备 → USB JTAG/serial debug unit`
- `端口 (COM 和 LPT) → USB 串行设备 (COMx)`

如果设备管理器里两个设备都在，但 OpenOCD 报
`libusb_open() failed with LIBUSB_ERROR_NOT_FOUND`（或 `LIBUSB_ERROR_NOT_SUPPORTED`）、
`esp_usb_jtag: could not find or open device!`，说明 JTAG 接口的驱动注册不完整：
Windows 自动装的 WinUSB 没有写入 `DeviceInterfaceGUIDs`，libusb 打不开它。
本机实测就是这种情况，需要重装一次 JTAG 接口的驱动（需要管理员权限）。

### 方式一：乐鑫官方驱动（本机实测可用，分两步）

**第 1 步：把驱动装进系统驱动库**（在管理员 PowerShell 里执行）

```bash
Invoke-WebRequest 'https://dl.espressif.com/dl/idf-env/idf-env.exe' -OutFile .\idf-env.exe; .\idf-env.exe driver install --espressif
```

**第 2 步：在设备管理器里手动把驱动指定给 JTAG 接口**

> ⚠️ 坑 1：只执行第 1 步不够。命令只是把驱动包（`usb_jtag_debug_unit.inf`）导入驱动库，
> 设备仍然用着微软自带的 `winusb.inf`，重新插线也不会自动切换，OpenOCD 报错不变。

1. 设备管理器 → 展开 **通用串行总线设备** → 右键 `USB JTAG/serial debug unit` → **更新驱动程序**
2. **浏览我的电脑以查找驱动程序** → **让我从计算机上的可用驱动程序列表中选取**
3. 列表里有两项，选 **`USB JTAG debug unit`**（带 Authenticode 签名的那项），点 **下一步**
   - `WinUSB 设备` 是微软自带驱动，选它等于没换
4. 把 USB（JTAG）口的线拔插一次

> ⚠️ 坑 2：不要改错设备。这个 USB 口是复合设备，设备管理器里有两个条目：
>
> | 位置 | 名称 | 说明 |
> |------|------|------|
> | 端口 (COM 和 LPT) | `USB 串行设备 (COMx)` | USB 虚拟串口，**不要动** |
> | 通用串行总线设备 | `USB JTAG/serial debug unit` | JTAG 接口，**换驱动的是它** |
>
> "通用串行总线设备" 和 "通用串行总线控制器" 是两个不同的分类，前者一般在列表靠后的位置。

### 方式二：Zadig（https://zadig.akeo.ie）

Zadig 会强制替换驱动，一步到位，方式一走不通时用它。

1. Options → 勾选 **List All Devices**
2. 下拉框选 `USB JTAG/serial debug unit (Interface 2)`
3. 驱动选 **WinUSB**，点 **Replace Driver**

> **只换 Interface 2**。Interface 0 是 COM 口，保持默认，换了串口就没了。

装完后把 USB（JTAG）口的线拔插一次再试。

### 验证驱动是否生效

在 ESP-IDF 终端里执行：

```bash
openocd -f board/esp32s3-builtin.cfg -c "init; reset halt; resume; shutdown"
```

成功时会看到下面这些输出（本机实测）：

```
Info : esp_usb_jtag: Device found. Base speed 40000KHz, div range 1 to 255
Info : JTAG tap: esp32s3.tap0 tap/device found: 0x120034e5
Info : JTAG tap: esp32s3.tap1 tap/device found: 0x120034e5
Info : [esp32s3.cpu0] Examination succeed
Info : [esp32s3.cpu1] Examination succeed
```

### 本机排查记录（JTAG 连不上的三个原因）

| 顺序 | 现象 | 原因 | 解决 |
|------|------|------|------|
| 1 | USB 口枚举成 `PID_81BB`，只有一个串口，没有 JTAG 接口 | 板上原固件用 TinyUSB 占用了 USB 口 | 用 USB_UART 口烧入本工程 |
| 2 | 设备管理器里没有任何 `VID_303A` 设备 | USB（JTAG）口的线没接上 | 两个 Type-C 口同时插线 |
| 3 | 设备都在，OpenOCD 报 `LIBUSB_ERROR_NOT_FOUND` | 微软自带 WinUSB 缺少 `DeviceInterfaceGUIDs` | 按本节方式一换成乐鑫驱动 |

另外，烧录时报 `Could not open COMx ... 拒绝访问`，是串口被 VS Code 的串口监视器占用，
关掉监视器（终端里按 `Ctrl+]`）再烧录。

---

## 3. 工程配置（本工程已完成）

### 3.1 `.vscode/settings.json` —— OpenOCD 配置

指南要求把默认的 FTDI + esp32 配置改成 ESP32-S3 内置 JTAG：

```json
"idf.openOcdConfigs": [
  "board/esp32s3-builtin.cfg"
],
```

`board/esp32s3-builtin.cfg` 已确认存在于
`C:\Espressif\tools\openocd-esp32\v0.12.0-esp32-20260831\openocd-esp32\share\openocd\scripts\board\`。

### 3.2 `.vscode/launch.json` —— 调试器配置

按指南添加了 `cppdbg` 类型的 GDB 配置（需安装微软 **C/C++** 插件），
同时保留了 ESP-IDF 插件新版默认的 `Eclipse CDT GDB Adapter` 作为备选：

```json
{
  "name": "GDB (ESP32-S3 USB JTAG)",
  "type": "cppdbg",
  "request": "launch",
  "MIMode": "gdb",
  "miDebuggerPath": "${command:espIdf.getToolchainGdb}",
  "program": "${workspaceFolder}/build/${command:espIdf.getProjectName}.elf",
  "windows": {
    "program": "${workspaceFolder}\\build\\${command:espIdf.getProjectName}.elf"
  },
  "cwd": "${workspaceFolder}",
  "environment": [{ "name": "PATH", "value": "${config:idf.customExtraPaths}" }],
  "setupCommands": [
    { "text": "target remote :3333" },
    { "text": "set remotetimeout 20" }
  ],
  "postRemoteConnectCommands": [
    { "text": "mon reset halt" },
    { "text": "maintenance flush register-cache" }
  ],
  "externalConsole": false,
  "logging": { "engineLogging": true }
}
```

各字段含义：

- `target remote :3333`：GDB 连接 OpenOCD 默认的 GDB 端口 3333
- `mon reset halt`：连接后复位芯片并停在第一条指令
- `maintenance flush register-cache`：清除寄存器缓存，避免显示旧值

### 3.3 `sdkconfig` 相关项（已是合适的值）

| 配置项 | 当前值 | 说明 |
|--------|--------|------|
| `CONFIG_COMPILER_OPTIMIZATION_DEBUG` | y | 优化等级 `-Og`，单步与变量查看更准确 |
| `CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG` | y | USB-JTAG 口同时输出日志 |
| `CONFIG_USJ_ENABLE_USB_SERIAL_JTAG` | y | 保持 USB-Serial-JTAG 外设使能 |

> ⚠️ **不要占用 GPIO19 / GPIO20**，否则 USB-JTAG 会断开。
> ⚠️ 进入 Light-sleep / Deep-sleep 后 JTAG 会断开，调试时先关闭低功耗。

---

## 4. JTAG 下载程序

1. 用 Type-C 线连接开发板的 **USB（JTAG）口** 到电脑。
2. VS Code 底部状态栏：
   - **选择下载方式（五角星）** → 选 `JTAG`
     （等价于在 settings.json 里设置 `"idf.flashType": "JTAG"`，当前工程默认是 `UART`）
3. 点击 **Full Clean（垃圾桶）** → **Build Project（圆柱）**。
4. 点击 **Flash Device（闪电）**，VS Code 提示是否启动 OpenOCD，选择 **是**。
5. 右下角提示 `Flash Done` 即下载成功，LCD 显示 LuckyLink 状态界面。

命令行等价方式（在 ESP-IDF 终端里，工程目录下）：

```bash
idf.py openocd --openocd-commands "-f board/esp32s3-builtin.cfg"
```

另开一个终端：

```bash
idf.py gdb
```

或者一步下载（OpenOCD 直接烧录）：

```bash
openocd -f board/esp32s3-builtin.cfg -c "program_esp build/NimBLE_GATT_Server.bin 0x10000 verify reset exit"
```

> 也可以不用 OpenOCD，直接用 esptool 通过 USB-JTAG 口下载：
> `idf.py -p COMy flash`（COMy 为 USB-JTAG 口对应的 COM 号）。

---

## 5. JTAG 调试

1. 先按第 4 节 **用 JTAG 下载一次程序**（指南提示：不先用 JTAG 下载，调试可能失败）。
2. 确认 OpenOCD 正在运行（状态栏 `[OpenOCD Server]` 显示运行中，
   或命令面板执行 `ESP-IDF: OpenOCD Manager` → Start）。
3. 在代码中打断点，例如 [app_controller.c](../components/app_controller/app_controller.c) 中 `handle_hello_press` 的第一行，按一下 KEY0 就会停住。
4. 左侧 **运行与调试（Ctrl+Shift+D）** → 选择 `GDB (ESP32-S3 USB JTAG)` → **F5**。
5. 程序复位后停在入口，按 **F5 继续**，即会停在断点处。

常用调试操作：

| 操作 | 快捷键 / 方法 |
|------|---------------|
| 继续 | F5 |
| 单步跳过 | F10 |
| 单步进入 | F11 |
| 跳出函数 | Shift+F11 |
| 变量监视 | 选中变量 → 右键 → **添加到监视** |
| 查看寄存器 | 调试侧栏 **变量 → Registers** |
| 反汇编 | 编辑器右键 → **打开反汇编视图** |
| GDB 命令 | 调试控制台输入 `-exec <gdb 命令>`，如 `-exec mon reset halt` |

> 注意：ESP32-S3 是双核，OpenOCD 会显示 `esp32s3.cpu0` / `cpu1` 两个线程，
> 断点命中时可在 **调用堆栈** 中切换查看。
> 本工程 BLE 协议栈对时序敏感，断点停住太久可能导致蓝牙连接断开，属正常现象。

---

## 6. 常见问题

| 现象 | 原因 / 解决 |
|------|-------------|
| `libusb_open() failed with LIBUSB_ERROR_NOT_FOUND` / `LIBUSB_ERROR_NOT_SUPPORTED` | JTAG 接口驱动注册不完整，按第 2 节重装驱动 |
| `esp_usb_jtag: could not find or open device`，且设备管理器里没有 `USB JTAG/serial debug unit` | 没插 USB（JTAG）口，或线只能充电没有数据线 |
| USB 口枚举成别的设备（PID 不是 `1001`），没有 JTAG 接口 | 板上运行的固件用 TinyUSB 占用了 USB；烧入不占用 USB 的固件，或按住 BOOT 再按 RESET 进下载模式 |
| OpenOCD 提示 3333 端口被占用 | 之前的 OpenOCD 没退出，任务管理器结束 `openocd.exe` |
| 调试中途自动断开 | 内置 JTAG 偶发不稳定（指南已说明），重启 OpenOCD；重新编译后再调试；要求高时改用 ESP-PROG |
| 断点不命中 / 变量显示 `<optimized out>` | 确认优化等级为 Debug（`-Og`）；修改代码后需重新编译并重新下载 |
| `Target not examined yet` | 芯片处于深度睡眠或 GPIO19/20 被占用，按 RESET 后重试 |
| 改了 `idf.flashType` 后 UART 下载不了 | 用串口下载时把下载方式切回 `UART` |
