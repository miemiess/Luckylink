# LuckyLink BLE OTA 分区表保护与 APP 通讯规范

版本：1.0 · 适用硬件：`luckylink-pcb-v1`（ESP32-S3，4MB Flash） · BLE 协议版本：2（向后兼容扩展） · 依赖组件：`espressif/ble_ota^0.1.18`

---

## 1. 架构与组件分层

为遵循工程“驱动/BSP 与业务解耦”的分层原则，OTA 功能分为三层：

1. **OTA 板级支持组件（`components/bsp_ota`）**：
   - 通过 `idf.py add-dependency --component bsp_ota "espressif/ble_ota^0.1.18"` 引入乐鑫官方 `ble_ota` 组件；
   - 负责**分区表完整性保护审计**、**Bootloader 回滚守卫**、**带连接鉴权的 `0x8018` GATT 服务**、**扇区 CRC16-CCITT 重组**以及**独立后台任务（`ota_writer`）异步增量擦写 Flash**（绝不在 NimBLE Host 回调中执行任何 Flash 阻塞操作）。
2. **板级装配层（`components/bsp_board`）**：
   - 公开依赖 `bsp_ota`，装配板级容量下限（`BOARD_FLASH_MIN_BYTES = 4MB`、`BOARD_OTA_MIN_APP_BYTES = 1MB`）与浅睡唤醒锁（`ota_lock`，升级期间阻止自动浅睡降速），向 `main/` 统一暴露 `bsp_board.h`。
3. **业务控制层（`main/controller/app_ota.c` + `main/service/ble_service.c`）**：
   - 复用当前已绑定所有者的加密单连接，通过 LuckyLink `CONTROL`/`EVENT` 管控升级前置条件（电量、未上传录音保护）、节流推送升级进度、30 秒停滞超时恢复以及延时安全重启。

---

## 2. 4MB 均衡双 OTA 分区表与保护程序

### 2.1 分区表布局（`partitions.csv`）

全部应用分区严格按 `64 KiB`（`0x10000`）对齐，全部数据分区按 `4 KiB`（`0x1000`）扇区对齐，总计精确覆盖 `0x400000`（4 MiB）：

| 分区名 | Type | SubType | 起始偏移 | 大小 | 说明与升级保留策略 |
|---|---|---|---:|---:|---|
| *(保留)* | — | — | `0x000000` | `0x009000` (36 KiB) | Bootloader (`0x0..0x8000`) + 分区表 (`0x8000..0x9000`)，禁止任何分区侵入 |
| `nvs` | `data` | `nvs` | `0x009000` | `0x006000` (24 KiB) | 与无 OTA 旧版偏移/大小完全一致；升级**不丢失**蓝牙绑定、`device_id` 与索引 |
| `phy_init` | `data` | `phy` | `0x00F000` | `0x001000` (4 KiB) | 射频校准数据，只读保留 |
| `otadata` | `data` | `ota` | `0x010000` | `0x002000` (8 KiB) | 双扇区乒乓记录当前引导槽位及 `PENDING_VERIFY` / `VALID` / `INVALID` 状态 |
| `ota_0` | `app` | `ota_0` | `0x020000` | `0x100000` (1024 KiB) | 应用槽 A（当前固件约 620 KiB，预留约 400 KiB 增长空间） |
| `ota_1` | `app` | `ota_1` | `0x120000` | `0x100000` (1024 KiB) | 应用槽 B（与 `ota_0` 乒乓交替升级） |
| `clips` | `data` | `0x40` | `0x220000` | `0x0F0000` (960 KiB) | 983,040 字节 > 960,000 字节，**完整保留 30 秒上行录音原件容量** |
| `inbox` | `data` | `0x41` | `0x310000` | `0x0F0000` (960 KiB) | 15 个 64 KiB 块（983,040 字节），**完整支持单条最长 30 秒留言**，升级后留言不丢 |

### 2.2 五重分区与防变砖保护机制

1. **启动全表拓扑审计（`bsp_ota_verify_partitions`）**：
   - 核对芯片物理 SPI Flash 实际容量 `>= 4 MiB`；
   - 遍历全部分区：禁止侵入 `< 0x9000` 引导区、禁止超出物理 Flash 末尾、强制核对 `APP` 64 KiB 对齐与 `DATA` 4 KiB 对齐；
   - 对全部分区做**两两区间不重叠校验**；
   - 核对 `nvs`、`otadata`（精确 `8 KiB`）、`ota_0`、`ota_1`、`clips`（`>= 960,000 B`）、`inbox`（`>= 960,000 B`）全部存在且数据区与双 OTA 槽零交集。
