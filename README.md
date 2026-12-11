# LuckyLink 挂坠固件（产品 PCB）

> **展示版本（showcase 分支，固件 0.2.1-show，INFO 标记 `variant:"show"`、无麦克风版 `mic:false`）**：展品专用，内置固定语音（没有留言时短按轮流播放，源文件在 `main/voices/`）、上位机控制灯效、循环播放挂坠里的录音、用电脑麦克风代录。说明见 [Docs/展示版本.md](Docs/展示版本.md)。不要合入 main。

创新设计课设。本工程在 LuckyLink 产品 PCB（ESP32-S3，原理图 `V2-电池 V1.0`）上实现
[LuckyLink 开发规范 v0.2](Docs/LuckyLink开发规范-v0.2.md) 的功能（协议版本 2）：

- 上行（挂坠→APP）：按键1打招呼（HELLO）；按键2长按录音、红灯亮，松开后保存并通过 BLE 分包上传；
- 下行（APP→挂坠）：APP 打招呼时 RGB 灯黄色呼吸，老人在呼吸时按按键1确认（告诉 APP 已看到），
  没确认时呼吸 5 分钟、暂停 10 分钟循环，12 小时后自动取消；APP 录的留言下发到挂坠，
  排进挂坠上的播放列表（以挂坠为准，APP 可调序、删除）；按键2短按播放第 1 条，完整播完才删除，列表空了只响“叮”；
- BLE：配对绑定、断线重连、命令应答、上下行分包、CRC 校验、超时重传、断点续传；
- 中央 RGB 灯状态指示和电池电压上报；没有连接时问候和录音先保存，重连后补传。

> 开发环境：ESP-IDF v5.5.6。硬件说明见 [Docs/Final_Schematic.md](Docs/Final_Schematic.md)，
> 编译烧录、修改规则和新板实测清单见 [Docs/产品板指南.md](Docs/产品板指南.md)。
> 纯硬件测试用独立工程 `E:\workfloder\Lucky_link\PCB_test`。

## 硬件

| 功能 | 器件 / 引脚 |
|---|---|
| 按键1 HELLO | SW5 / GPIO17，低有效 |
| 按键2 VOICE：短按播放、长按 600 ms 录音 | SW4 / GPIO18，低有效 |
| 深睡唤醒 | 恢复出厂后深睡，SW4、SW5 经 EXT1 唤醒，响唤醒提示音 |
| 恢复出厂 | 两键同时按住 8 秒，随后深度睡眠 |
| 红色录音灯 | LED3 / GPIO48，高有效 |
| 中央 RGB 灯 | LED1 WS2812 / GPIO47 |
| 电池采样 | GPIO1 / ADC1_CH0，100k/100k 分压 |
| 麦克风 | ICS-43434，I2S0（WS GPIO4、BCLK GPIO5、SD GPIO6） |
| 喇叭 | MAX98357A，I2S1（DIN GPIO7、BCLK GPIO15、LRCLK GPIO16） |
| USB | Type-C 原生 USB（GPIO19/20）：供电、烧录、日志、调试命令 |
| 模组 | ESP32-S3-WROOM-1U-N8R8（2026-12-11 确认），外接天线 |
| Flash | 按 4 MB 配置（启动日志检测为 4 MB，与 N8R8 标称 8 MB 不符，待复核），不使用 PSRAM |

引脚和电气参数只在 [bsp_board_config.h](components/bsp_board/include/bsp_board_config.h) 里定义。

**暂不启用的功能**（以后再开发）：电量周期采样已屏蔽（`APP_BAT_AUTO_SAMPLE = 0`）。电压只能由 APP 用 BLE 命令
READ_BATTERY（0x54）按需读取，电量状态一直报“未知”，不亮低电量灯。

**按键与睡眠（2026-12-11）**：两键按满 8 秒 = **恢复出厂并深度睡眠**，任一键唤醒（响唤醒提示音）后开放 2 分钟配对。静默模式已删除。
BLE 生产测试 TEST_MODE arg0=2（电脑端 `--factory-sleep`）与两键 8 秒相同。挂坠只在恢复出厂后深睡；
未绑定时开机直接开放配对，窗口到期自动重开（不睡眠）。出货固件关闭串口调试命令（`BOARD_DEBUG_CONSOLE = 0`），
联调时改 1；配对二维码由上位机用 BLE 读到的设备 ID 生成。插着 USB 睡眠的挂坠拔掉 USB 时可能被唤醒（供电切换），出货前请在电池供电下按 8 秒。