2. **运行槽与目标槽硬隔离**：
   - 每次写入前校验 `target = esp_ota_get_next_update_partition(NULL)` 必须为非活动 `APP` 槽位，`target != running` 且物理地址区间不重叠，`written + len <= target->size`。业务数据区（`nvs`/`clips`/`inbox`）不在 OTA 写路径内。
3. **首扇区（Sector 0）镜像头前置拦截**：
   - 在擦写目标分区第 0 扇区前，于 RAM 中解析前 288 字节：
     - `esp_image_header_t.magic == 0xE9`；
     - `chip_id == ESP_CHIP_ID_ESP32S3`（防止误刷其他芯片固件）；
     - `esp_app_desc_t.magic_word == 0xABCD5432`；
     - `project_name` 与当前运行工程名一致（防止误刷非挂坠固件）；
     - 若 `OTA_BEGIN` 指定了 `LL_OTA_FLAG_STRICT_VER (0x01)`，拒绝与当前运行版本号相同的镜像。
4. **三级数据完整性校验**：
   - **扇区级**：每 `4096` 字节扇区附带 2 字节 `CRC16-CCITT`（`poly=0x1021, init=0x0000`），校验通过后才入队写 Flash 并回 `FW_ACK`；校验失败立即回 `CRC_ERR`，APP 仅重传当前 4 KiB 扇区；
   - **全镜像级**：`OTA_COMMIT` 比对全文件累计 `CRC-32/ISO-HDLC` 与 `OTA_BEGIN` 声明值；
   - **ESP-IDF 镜像级**：`esp_ota_end()` 从 Flash 读回整包验证分段 Checksum 与末尾 SHA-256 哈希，任一不符立即 `esp_ota_abort()`，绝不切换 `otadata`。
5. **Bootloader 自动回滚与双阶段健康确认（`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`）**：
   - 新固件首次启动处于 `ESP_OTA_IMG_PENDING_VERIFY` 状态；
   - **阶段一（启动门禁）**：若 `bsp_board_init`、分区保护检查、`NVS` 或 `app_controller_start` 任一失败，立即调用 `bsp_ota_boot_guard_fail()` 标记新固件无效并回滚重启至旧槽位；若启动期间发生 Panic/WDT 复位，Bootloader 自动回退旧槽位（任务看门狗超时重启已于 2026-12-11 开启，超时 10 秒，业务控制器任务登记在内）；
   - **阶段二（15 秒浸泡 + APP 确认）**：所有业务任务与 NimBLE 协议栈同步（`ble_service_host_synced()`）且无故障持续运行满 **15 秒**，自动调用 `esp_ota_mark_app_valid_cancel_rollback()` 固化新版本（防止老人手机此时不在蓝牙范围内导致误回滚）；若 APP 在 15 秒内重连，也可发送 `OTA_CONFIRM(arg0=1)` 立即确认，或发送 `OTA_CONFIRM(arg0=0)` 主动回退旧版本。

---

## 3. APP 端通讯与进度规范

### 3.1 连接与服务拓扑（同连接双服务融合）

OTA 复用现有的加密且已完成所有者鉴权（`s_authorized == true`）的 BLE 连接，不新建广播、不暴露未鉴权写入口：

1. **LuckyLink 业务服务（`b7e10000-6c75-4c6b-9a21-4c75636b794c`）**：
   - `INFO` (`b7e10004-...`)：读取 OTA 能力、最大镜像容量、当前运行槽位与待确认状态；
   - `CONTROL` (`b7e10001-...`)：发送 `OTA_BEGIN` / `OTA_COMMIT` / `OTA_ABORT` / `OTA_CONFIRM`；
   - `EVENT` (`b7e10002-...`)：接收 `COMMAND_RESULT` 与节流后的 `OTA_PROGRESS (0x91)` 业务进度事件。
2. **官方 BLE OTA 数据服务（UUID `0x8018`，全部写特征强制要求加密链路 + 所有者鉴权）**：
   - `0x8020` (`RECV_FW`)：`Write Without Response` / `Write` + `Notify` / `Indicate` —— 扇区分包下行与 20 字节扇区 `FW_ACK`；
   - `0x8021` (`PROGRESS_BAR`)：`Read` + `Notify` / `Indicate` —— 20 字节实时扇区进度条；
   - `0x8022` (`COMMAND`)：`Write` + `Notify` / `Indicate` —— 20 字节传输层 `START_CMD` / `STOP_CMD` 及 `CMD_ACK`；
   - `0x8023` (`CUSTOMER`)：`Write` + `Notify` / `Indicate` —— 预留自定义扩展特征。