## 编译与烧录

在 ESP-IDF v5.5.6 环境中运行，`COMx` 换成挂坠的端口（Windows 上是“USB 串行设备”）：

```bash
idf.py build
idf.py -p COMx flash
idf.py -p COMx monitor --no-reset
```

第一次编译时，组件管理器会从私有仓库 ESP32S3_Luca_BSP 下载驱动组件，本机 git 需要有该仓库的访问权限；
下载结果记录在 `dependencies.lock`，之后离线也能编译。

监视器要加 `--no-reset`，否则一打开就会复位芯片。端口打不开时进下载模式：按住 BOOT（SW1），
按一下 RESET（SW2），再松开 SW1。更多说明见 [产品板指南](Docs/产品板指南.md) 第 2 节。

分区表见 [partitions.csv](partitions.csv)：按 4MB Flash 均衡双 OTA 布局（`otadata` 8KiB、`ota_0` 1MiB、`ota_1` 1MiB、
录音分区 `clips` 960KiB 仍满 30 秒、收件箱 `inbox` 960KiB 15 块仍支持单条 30 秒留言），开启 Bootloader 自动回滚保护。
OTA 分区表保护机制与 APP 通讯协议详见 [Docs/LuckyLink_BLE_OTA_Spec.md](Docs/LuckyLink_BLE_OTA_Spec.md)。
第一次上电会擦除整个录音分区，大约需要几秒，期间长按录音会被拒绝（BUSY）。

## 电脑端"APP"

还没有手机 APP，用 [tools/luckylink_app.py](tools/luckylink_app.py) 在电脑上充当 APP（需要电脑有蓝牙）。
它依赖 `bleak`，ESP-IDF 自带的 Python 环境里已经装好，所以要在 ESP-IDF 终端里运行：

```bash
python tools/luckylink_app.py
```

上位机通过 Windows 蓝牙连接 `LuckyLink-XXXX`。Type-C 口用于烧录和查看日志。
默认将问候记录、录音（WAV）和本地发件箱保存在工程根目录下的 `received/<设备ID>/`。
从其他目录启动时，`--send`、`--send-list` 和 `--out` 的相对路径以当前终端目录为准，清单内的音频路径以清单所在目录为准。

常用参数：

| 参数 | 作用 |
|---|---|
| `--out 目录` | 指定上位机本地数据目录 |
| `--play` | 收到语音后自动播放 |
| `--window N` | 上传窗口包数 1..8，默认 8 |
| `--drop-every N` | 故障注入：上下行每 N 个音频包丢 1 个，用来观察超时重传 |
| `--app-hello` | 连接后向挂坠打招呼（RGB 灯黄色呼吸，老人按按键1确认后电脑端显示“已确认”） |
| `--send 文件.wav` | 把 16 位 PCM WAV 作为留言下发（自动转 16 kHz 单声道，可重复） |
| `--send-tone 3000` | 下发一段 3 秒测试音留言（可重复） |
| `--send-list send/messages.json` | 按清单依次下发 [send/](send/) 里的测试音频（由 `tools/make_test_audio.py` 生成） |
| `--play-mode on/off` | 设置挂坠按键2短按播放开关 |
| `--battery` | 连接后即时读一次电池电压（READ_BATTERY 0x54） |
| `--rainbow on/off/毫秒` | RGB 灯彩虹色循环测试（RGB_TEST 0x50）：`on` 一圈 3 秒，或给一圈的毫秒数 500..60000，`off` 停止 |
| `--move ID 位置` | 把留言移到播放列表第几位（从 1 开始，带列表版本号，可重复） |
| `--delete ID` / `--clear-list` | 删除某条留言 / 清空播放列表 |
| `--ota 固件.bin` | 通过 BLE OTA 升级挂坠固件（如 `build/luckylink.bin`），重启后自动重连并发送 `OTA_CONFIRM` |
| `--ota-strict-ver` | 配合 `--ota`：拒绝刷入与当前运行版本号相同的镜像 |
| `--ota-confirm` / `--ota-rollback` | 显式确认新 OTA 固件有效 / 请求回退到上一有效 OTA 槽位 |
| `--factory-sleep` | 恢复出厂并睡眠（装箱用）：TEST_MODE 进入后以 arg0=2 退出，挂坠清空数据和绑定后深睡，任一键唤醒 |
| `--unpair` | 删除电脑上保存的配对信息（设备恢复出厂后需要） |
| `--duration 秒` | 运行指定时长后退出 |
| `--selftest` | 只用规范第 13 节的报文样例自检编解码 |