### 3.2 `INFO` 特征新增 JSON 字段

`INFO` JSON 新增 `"ota"` 对象（总长约 395 字节，严格 `<= 512` 字节上限）：

```json
{
  "protocol": 2,
  "device_id": "20d2769cff42a93591576098792ba11b",
  "fw": "0.2.0",
  "hw": "luckylink-pcb-v1",
  "audio": {"codec": 1, "rate": 16000, "channels": 1, "bits": 16, "max_ms": 30000},
  "charging": "unknown",
  "rx_audio": true,
  "inbox": {"capacity_bytes": 983040, "max_msgs": 8, "max_ms": 30000},
  "ota": {
    "service": "0x8018",
    "max_bytes": 1048576,
    "sector_bytes": 4096,
    "running": "ota_0",
    "pending_verify": false,
    "can_rollback": true
  }
}
```

### 3.3 LuckyLink `CONTROL` 新增命令（20 字节小端帧）

| Opcode | 名称 | `object_id` | `arg0` | `arg1` | `arg2` | 说明与返回状态码 |
|---:|---|---|---|---|---|---|
| `0x60` | `OTA_BEGIN` | `ota_id` (非0，APP 分配) | `total_bytes` (固件总字节数) | `crc32` (全文件 CRC-32/ISO-HDLC) | `flags` (`bit0=1` 禁止同版本重刷，其余位为0) | 前置检查通过后进入 `LL_STATE_OTA(7)` 并解锁 `0x8018`，紧随一条 `OTA_PROGRESS(READY, 0%)`。<br>拒绝码：`BUSY(5)`（正在录音或有未上传录音）、`LOW_BATTERY(12)`、`NO_SPACE(6)`（超出目标槽容量）、`BAD_ARGUMENT(3)`、`IO_ERROR(10)` |
| `0x61` | `OTA_COMMIT` | `ota_id` | `total_bytes` | `crc32` | `reboot_ms` (`0`=默认 `800ms`，范围 `200..5000`) | 核对已写字节数、全镜像 CRC32 与 `esp_ota_end()` SHA256，切换引导分区后回 `OK` + `OTA_PROGRESS(COMMITTED, 100%)`，延时 `reboot_ms` 后自动重启。<br>拒绝码：`BAD_OFFSET(8)`（尚未写满）、`CRC_MISMATCH(9)`、`IO_ERROR(10)`、`NOT_FOUND(7)` |
| `0x62` | `OTA_ABORT` | `ota_id` 或 `0` | `0` | `0` | `0` | 取消当前 OTA，释放后台句柄并回到 `IDLE`，紧随 `OTA_PROGRESS(ABORTED)` |
| `0x63` | `OTA_CONFIRM` | `0` | `1` 确认有效 / `0` 回滚旧版 | `0` | `0` | `arg0=1`：立即取消回滚标记并发 `OTA_PROGRESS(CONFIRMED)`；<br>`arg0=0`：若 `can_rollback` 为真则回 `OK` 并在 800ms 后回退旧固件重启，否则回 `NOT_FOUND(7)` |

### 3.4 LuckyLink `EVENT` 新增进度与状态帧（`0x91 OTA_PROGRESS`）

20 字节 `EVENT` 帧（`b7e10002-...`）：

| 偏移 | 大小 | 字段 | 取值定义 |
|---:|---:|---|---|
| 0 | 1 | `version` | 固定 `2` |
| 1 | 1 | `event_type` | `0x91` (`LL_EVT_OTA_PROGRESS`) |
| 2 | 1 | `flags` | `0` |
| 3 | 1 | `status` | `ll_status_t`：`0` (`OK`)；当 `phase == ERROR(6)` 时为具体错误码（`BAD_ARGUMENT` / `CRC_MISMATCH` / `IO_ERROR` / `TIMEOUT` / `NO_SPACE`） |
| 4 | 4 | `sequence` | 连接内递增通知序号 |
| 8 | 4 | `object_id` | `ota_id`（`OTA_CONFIRM` 触发时为 `0`） |
| 12 | 4 | `arg0` | `written_bytes`：已通过校验并写入 Flash 的累计字节数（`0..total_bytes`） |
| 16 | 4 | `arg1` | 紧凑进度位域：<br>• `bits 0..7`：`percent`（`0..100`）<br>• `bits 8..15`：`phase`（`0=IDLE, 1=READY, 2=RECEIVING, 3=VERIFYING, 4=COMMITTED, 5=ABORTED, 6=ERROR, 7=CONFIRMED`）<br>• `bits 16..31`：`next_sector`（下一个待接收的 4 KiB 扇区索引 `0..65535`） |