## 演示步骤

1. **首次绑定**：未绑定的挂坠上电即进入 2 分钟配对广播（出货睡眠中的挂坠按任一按键唤醒），RGB 灯蓝色闪烁，窗口到期自动重开；
   2 分钟内运行电脑端脚本。绑定成功后之后重连不需要按键。已绑定的挂坠不接受其他手机，换手机要先恢复出厂（两键同时按住 8 秒）。
2. **上行打招呼**：按一下按键1，电脑端显示“向你打个招呼”，确认后 RGB 灯绿色亮 300 ms。
3. **上行录音**：按住按键2超过 0.6 秒，红色录音灯亮起后说话（录音时 RGB 灯熄灭）；松开后红灯灭，开始上传，
   电脑端收齐校验后保存 WAV，RGB 灯绿色亮 300 ms。录音中按按键1不发 HELLO。
4. **下行打招呼**：`python tools/luckylink_app.py --app-hello`，RGB 灯黄色呼吸；呼吸时按按键1确认，灯灭，电脑端显示“老人确认收到了你的问候”。
   不确认时呼吸 5 分钟、暂停 10 分钟循环，可用调试命令 `fh 300`、`fh 43200` 快进验证暂停和 12 小时超时。
5. **下行留言**：`python tools/luckylink_app.py --send-tone 2000 --send-tone 3000`（或 `--send 文件.wav`），
   电脑端显示发送进度和挂坠推送的播放列表 `[播放列表 vN]`；保存后 RGB 灯黄色闪烁（列表有留言）。
6. **播放**：短按按键2（0.6 秒内松开），喇叭播放列表第 1 条，RGB 灯白色常亮；完整播完后这条从列表删除，
   再短按播放下一条；列表空了只响“叮”。播放中短按是停止（这条保留，下次从头播），长按是停止并开始录音（也保留）。
   可用 `--move ID 1` 把某条调到第 1 位；播放中调序不打断当前播放。
7. 关掉电脑端脚本，按几次按键1、录一段音、短按播放留言；重新运行脚本后，问候和录音补传，
   推送的播放列表里已没有播完的那条。
8. 上传或下发途中关掉脚本再重新运行，从已确认的位置续传。

其他行为：录音不足 0.3 秒会被丢弃（TOO_SHORT）；按住超过 30 秒自动停止；
有片段没传完时再长按录音会被拒绝（BUSY，RGB 灯红色闪烁 3 次）；挂坠有录音待上传时，下行留言要等上传完成；
播放列表为空或短按播放关闭时，短按只响“叮”一声，不亮灯；电量低时 RGB 灯红色呼吸。

### 调试命令

在监视器（Type-C，`idf.py -p COMx monitor --no-reset`）里输入命令加回车，可以在不按键的情况下触发操作，
走的是和真实按键相同的路径：