**进度推送节流规则**（避免占满 20 字节控制事件队列）：
- `OTA_BEGIN` 成功时立即推送 1 条（`phase=READY, 0%`）；
- 传输过程中：每写完 **4 个扇区（16 KiB）**，或百分比前进 **≥ 5%**，或写完**最后一扇区（100%）**时推送；
- `OTA_COMMIT`、`OTA_ABORT`、`OTA_CONFIRM` 或发生任何错误/超时时立即推送。

### 3.5 官方 `0x8018` 服务数据帧格式

所有多字节整数均为**小端**，20 字节控制/应答/进度帧末尾 2 字节均为前 18 字节的 **`CRC16-CCITT`**（多项式 `0x1021`，初值 `0x0000`，无反转，`"123456789"` 校验值为 `0x31C3`）：

1. **`0x8022` `COMMAND` 写入（APP → 挂坠，20 字节，`Write With Response`）**：
   - 启动传输 `START_CMD`：`[0x01, 0x00, fw_len(u32_le), 0x00 × 12, crc16(u16_le)]`（`fw_len` 须与 `OTA_BEGIN.arg0` 一致）；
   - 结束传输 `STOP_CMD`：`[0x02, 0x00, 0x00 × 16, crc16(u16_le)]`；
   - 挂坠在 `0x8022` Notify 回复 `CMD_ACK`（20 字节）：`[0x03, 0x00, cmd_id(u16_le), ack_status(u16_le), 0x00 × 12, crc16(u16_le)]`，其中 `ack_status`: `0x0000` = 接受，`0x0001` = 拒绝。
2. **`0x8020` `RECV_FW` 扇区分包写入（APP → 挂坠，`Write Without Response`）**：
   - 将固件按 `4096` 字节切分为扇区 `0 .. N-1`（末扇区长度 `1..4096`）；
   - 对当前扇区原始固件字节计算 2 字节 `sector_crc16 = crc16_ccitt(sector_bytes)` 并拼接到该扇区末尾（共 `len(sector_bytes) + 2` 字节）；
   - 按单包最大有效载荷 `max_chunk = min(MTU - 3, 244) - 3` 切分，每包加 3 字节头：
     - `bytes 0..1`：`sector_index` (`u16_le`)
     - `byte 2`：`packet_seq` —— 中间包依次为 `0, 1, 2, ...`，**该扇区最后一包固定为 `0xFF`**
     - `bytes 3..`：分片数据
   - 挂坠收到 `0xFF` 尾包、校验 `CRC16` 并异步写入 Flash 完成后，在 `0x8020` Notify 回复 `FW_ACK`（20 字节）：
     `[acked_sector(u16_le), fw_status(u16_le), expected_sector(u16_le), 0x00 × 12, crc16(u16_le)]`
     - `fw_status == 0x0000`：扇区落盘成功，APP 继续发送 `expected_sector`（即 `acked_sector + 1`）；
     - `fw_status == 0x0001`：`CRC16` 错误，APP 重传当前扇区；
     - `fw_status == 0x0002`：扇区号或包序号错乱，APP 回退到 `expected_sector` 的第 0 包重传；
     - `fw_status == 0x0003`：扇区总长度错误，APP 重传当前扇区；
     - `fw_status == 0x0004`：首扇区镜像头非法或 Flash 写入失败（同时触发 `EVENT: OTA_PROGRESS(ERROR)`，会话自动终止）。
3. **`0x8021` `PROGRESS_BAR`（挂坠 → APP，20 字节，`Read` / `Notify`）**：
   - `[percent(u8), phase(u8), bsp_err(u16_le), written_bytes(u32_le), total_bytes(u32_le), next_sector(u16_le), total_sectors(u16_le), 0x0000, crc16(u16_le)]`
   - 每完成一个扇区落盘更新一次，需要细粒度（逐 4 KiB 扇区）刷新进度条的 APP 可直接订阅 `0x8021`，仅需粗粒度（5% / 16 KiB）进度的 APP 直接监听业务层 `EVENT (0x91)` 即可。