| 命令 | 作用 |
|---|---|
| `hello` | 模拟按一下按键1 |
| `short` | 模拟短按按键2（播放） |
| `rec 3000` | 模拟长按按键2 录音 3 秒（实际按住 3.6 秒） |
| `press` / `release` | 模拟按下 / 松开按键2 |
| `tone 2000` | 不经过蓝牙，直接生成一条 2 秒的测试提示音留言，排到播放列表末尾 |
| `inbox` | 按顺序打印播放列表和版本号 |
| `fh 300` | 待确认的家人问候计时快进 300 秒（`fh 43200` 直接触发 12 小时超时） |
| `factory` | 模拟两键同时按住 8 秒（恢复出厂并深睡） |
| `status` | 打印当前状态 |
| `bat` / `bat cal <万用表mV>` / `bat reset` | 即时读一次电池电压 / 用万用表读数校准 / 清除校准 |
| `uid` | 打印设备 ID（`LUCKYLINK_UID=<32 位 hex>`，与 INFO.device_id 相同），独立二维码工具用 |
| `ota` / `ota confirm` / `ota rollback` | 查看双 OTA 分区与回滚状态 / 确认当前固件有效 / 手动回退旧槽位 |
| `rainbow [毫秒]` / `rainbow off` | RGB 灯彩虹色循环 / 停止（与 APP 的 RGB_TEST 命令相同） |
| `reset` | 直接恢复出厂：清空问候、录音、留言和绑定，然后重启 |
| `ship` | 恢复出厂并深睡，与两键 8 秒相同 |

## 工程结构

分三层，按 [ESP32S3_Luca_BSP](https://github.com/miemiess/ESP32S3_Luca_BSP)（私有仓库）的组件规范组织：

1. **驱动**：来自 ESP32S3_Luca_BSP 库，按硬件型号命名（`ws2812`、`ics43434`、`max98357a`、`esp32s3_key` 等），
   版本锁定在 [components/bsp_board/idf_component.yml](components/bsp_board/idf_component.yml)，
   编译时由组件管理器下载到 `managed_components/`（不提交），解析结果记在 `dependencies.lock`（提交）；
2. **板级**：本地组件有两个：`components/bsp_board` 只放引脚表和装配；`components/bsp_ota` 是 OTA 的分区保护和刷写；
3. **业务**：`main/`。只 include `bsp_board.h`，用 `bsp_board()` 拿到设备句柄再调用库函数，
   不直接调用 ESP-IDF 外设驱动，也不出现引脚。

```text
components/
  bsp_board/                产品 PCB 的引脚表 bsp_board_config.h + 装配 bsp_board.c + 库依赖 idf_component.yml
  bsp_ota/                  OTA 板级支持：分区表完整性保护、回滚守卫、官方 espressif/ble_ota^0.1.18 (0x8018) 异步刷写
managed_components/         （编译时自动下载）ESP32S3_Luca_BSP 驱动组件 + espressif/ble_ota 及其依赖
main/                       业务层
  main.c                    启动顺序
  app_config.h              固件版本、FreeRTOS 任务表、交互参数（长按时长、配对窗口、分区名等）
  protocol/                 协议 v2 的纯编解码、报文样例自检
  storage/                  event_store（HELLO 队列）、clip_store（录音片段）、inbox_store（收件箱 = 播放列表）
  service/                  各自带任务的业务服务：buttons（手势识别）、indicators（灯效）、battery（电量分级）、
                            recorder（录音）、player（播放）、ble_service（GAP/GATT/绑定）
  transfer/                 audio_transfer（上行分包、窗口、重传）、rx_transfer（下行接收、RX_ACK、续传）
  controller/               业务控制器（唯一的业务状态拥有者），按职责拆分，见 app_priv.h
  console/                  串口调试命令
tools/luckylink_app.py      电脑端演示程序（命令行版 APP）
tools/device_qr_gui.pyw     经 Type-C 串口读设备 ID、生成配对二维码（需 `BOARD_DEBUG_CONSOLE = 1`，备用；生产用上位机按 BLE 设备 ID 生成）
Docs/                       开发规范、APP 接口指南、原理图说明、产品板指南
```

### FreeRTOS 任务

全部任务的优先级和栈大小集中在 [app_config.h](main/app_config.h)。模块之间只通过队列和“回调入队”通信，
业务状态只由控制器任务修改；回调运行在调用方任务里，只做复制和入队。

| 任务 | 优先级 | 职责 |
|---|---|---|
| `app_ctrl` | 8 | 业务控制器：事件队列分发 + 每 10 ms 的服务轮询（下行接收、HELLO 重发、发件箱、上传）；登记在任务看门狗里，卡住 10 秒芯片重启 |
| `recorder` | 7（擦除时降为 1） | I2S 采集写录音槽；后台擦除录音槽 |
| `player` | 7 | 从收件箱读 PCM 写 I2S |
| `buttons` | 6 | 10 ms 定周期扫描、去抖、短按/长按/组合键识别 |
| `ota_writer` | 4 | BLE OTA 扇区首包镜像头校验、后台异步增量擦写 Flash 并发送扇区 ACK |
| `indicators` | 3 | 50 ms 定周期刷新录音灯和 RGB 灯效 |
| `battery` | 2 | 30 s 采样一次电池电压并分级。**目前不创建**（`APP_BAT_AUTO_SAMPLE = 0`），电压只按需读取 |
| `hw_test` | 5 | 生产测试：平时阻塞，只在 TEST_MODE 下采样、放音、读键 |
| `console` | 2 | 串口调试命令（`BOARD_DEBUG_CONSOLE = 1` 时；出货固件为 0，不创建） |
| NimBLE host | sdkconfig | BLE 协议栈；GATT 回调只校验和入队 |

## 与规范的差异和本工程的设计决定

规范要求把假设写进 README，以下几项是本工程自己定的：

- **录音存储不是文件系统**：片段顺序写入独立的 Flash 分区，索引（ID、长度、CRC、状态）存 NVS。
  这样写入速度可预期，擦除放在片段交付之后，不占按下到开始采集的时间。
  规范里"写 `.partial`、完成后提交索引、掉电清理未完成片段、只保留一个片段、保留 8 条提交墓碑"的语义都保留。
- **按键读取方式**：10 ms 轮询，而不是 GPIO 中断；去抖规则不变。
- **绑定生命周期**（规范 7.2）：未绑定睡眠 → 按键唤醒后配对广播 2 分钟 → 已绑定（当前固件：未绑定时开机直接配对 2 分钟，到期自动重开；只有恢复出厂（两键 8 秒 / TEST_MODE arg0=2）后深睡，任一键唤醒）；已绑定时其他手机配对会被删除绑定并断开，
  连接后 30 秒内没有完成授权也会被断开；恢复出厂同时清空全部数据（需求原文只要求清除绑定，这里为了隐私一并清空）。
- **按键1在松开时触发**：为了识别两键组合恢复出厂；两键同时按住时两个键的单独功能都取消。
- **收件箱存储**：按 64 KiB 块分配（一条留言的块不要求连续），块在写入前才擦除，
  接收中留言的已确认偏移单独存 NVS，掉电后可续传。
- **按下按键2的瞬间先停止播放**，避免长按录音录进喇叭声。
- **电脑端留言 ID**：用秒级时间戳，保证单调递增；`tone` 调试命令生成的测试留言用小 ID。
- **拒绝操作的提示**：BUSY、NO_SPACE、LOW_BATTERY、TOO_SHORT 等统一用"红色短闪 3 次"，并发 ERROR 事件给 APP。
- **上传窗口**：实现为滑动窗口，未确认的数据最多 `window` 个包；相同或陈旧的 ACK 不触发重发，
  丢包靠 2 秒超时从最后确认的位置重发。
- **音频订阅**：NimBLE 不能拒绝 CCCD 写入，改为"未授权的连接收不到任何通知，CONTROL 写入被拒绝"。
- **电池电压只按需读取**（2026-12-11）：电池 ADC 已开启，但不周期采样（`APP_BAT_AUTO_SAMPLE = 0`）。APP 用 READ_BATTERY（0x54）读，结果不改电量状态、不动灯；STATUS 和 HELLO 的电压为 0，不亮低电量灯，也不因电量拒绝操作。
- **任务看门狗超时重启**（2026-12-11）：控制器任务卡住 10 秒，或任一核的空闲任务 10 秒没有运行，芯片重启。出货设备没人看日志，卡死要能自己恢复。

规范中没有实现的部分：低功耗策略（BSP 已提供空闲自动浅睡 `bsp_board_low_power_init()`，开关 `BOARD_LIGHT_SLEEP_ENABLED` 暂为 0，待实测），以及手机 APP 和后端。