---

## 4. 端到端标准升级时序

```mermaid
sequenceDiagram
    participant App as 手机 APP / luckylink_app.py
    participant Ctrl as 挂坠业务层 (CONTROL/EVENT)
    participant Ota as 挂坠 OTA BSP (0x8018 + ota_writer)

    App->>Ctrl: Read INFO (核对 protocol==2, ota.max_bytes, running)
    App->>Ctrl: SESSION_HELLO(2) -> 处理完未上传录音(上行优先)
    App->>Ota: 订阅 0x8022(COMMAND) 与 0x8020(RECV_FW) [可选 0x8021]
    App->>Ctrl: CONTROL: OTA_BEGIN(ota_id, size, crc32, flags)
    Ctrl-->>App: EVENT: COMMAND_RESULT(OK) + OTA_PROGRESS(READY, 0%)
    App->>Ota: 0x8022 Write: START_CMD(0x0001, size)
    Ota-->>App: 0x8022 Notify: CMD_ACK(0x0000)
    loop 每个 4096B 扇区 s = 0 .. N-1
        App->>Ota: 0x8020 WriteNoRsp: [s, 0..k-1, data] ... [s, 0xFF, tail+crc16]
        Note over Ota: 首扇区校验芯片/工程头 -> 后台增量写 Flash
        Ota-->>App: 0x8020 Notify: FW_ACK(s, 0x0000, s+1)
        Ota-->>App: (每4扇区/5%) EVENT: OTA_PROGRESS(RECEIVING, pct%, written)
    end
    App->>Ota: 0x8022 Write: STOP_CMD(0x0002)
    Ota-->>App: 0x8022 Notify: CMD_ACK(0x0000)
    App->>Ctrl: CONTROL: OTA_COMMIT(ota_id, size, crc32, 800)
    Note over Ctrl,Ota: 核对全包 CRC32 + esp_ota_end(SHA256) + 切换 otadata
    Ctrl-->>App: EVENT: COMMAND_RESULT(OK) + OTA_PROGRESS(COMMITTED, 100%)
    Note over Ctrl: 绿灯闪烁，800ms 后重启进入新槽位 (PENDING_VERIFY)
    App->>Ctrl: 自动重连 -> Read INFO (确认 fw 与 running 槽已切换)
    App->>Ctrl: SESSION_HELLO(2) -> CONTROL: OTA_CONFIRM(arg0=1)
    Ctrl-->>App: EVENT: COMMAND_RESULT(OK) + OTA_PROGRESS(CONFIRMED, 100%)
```

---

## 5. 升级期间的业务互斥、灯效与异常恢复规范

| 场景 | 挂坠行为 | APP 侧处理要求 |
|---|---|---|
| **升级中灯效** | 中央 RGB 灯呈**青色呼吸**；提交成功闪**绿灯 300ms**；校验失败或超时闪**红灯 3 次** | UI 展示进度条及“正在升级挂坠固件，请勿远离” |
| **有未上传老人录音时请求升级** | `OTA_BEGIN` 返回 `BUSY (5)` | 先完成录音片段下载与 `COMMIT_CLIP`，再重新发起 `OTA_BEGIN` |
| **升级途中老人按按键 1（HELLO）** | **允许**：问候照常存入 NVS 队列，不中断 OTA | 重连握手后照常在快照中收到该问候 |
| **升级途中老人按按键 2（播放/录音）** | **拒绝**：红灯短闪 3 次并上报 `ERROR(BUSY, module=9)`，保护 Flash 写吞吐与稳定性 | 可忽略或提示“挂坠正在升级中” |
| **升级途中老人长按双键 8 秒** | 先安全中止 `esp_ota_abort()`，再正常执行恢复出厂 | 收到 `FACTORY_RESET (0x90)`，按恢复出厂流程引导重新绑定 |
| **蓝牙断线或 APP 强退** | 断线瞬间自动 `esp_ota_abort()`，当前运行固件与业务数据毫发无损，恢复广播 | 重连后重新执行 `OTA_BEGIN` 从扇区 0 发起升级 |
| **连着蓝牙但 30 秒无数据** | 触发 `APP_OTA_IDLE_TIMEOUT_S (30s)` 看门狗，自动中止 OTA 并推 `OTA_PROGRESS(ERROR, TIMEOUT)`，恢复 `IDLE` | 提示升级超时，允许用户点击重试 |
