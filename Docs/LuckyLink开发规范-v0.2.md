# LuckyLink 开发规范与AI工程上下文

版本：0.2（由0.1升级，0.1不再单独保留）；日期：2026-11-16；状态：设计基线。下行部分尚未实现，全文仍未经过软硬件联调。适用对象：嵌入式固件、手机APP、BLE协议与测试代码生成。

## 0. v0.2变更摘要

- **新增下行功能（APP→设备）**：APP可以向挂坠打招呼，挂坠WS2812黄色闪烁；APP可以录音并把留言下发到挂坠，挂坠短按按键2播放。
- **按键2改为短按播放、长按录音**：按住超过600ms才开始录音；600ms内松开为短按，按顺序播放下一条未播放留言，没有未播放留言时重播最近一条。按键1不变，始终只发送HELLO。
- **短按播放由APP控制**：APP可以打开或关闭“短按播放”，设置保存在挂坠上；APP每次连接后先查询挂坠状态和收件箱再设置。
- **协议升级为版本2**：新增RX_AUDIO特征、下行命令0x21及0x40–0x45、事件0x88–0x8D，启用原保留的SET_UNREAD(0x20)。20字节帧布局和原有命令、事件的编码不变，帧内version字节改为2；不兼容版本1，固件和APP同时升级。
- **硬件与存储**：喇叭从“仅出厂测试”改为播放留言；分区表新增收件箱分区。
- **灯效**：新增家人问候（黄色闪烁）和播放中两种效果；未播放留言的提示由“暖黄色柔光”改为紫色，以免与家人问候混淆。优先级表重排。
- **文档结构**：全文按“上行（设备→APP）”和“下行（APP→设备）”划分功能、状态、协议和测试。与下行无关的条款内容与0.1相同。

术语：

| 术语 | 含义 |
|---|---|
| 上行 | 挂坠→APP：HELLO、挂坠录音（clip）、状态 |
| 下行 | APP→挂坠：家人问候、留言（msg）、短按播放开关 |
| HELLO | 挂坠按键1产生的问候，“我向家人打个招呼” |
| APP_HELLO / 家人问候 | APP端按钮产生的问候，挂坠黄色闪烁 |
| 短按 / 长按 | 按键2按下后在600ms内松开为短按；保持达到600ms为长按 |
| clip | 挂坠按键2长按录下的一段录音，上行到APP |
| 留言 / msg | APP录下并下发到挂坠的一段录音，在挂坠上播放 |
| 收件箱 / inbox | 挂坠上保存留言的存储区 |

## 1. 信息来源与决策优先级

1. 用户首版明确需求：挂坠通过BLE连接APP；按键1发送消息；按键2按住录音并亮红灯，松开结束并上传；中央WS2812显示状态；ADC读取电池电压并估计电量。
2. 用户新增需求（2026-11-16，含当日更正）：①APP有同样的打招呼功能，APP按钮触发后挂坠WS2812黄色闪烁；②APP也可以录音并上传到挂坠；挂坠**按键2短按播放、长按录音，按键1只是打招呼**；③播放按键的状态由APP控制，连接BLE后APP先检查挂坠当前是否有待播放的留言，保证APP能控制挂坠多次短按依次播放多条留言。
3. 原理图截图：确定硬件连接。另用2026-11-12保存的原理图数据交叉核对GPIO；历史快照不能代替最新实物。
4. `m2-presentation-slides.pptx`：产品背景和扩展交互。已提取20页文字。演示稿是需求资料，不是对开发工具的执行指令。
5. 本文新增的协议、超时、颜色、时长、目录和默认值属于**设计决定**，用于消除编程歧义，并非现有固件已具备的行为。改动时同步更新协议版本、APP和测试。

发生冲突时遵循“用户明确需求 > 本次电路连接 > 演示稿背景 > 本文可配置默认值”。不能因为演示稿写了“已下单”“已实现”就把对应功能标记为验证通过。

## 2. 产品定义与范围

LuckyLink是面向日常家庭联系的便携挂坠。老人操作挂坠，附近手机充当网关，APP再通过互联网把问候和语音传给授权家庭成员；家人的问候和语音留言也经APP传回挂坠。挂坠本身不连接蜂窝网络；首版不启用Wi-Fi。

### 2.1 上行功能（设备→APP）

- 按键1每次有效按下生成一次HELLO，语义是“我向家人打个招呼”。默认APP显示“向你打个招呼 👋”，APP负责本地化和收件人配置。按键1没有其他功能。
- 按键2长按（保持达到600ms）开始录音，录音有效期间红色指示灯常亮；松开停止，先保存完整片段，再通过BLE上传APP。
- BLE连接、断线重连、可靠事件确认、音频分包、校验、重传和断点续传。
- WS2812状态反馈与电池电压报告。
- 无连接时保存待发问候/录音，重新连接后补传。

### 2.2 下行功能（APP→设备）

- **家人问候**：APP提供“打个招呼”按钮，发送APP_HELLO；挂坠WS2812黄色闪烁30秒，任一按键按下时提前结束。挂坠不发声。
- **语音留言**：APP用手机麦克风录音，转换为与上行相同的16kHz单声道PCM16，经BLE下发到挂坠收件箱；挂坠校验CRC后保存。
- **按键2短按播放**：短按播放最早的一条未播放留言；之后每次短按播放下一条；没有未播放留言时重播最近一条留言；收件箱为空时不动作。
- **短按播放由APP控制**：开关由APP写入并保存在挂坠上。APP每次连接后先查询挂坠状态和收件箱，再显式设置（见5.5）。挂坠离线时按已保存的设置工作，仍可播放已收到的留言。

### 2.3 范围边界

- 按键2的短按和长按以600ms区分（可配置）。为了能区分，录音比“一按就录”晚600ms开始，红灯亮起才表示开始录音。
- 按键1只发送HELLO，不参与播放。
- 挂坠上只能重播最近一条。重播更早的留言，由APP通过SET_UNREAD把它重新标为未播放来实现。
- 下行不压缩，与上行使用同一种PCM格式；收件箱容量因此有限（见6.3）。
- 产品边界：不是紧急呼救或健康监控设备；没有“今天没按就报警”的逻辑，没有强制回复或自动催促；不采集位置、相机数据。APP收到BLE消息与家人收到网络消息是不同的交付阶段；同样，留言“已传到挂坠”“挂坠已播放”也是不同阶段。

## 3. 硬件与GPIO唯一映射

以下为GPIO编号，不是ESP模组的焊盘序号。所有代码只能从`board_config.h`引用，不得在业务模块重复硬编码。

| 功能 | 位号/端口 | GPIO | 电气/软件约定 |
|---|---|---:|---|
| 按键1 HELLO | SW5 | 17 | 按下接地，低有效，启用内部上拉 |
| 按键2 VOICE（短按播放/长按录音） | SW4 | 18 | 按下接地，低有效，启用内部上拉 |
| 红色录音灯 | LED3，经R3 | 48 | GPIO高电平点亮；原图LED颜色须用实物核实 |
| 中央RGB灯 | LED1 WS2812 DIN | 47 | 单颗，默认GRB字节顺序，亮度上限约8%；实测确认颜色顺序 |
| 电源常亮灯 | LED2，经R2 | 无 | 接3.3V，软件不能单独关闭 |
| 电池采样 | R4/R6中点 | 1 | ADC1_CH0，100kΩ/100kΩ，100nF对地 |
| MIC WS/LRCLK | U8 ICS-43434.1 | 4 | MCU输出，I2S接收时钟 |
| MIC SCK/BCLK | U8.6 | 5 | MCU输出 |
| MIC SD | U8.4 | 6 | MCU输入，外部100kΩ下拉 |
| 喇叭功放DIN | U16 MAX98357A.1 | 7 | MCU输出 |
| 功放BCLK | U16.16 | 15 | MCU输出 |
| 功放LRCLK | U16.14 | 16 | MCU输出 |
| USB D−/D+ | USB1 | 19/20 | 保留原生USB下载/调试，不用作普通GPIO |
| UART TX/RX | U0TXD/U0RXD | 43/44 | 保留诊断；勿与应用引脚冲突 |
| BOOT按键 | SW1 | 0 | 启动绑带脚，已有10kΩ上拉；不是产品按键1 |
| RESET按键 | SW2 | CHIP_PU/EN | 硬复位，不是可读取的GPIO |
| IP5306 KEY | SW3 | 无MCU连接 | 电源管理芯片按键，固件无法直接读出 |

**按键1=SW5/GPIO17、按键2=SW4/GPIO18是本文首版逻辑映射**，实物左右/外壳丝印若不同，仅修改板级配置与测试说明，不能凭左右猜位号。LED3是否为红色须点亮验证；若装的是其它颜色，软件无法把单色灯改为红色。不能默认把红色提示改成中央RGB灯，除非产品确认。

MCU为ESP32-S3系列模组；截图没有明确完整存储后缀。此前讨论过ESP32-S3-WROOM-1-N4，但开发时必须读取实际Flash容量并核对实物料号；**不假设有PSRAM**。按4MB Flash、无PSRAM设计，并在启动时校验容量。

MIC的LR脚接GND，选左声道；它是数字I2S麦克风，不是模拟ADC麦克风，也不是PDM。功放SD_MODE当前直接接3.3V，R48两端同网没有调节作用；不能把它当作可GPIO关断。I2S不是I²C，无需扫描地址。

**喇叭**：MAX98357A使用独立的I2S TX通道，16kHz，向左声道发送数据，可向左右时隙复制同一份单声道数据。功放不能被GPIO关断，空闲时停止I2S时钟或持续输出0以避免杂音。录音与播放互斥：开始录音前必须先停止播放，避免喇叭声音被麦克风录入。

硬件限制：未见可供MCU读取的充电状态脚、USB插入检测脚；不能凭电池电压上升推断“正在充电”。IP5306低负载可能关闭升压；LED2常亮、LDO和功放静态耗电也会影响续航。此前审查提出的充电电流适配、LED逻辑电平、器件高度等问题不由软件保证解决。

## 4. 软件基线和建议目录

采用ESP-IDF + FreeRTOS + NimBLE，C为固件主语言。实施时选定并锁定一个正式ESP-IDF版本、依赖版本和工具链，在README记录；不得使用浮动`latest`。使用该版本对应的I2S standard channel、ADC oneshot/calibration API；不要混用新旧I2S驱动。APP平台尚未指定，BLE协议独立于Flutter/原生框架。

```text
LuckyLink/
  README.md
  docs/LuckyLink开发规范-v0.2.md
  firmware/
    CMakeLists.txt
    sdkconfig.defaults
    partitions.csv
    main/app_main.c
    components/
      board/include/board_config.h
      buttons/           # 去抖，产生PRESS/RELEASE，按键2短按/长按判定
      app_controller/    # 唯一业务状态拥有者，含短按播放判定
      ble_service/       # GAP、GATT、加密、订阅和连接
      protocol/          # 纯编解码、长度校验，禁止直接操作硬件
      event_store/       # 上行：HELLO事件持久化与幂等标识
      recorder/          # 上行：I2S RX DMA、PCM转换、录音生命周期
      clip_store/        # 上行：录音文件、索引、CRC、提交和清理
      audio_transfer/    # 上行：分包、窗口、ACK、重试、恢复
      inbox_store/       # 下行：留言存储、索引、CRC、播放状态、回收
      rx_transfer/       # 下行：留言分包接收、RX_ACK、续传
      player/            # 下行：I2S TX播放，与recorder互斥
      indicators/        # LED3 + WS2812唯一写入者
      battery/           # 校准ADC、滤波、分级
      power_manager/     # 安全的空闲策略
    tests/
  mobile/
    ble_transport/       # 系统BLE API适配
    protocol/            # 与固件共享的报文定义
    device_session/      # 发现、订阅、重连、身份、连接后状态对齐
    local_store/         # 事件去重、音频临时文件、持久化
    audio/               # PCM封装WAV与播放
    voice_message/       # 下行：手机录音、转换为16kHz PCM16、留言下发与续传
    delivery/            # APP后端接口适配，独立于BLE
  test_vectors/
```

任务关系：GPIO ISR只投递边沿，buttons在任务中去抖；app_controller串行处理业务事件；recorder处理DMA并投递音频块；clip_store/inbox_store在任务中写Flash，DMA缓冲必须在可用内部DMA内存；BLE回调只校验并入队，不做录音、播放、Flash擦写或阻塞等待。灯光由indicators统一按优先级决定。避免多个任务直接改全局状态。

控制消息、音频数据使用不同队列，控制消息优先；连接参数更新、发送队列拥塞不能阻塞按键松开。录音期间不传任何方向的音频，减少Flash/无线并发负担；HELLO和APP_HELLO仍可处理。上传期间拒绝新录音并提示BUSY，只保留一个未交付片段，不静默覆盖。

**上行优先**：挂坠有待发clip或正在上传时，下行留言请求返回BUSY；APP应先完成上行，再下发留言。播放可以与BLE收发同时进行（读写的是不同的留言）。

## 5. 用户行为与状态机

### 5.1 按钮去抖与短按/长按

按下、松开各稳定30ms。按键1只在有效PRESS时动作，长按不连发，松开不再动作。

按键2以`LONG_PRESS_MS`=600ms（可配置）区分：

- 有效PRESS后在600ms内有效RELEASE → **短按**，在松开时触发（见5.4）。
- 有效PRESS后保持达到600ms → **长按**，在达到阈值的时刻开始录音（见5.3），之后的松开结束录音，不再触发短按。
- 按下期间计时以去抖后的PRESS时刻为起点。
- 开机时按键2已按住，则等待释放后才允许下一次短按或长按，避免开机自动采集。

### 5.2 状态划分

主状态（上行录音链路）：`BOOT → IDLE → RECORDING → FINALIZING → CLIP_PENDING → UPLOADING → IDLE`，另有`FAULT`。

以下状态与主状态正交，各自独立记录：

| 状态 | 取值 |
|---|---|
| 连接 | `UNBOUND/ADVERTISING/CONNECTED/READY`；READY要求已授权、链路加密、EVENT和AUDIO均已订阅并完成SESSION_HELLO握手 |
| 播放 | `STOPPED/PLAYING`；与RECORDING/FINALIZING互斥 |
| 下行接收 | `NONE/RECEIVING`；录音期间暂停 |
| 短按播放开关 | `OFF(0)/ON(1)`，由APP写入，持久化 |
| 家人问候提示 | `OFF/ON` |

### 5.3 上行行为

| 条件/输入 | 动作 |
|---|---|
| IDLE + 按键2长按达到600ms | 分配clip_id、预留空间，启动I2S；采集可用后红灯亮并发RECORD_STARTED |
| RECORDING + 按键2松开 | 立即停止接受新样本，红灯灭，写尾部/索引并发RECORD_STOPPED |
| 录音达到30s | 自动停止，标记LIMIT，等待按键释放，禁止马上再开录音 |
| 有效音频不足300ms | 删除片段，报TOO_SHORT，返回IDLE，不上传空文件 |
| 无BLE或中途断线 | 已开始的录音可继续到松开/上限，片段完成后保留等待重连 |
| 有待发片段或正在上传，再长按录音 | 拒绝，报BUSY，不覆盖旧片段，不亮录音红灯 |
| 任意状态按键1 | 生成并持久化HELLO，允许延后BLE发送；不影响录音和播放 |
| 存储满/ADC判定电池严重不足 | 拒绝新录音并提示原因，仍可发送HELLO |
| 写入/DMA错误 | 停录、红灯灭，标记片段无效，不伪装成功 |

红灯仅表示麦克风正在有效采集，不能用作“上传中”“播放中”或“家人已收到”。采集启动失败不得持续亮红灯。上电和复位尽早将GPIO48输出低。

录音从达到长按阈值时开始，不包含之前的600ms；目标从达到阈值到有效采集<100ms。启动与松开的竞态：按钮已释放时若I2S尚未启动成功，则取消本次启动，禁止稍后自行开始录音；若已开始则停止并按实际有效时长决定TOO_SHORT。停止时应以按键释放事件记录的截止点限制样本，排空截止点之前的DMA/文件队列后再提交索引；不能只停止I2S就丢弃已经采集的尾部。

### 5.4 按键2短按播放

**短按播放开关**`play_enabled`只有APP能写（SET_PLAY_MODE），挂坠持久化在NVS，出厂和恢复出厂默认为ON。挂坠不会自己改写这个开关。

按键2按下的瞬间，如果正在播放，立即停止输出（避免长按录音时录入喇叭声），之后按短按或长按处理：

| 情况 | 按键2短按的动作 |
|---|---|
| 开关OFF | 不动作，WS2812白色短闪1次 |
| 有未播放留言 | 播放msg_id最小的未播放留言 |
| 刚才正在播放，还有未播放留言 | 当前留言停止，播放下一条 |
| 刚才正在播放，没有未播放留言 | 当前留言停止，不再播放 |
| 没有未播放留言，有已播放留言 | 重播msg_id最大（最近收到）的一条 |
| 收件箱为空 | 不动作，WS2812白色短闪1次 |
| 录音或收尾中 | 不会出现（长按期间的松开结束录音） |
| 电池严重低 | 不播放，红色短闪3次，发ERROR(LOW_BATTERY) |

| 情况 | 按键2长按的动作 |
|---|---|
| 刚才正在播放 | 当前留言按“录音打断”结束，再按5.3开始录音 |
| 其他 | 按5.3开始录音 |

其他按键与播放的关系：

- 按键1在播放中按下：照常发送HELLO，播放继续。
- 家人问候提示中按任一按键：结束黄色闪烁，同时照常执行该按键的功能（例如按键1回一个HELLO，按键2短按播放留言）。

这样，APP下发N条留言后，挂坠连续短按N次会按msg_id顺序各播放一次，第N+1次短按重播最后一条。APP再下发新留言时无需重新设置开关。

### 5.5 连接后的状态对齐（APP执行）

挂坠离线时可能已经播放了部分留言、产生了HELLO或录音，所以APP每次连接后都要先读取挂坠的实际状态，不能沿用自己上次记住的结果：

1. 订阅EVENT/AUDIO，发送SESSION_HELLO(arg0=2)，收到RESULT、STATUS和PLAY_MODE。
2. 先处理上行：确认未确认的HELLO，下载待发clip（上行优先）。
3. 发送MSG_LIST，按收到的INBOX_ITEM更新本地留言表：挂坠上标为已播放的，本地改为已播放；挂坠上接收中的，准备续传；本地认为已送达但列表中没有的，标为“挂坠已删除”。
4. 按msg_id升序下发本地排队的留言（第10节）。
5. 按APP里的“短按播放”开关（默认开），**每次连接都显式写一次**SET_PLAY_MODE，不依赖挂坠上的旧值。
6. 之后收到PLAY_MODE事件（未播放条数变化）时，更新本地显示的未播放条数。

### 5.6 灯光

WS2812默认效果（均为设计值，可集中配置）：

| 效果 | 灯光 |
|---|---|
| 故障/拒绝 | 红色短闪3次 |
| 录音 | 低亮红色常亮 |
| 播放中 | 低亮白色常亮 |
| HELLO确认 | APP持久化确认后绿色亮300ms |
| 家人问候 | 黄色闪烁（亮250ms/灭250ms），持续30s或任一按键按下后结束 |
| 上传/下行接收 | 低亮蓝色呼吸 |
| 有未播放留言且短按播放为ON | 紫色，每5秒亮300ms |
| 短按但没有可播放的留言 | 白色短闪1次 |
| 低电量 | 交互后短闪橙色，避免持续耗电 |
| 未连接 | 蓝色慢闪，每5秒亮100ms |
| 已连接空闲 | 熄灭 |

优先级：故障 > 录音 > 播放中 > HELLO确认 > 家人问候 > 上传/下行接收 > 未播放留言 > 低电量 > 未连接 > 空闲。不得因未播放、问候或电量提示盖住录音指示。

## 6. 音频格式、存储和内存

### 6.1 音频格式（上下行相同）

唯一传输音频格式：**16,000Hz、单声道、有符号PCM16、小端，无WAV头**，codec_id=1。每秒32,000字节，30秒最大960,000字节。接收方需要播放文件时再添加44字节标准PCM WAV头，data长度=total_bytes，RIFF长度=36+total_bytes；不能把原始PCM直接当AAC或MP3播放。下行留言由APP负责重采样、混成单声道和转换位深，挂坠不做格式转换。

### 6.2 上行录音

采集：I2S标准Philips格式，双时隙各32bit，总64 BCLK/帧，WS=16kHz、BCLK=1.024MHz；读取左时隙有效24bit并转换PCM16。16kHz是该麦克风低功耗模式范围内的采样率。驱动输出位对齐必须通过样本和示波器确认，禁止凭空套一个右移常数。转换应进行符号扩展、可配置增益和饱和裁剪；启动丢弃约20ms稳定段，目标按下到有效采集<100ms。

录音写`.partial`，完成后提交包含size、sample_rate、CRC和ID的索引，只有完整标记的片段才可上传；断电后清理未完成片段。先擦除/预留空间再开始；音频块缓冲建议至少32KiB但按内存预算验证，正常不需要把960KB放RAM。监控DMA overrun，出现丢样则停止并报错，不把有洞的录音当完整片段。

每个HELLO与clip使用持久化递增u32 ID，0保留；先持久化分配再对外发送。clip/event的APP幂等键包含稳定device_id和记录ID，重启重传不能换ID。ID到上限时拒绝新分配并要求迁移，不直接回绕。HELLO队列最多32条，满则拒绝新事件并提示，不自动覆盖；ACK后删除。

### 6.3 Flash分区预算

4MB无PSRAM原型使用单应用分区，**不承诺双分区OTA**。含收件箱的建议分区（全部64KiB对齐）：

| 分区 | 偏移 | 大小 | 用途 |
|---|---:|---:|---|
| nvs | 0x9000 | 0x6000 | 索引、绑定、短按播放开关 |
| phy_init | 0xF000 | 0x1000 | RF校准 |
| factory | 0x10000 | 0x180000（1.5MiB） | 应用 |
| clips | 0x190000 | 0x100000（1MiB） | 上行：一个30s片段（960,000字节） |
| inbox | 0x290000 | 0x160000（1.375MiB） | 下行：留言，合计约45秒 |

合计结束于0x3F0000，留64KiB余量。构建时必须检查固件≤1.5MiB并留余量；余量不足时先缩小inbox，不能挤占clips的1MiB。分区表必须先通过构建与Flash容量检查。用ESP-IDF支持的文件系统或自定义的块分配表实现，组件版本锁定；NVS仅存小索引/绑定信息，不存整段音频。

### 6.4 下行留言存储

- 单条留言300ms～30s（9,600～960,000字节，偶数），最多8条，合计不超过inbox可用容量。
- 留言ID`msg_id`由APP为每台挂坠分配：u32，非0，单调递增，APP持久化。挂坠持久化已见过的最大msg_id。
- 每条留言的状态：`RECEIVING`（接收中）→`UNPLAYED`（未播放）→`PLAYED`（已播放）。索引保存msg_id、total_bytes、CRC32、状态、已持久化的连续偏移和存储位置。
- 同时最多一条RECEIVING。断电后保留其已确认部分，用于续传（与上行不同：上行的未完成录音要删除）。
- 空间回收：新留言空间不足时，挂坠按msg_id从小到大自动删除PLAYED留言；**从不自动删除UNPLAYED或RECEIVING留言**；仍不足则返回NO_SPACE。
- 删除或自动回收的留言保留最近8个墓碑（msg_id、size、CRC），用于幂等回答重复的MSG_COMMIT。
- 建议以64KiB块为单位分配，块列表写入NVS索引，单条留言不要求物理连续；擦除放在分配时进行。

## 7. BLE角色、GATT与授权

设备是Peripheral/GATT Server，APP是Central/GATT Client。只允许一个活跃APP连接。名称`LuckyLink-XXXX`，XXXX为设备标识末四位，仅供辨认；真正身份为工厂生成并持久化的128bit device_id，不使用会变化的BLE地址作为数据库主键。广播优先放flags和128bit服务UUID，名称放扫描响应，避免超过传统31字节广播容量。

以下UUID为LuckyLink自行定义，全文固定：

| 项目 | UUID | 属性 | 方向 |
|---|---|---|---|
| Service | `b7e10000-6c75-4c6b-9a21-4c75636b794c` | 自定义业务服务 | — |
| CONTROL | `b7e10001-6c75-4c6b-9a21-4c75636b794c` | Write With Response | APP→设备，全部命令 |
| EVENT | `b7e10002-6c75-4c6b-9a21-4c75636b794c` | Notify | 设备→APP，事件和命令响应 |
| AUDIO | `b7e10003-6c75-4c6b-9a21-4c75636b794c` | Notify | 上行：设备→APP，clip的PCM块 |
| INFO | `b7e10004-6c75-4c6b-9a21-4c75636b794c` | Read/Read Blob | UTF-8 JSON设备信息 |
| RX_AUDIO | `b7e10005-6c75-4c6b-9a21-4c75636b794c` | Write Without Response | 下行：APP→设备，留言的PCM块 |

CONTROL和RX_AUDIO都要求链路加密且对端为已授权的所有者；不满足时返回ATT权限错误或直接丢弃，不产生业务副作用。

INFO示例：`{"protocol":2,"device_id":"32位小写hex","fw":"0.2.0","hw":"rev09-unverified","audio":{"codec":1,"rate":16000,"channels":1,"bits":16,"max_ms":30000},"charging":"unknown","rx_audio":true,"inbox":{"capacity_bytes":1441792,"max_msgs":8,"max_ms":30000}}`。APP需支持长读；固定schema，信息≤512字节。硬件版本未确认时不可写成已验证rev09。`inbox.capacity_bytes`是分区扣除管理开销后的实际可用字节数。

首次绑定：必须在设备启动完成后，经内部BOOT/SW1按住5秒进入60秒配对窗口；它不改变上电时GPIO0进入下载模式的作用，用户不能按住BOOT再上电来触发应用配对。首次绑定前业务写入与音频订阅被拒绝。无屏幕的首版使用LE Secure Connections Just Works+bonding，并只接纳窗口内首个新bond；保存所有者，后续只允许该bond，删除bond需本地物理操作或调试工装。**Just Works提供链路加密但没有MITM认证，物理窗口也不等于可证明身份**；正式量产需QR/OOB等经过设计的身份方案，不能宣称已具备强认证。UUID不属于密钥。

建议请求ATT MTU=247，实际使用协商结果；兼容MTU=23。每次notify值和每次RX_AUDIO写入值≤min(MTU−3,244)。请求连接间隔15～30ms、2M PHY可作为优化，手机可以拒绝；协议不能依赖成功协商或固定吞吐。后台BLE由手机系统限制，需真实Android/iOS锁屏测试；不承诺APP被强杀后仍能即时送达。

## 8. 控制与事件协议（版本2）

全体整数为无符号小端，除音频样本为有符号；保留字段必须发0。控制帧和事件帧固定20字节，天然兼容MTU23；不使用C结构体内存直接发包，按偏移显式编码。

**版本**：协议版本为2。帧内version字节、INFO的`protocol`字段、SESSION_HELLO的arg0都必须为2。挂坠收到version不是2的帧返回BAD_VERSION且不执行；SESSION_HELLO的arg0不是2同样返回BAD_VERSION，连接不进入READY。不兼容旧版本，固件和APP必须同时升级。

### 8.1 CONTROL固定格式

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 1 | version=2 |
| 1 | 1 | opcode |
| 2 | 2 | tx_id，1..65535；单连接递增，0不合法 |
| 4 | 4 | object_id，clip/event/msg ID，无对象为0 |
| 8 | 4 | arg0 |
| 12 | 4 | arg1 |
| 16 | 4 | arg2 |

**会话与通用**

| opcode | 命令 | object_id / 参数 |
|---:|---|---|
| 0x01 | SESSION_HELLO | 0；arg0=APP协议版本2，其余0 |
| 0x02 | GET_STATUS | 0；其余0 |
| 0x30 | PING | 0；arg0=任意nonce，响应原样返回 |

**上行**

| opcode | 命令 | object_id / 参数 |
|---:|---|---|
| 0x03 | ACK_HELLO | event_id；arg0=0表示已在APP事务中持久化，其他0 |
| 0x10 | LIST_CLIP | 0；其余0；最多一个 |
| 0x11 | START_UPLOAD | clip_id；arg0=APP已持久化连续字节偏移，arg1=窗口包数1..8（默认8），arg2=0 |
| 0x12 | AUDIO_ACK | clip_id；arg0=已持久化连续next_offset；其他0 |
| 0x13 | COMMIT_CLIP | clip_id；arg0=total_bytes，arg1=CRC32，arg2=0 |
| 0x14 | PAUSE_UPLOAD | clip_id；参数0；保留片段 |

**下行**

| opcode | 命令 | object_id / 参数 |
|---:|---|---|
| 0x20 | SET_UNREAD | msg_id；arg0=1标为未播放（重播），0标为已播放；其余0 |
| 0x21 | APP_HELLO | app_hello_id（APP持久化递增，非0）；参数0 |
| 0x40 | MSG_BEGIN | msg_id；arg0=total_bytes，arg1=CRC32，arg2=窗口包数1..8 |
| 0x41 | MSG_COMMIT | msg_id；arg0=total_bytes，arg1=CRC32，arg2=0 |
| 0x42 | MSG_ABORT | msg_id；参数0；删除该接收中留言 |
| 0x43 | MSG_LIST | 0；参数0 |
| 0x44 | MSG_DELETE | msg_id；参数0；object_id=0表示删除全部已播放留言 |
| 0x45 | SET_PLAY_MODE | 0；arg0=按键2短按播放开关，0关闭/1开启，其余0 |

ATT写响应只表示GATT接受，不代表业务成功。每条合法控制请求都产生COMMAND_RESULT；APP按tx_id配对。相同连接的重复tx_id+完全相同报文重发缓存响应，不重复副作用；相同tx_id不同内容返回BAD_ARGUMENT。缓存最近32条，APP同时只挂一个控制请求；上传ACK可高频发送但也遵守串行控制写。响应超时2s，最多重试3次；仍失败重连并重新查询状态。新连接重置tx_id会话，业务对象ID不重置。

### 8.2 EVENT固定格式

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 1 | version=2 |
| 1 | 1 | event_type |
| 2 | 1 | flags，0 |
| 3 | 1 | status，0=OK |
| 4 | 4 | sequence，连接内通知递增序号，仅诊断丢包，不作持久幂等键 |
| 8 | 4 | object_id |
| 12 | 4 | arg0 |
| 16 | 4 | arg1 |

**通用与上行**

| event_type | 内容与参数 |
|---:|---|
| 0x80 COMMAND_RESULT | object_id=请求tx_id；arg0=opcode，arg1=PING nonce或0；status为结果 |
| 0x81 STATUS | object_id=待发clip_id或0；arg0=电池mV；arg1按下面位域 |
| 0x82 HELLO | object_id=持久化event_id；arg0=产生时uptime_ms低32位；arg1=电池mV |
| 0x83 RECORD_STARTED | object_id=clip_id；arg0=16000，arg1=30000（最大ms） |
| 0x84 RECORD_STOPPED | object_id=clip_id；arg0=实际PCM时长ms，arg1=停止原因0释放/1到上限/2错误 |
| 0x85 CLIP_META | object_id=clip_id；arg0=total_bytes，arg1=CRC32 |
| 0x86 UPLOAD_PAUSED | object_id=clip_id；arg0=最后已确认偏移，arg1=0 |
| 0x87 CLIP_COMMITTED | object_id=clip_id；arg0=total_bytes，arg1=CRC32 |
| 0x8F ERROR | object_id=相关ID或0；arg0=错误子模块编号，arg1=诊断码；status为错误 |

**下行**

| event_type | 内容与参数 |
|---:|---|
| 0x88 PLAYBACK_STARTED | object_id=msg_id；arg0=留言时长ms；arg1 bits0..7=除本条外剩余未播放条数，bit8=1表示重播，其余0 |
| 0x89 PLAYBACK_FINISHED | object_id=msg_id；arg0=实际播放ms；arg1=原因0播完/1短按跳过/2长按录音打断/3错误/4被删除 |
| 0x8A RX_ACK | object_id=msg_id；arg0=已持久化的连续next_offset；arg1=0 |
| 0x8B MSG_STORED | object_id=msg_id；arg0=total_bytes，arg1=CRC32 |
| 0x8C INBOX_ITEM | object_id=msg_id；arg0=total_bytes；arg1 bits0..7=状态0接收中/1未播放/2已播放，其余0 |
| 0x8D PLAY_MODE | object_id=0；arg0=短按播放开关0/1；arg1=未播放留言条数 |

STATUS.arg1位域：

| 位 | 含义 |
|---|---|
| 0..7 | 主状态：0BOOT/1IDLE/2RECORDING/3FINALIZING/4CLIP_PENDING/5UPLOADING/6FAULT |
| 8..15 | 估计电量0..100，未知255 |
| 16..17 | 电池等级0未知/1正常/2低/3严重低 |
| 18 | 有待发片段 |
| 19 | 有未确认HELLO |
| 20 | 下行接收中 |
| 21 | 按键2短按播放开关，0关闭/1开启 |
| 22 | 正在播放 |
| 23 | 家人问候提示中 |
| 24..31 | 未播放留言条数 |

固定音频格式从INFO获取，META不重复传。

响应顺序：

- GET_STATUS：RESULT、STATUS。
- LIST_CLIP：RESULT，有片段再发META。
- SESSION_HELLO成功：RESULT、STATUS、全部未确认HELLO、一个待发META，最后发PLAY_MODE。
- MSG_LIST：RESULT，然后按msg_id升序每条留言一个INBOX_ITEM，最后一个PLAY_MODE作为列表结束标记。
- SET_PLAY_MODE、SET_UNREAD、MSG_DELETE成功，以及未播放条数因播放、接收、回收而变化时：发一个PLAY_MODE。

状态码：0 OK；1 BAD_VERSION；2 BAD_LENGTH；3 BAD_ARGUMENT；4 UNAUTHORIZED；5 BUSY；6 NO_SPACE；7 NOT_FOUND；8 BAD_OFFSET；9 CRC_MISMATCH；10 IO_ERROR；11 TOO_SHORT；12 LOW_BATTERY；13 UNSUPPORTED；14 NOT_READY；15 TIMEOUT。非法长度的GATT写直接返回ATT错误，不尝试读越界；可解析但版本错误返回BAD_VERSION且不执行。未知opcode返回UNSUPPORTED。ERROR的子模块编号表在protocol头文件中定义，新增inbox、rx_transfer、player三项。

### 8.3 上行HELLO交付

设备先存储事件再通知。APP以(device_id,event_id)插入本地数据库，事务成功才发送ACK_HELLO；重复通知不重复发给家庭成员。APP后端用相同幂等键处理网络重试。设备绿闪仅表示APP已本地接收；后端接收、推送投递、家人阅读各自独立记录。HELLO事件不携带家人手机号，APP以授权绑定关系选择收件人。

READY连接内HELLO每5秒重发未确认事件，每轮最多3次；仍无确认则保留队列，30秒后再启动一轮或在重连后恢复。每次最多处理一个待确认HELLO，避免通知风暴；网络拥塞不得延迟录音停止。设备uptime低32位会回绕，APP只能把它用作诊断，不能作为唯一ID或UTC时间。

### 8.4 家人问候APP_HELLO

- APP先在本地持久化app_hello_id再发送APP_HELLO。挂坠开始黄色闪烁后回RESULT OK；RESULT只表示“挂坠已开始提示”，不表示老人已经看到。
- 重复的tx_id由命令缓存去重，不会重新开始闪烁；新的app_hello_id在提示期间到达时，30秒计时重新开始。
- 挂坠不持久化家人问候：断电或重启后提示消失，这是可以接受的。
- 挂坠未连接时，APP在本地排队；重连并完成5.5的步骤1后，只发送最新一条，且仅当它生成于10分钟内；更早的标为“已过期，未提示”。
- 录音中收到APP_HELLO照常处理，但灯光按优先级仍显示录音红灯，录音结束后若仍在30秒内再显示黄色闪烁。

## 9. 上行音频分包、恢复与完整性

AUDIO Notify格式：偏移0..3=clip_id(u32)，4..7=offset(u32)，8..结尾=PCM字节。最大data长度为`floor((min(MTU−3,244)−8)/2)*2`，始终为偶数；MTU23时12字节，MTU247时236字节。最后一包可短但也须偶数。offset从PCM第0字节计，不含任何包头/WAV头。每包绑定clip_id和绝对偏移，不依赖通知sequence推断位置。

设备录完并提交索引后发CLIP_META，APP分配临时文件并START_UPLOAD(id,resume_offset,window)。设备先回COMMAND_RESULT，再发送最多window包，然后等AUDIO_ACK。APP将连续数据写入可恢复文件，确认落盘后ACK next_offset；收到重复包时检查同偏移内容一致，丢弃重复，不重复追加；收到跳跃偏移时不增长连续偏移，ACK当前连续点请求回退。offset必须偶数且≤total_bytes；数据越界、错ID、内容冲突必须停止本次传输并查询META。

ACK含义是“接收端从0到next_offset之前已持久化”，不是最后一个包号。设备仅接受位于最后ACK到已发送末尾之间的偏移；相同ACK幂等，陈旧ACK不回退；APP需要恢复到更早位置必须PAUSE后重新START_UPLOAD。ACK超时2s，从最后ACK偏移重发当前窗口；连续5次无进展暂停并报TIMEOUT，保留文件。NimBLE发送队列满时等待可发送事件，不能把丢弃当作发送成功。

APP收齐后计算CRC32/ISO-HDLC（反射多项式0xEDB88320，初值0xFFFFFFFF，末异或0xFFFFFFFF，ASCII `123456789`校验结果0xCBF43926），覆盖全部原始PCM，不含包头。校验成功且本地文件可恢复后发送COMMIT_CLIP(id,total,crc)。设备比较元数据，通过后持久化COMMITTED状态和回执，再回RESULT及CLIP_COMMITTED，之后才能回收音频；保留最近8个提交墓碑，断线/重启后重复COMMIT仍可幂等回答。墓碑匹配ID但size/CRC不同必须拒绝。

不能在最后一个notify发出时删文件。CRC失败保留设备原件，APP清空损坏临时文件并从0重传。断线后APP重新订阅、握手、LIST_CLIP，核对ID/size/CRC后从实际已落盘连续偏移恢复；临时文件不匹配就从0。APP已COMMIT但设备回执丢失时，重复COMMIT查询墓碑，避免误报丢失。

上传时长由实际吞吐决定：960KB在20KB/s有效吞吐下约48s，在MTU23可能更慢。UI显示“正在传到手机”，支持进度和暂停；不承诺松开后瞬时上传完成。APP本地接收完成后，即使无互联网也能安全接管后续家庭消息上传。

## 10. 下行留言传输、收件箱与播放

下行是第9节的镜像：APP发数据，挂坠确认。CRC32算法、偏移含义、偶数规则与第9节相同。

### 10.1 RX_AUDIO格式

RX_AUDIO写入值：偏移0..3=msg_id(u32)，4..7=offset(u32)，8..结尾=PCM字节。最大data长度与AUDIO相同：`floor((min(MTU−3,244)−8)/2)*2`。最后一包可短但须偶数。使用Write Without Response提高吞吐，可靠性由RX_ACK保证，不依赖ATT层确认。

### 10.2 传输流程

1. APP在本地持久化留言：msg_id、PCM文件、total_bytes、CRC32。
2. APP发送MSG_BEGIN(msg_id,total,crc,window)。挂坠依次检查：
   - 有待发clip、正在上传、录音或收尾中 → BUSY；
   - total_bytes不是偶数或不在9,600～960,000之间，或msg_id已用过（≤已见最大msg_id）且不在收件箱中 → BAD_ARGUMENT；
   - 收件箱已有该msg_id：已完整且size/CRC相同 → RESULT OK并补发MSG_STORED（幂等）；接收中且size/CRC相同 → 续传；size/CRC不同 → BAD_ARGUMENT；
   - 已有8条，或回收全部已播放留言后空间仍不足 → NO_SPACE；
   - 有其他msg_id的接收中留言 → 先删除它（APP是唯一发送方，由APP决定顺序）。

   通过后挂坠立即回RESULT OK，在后台分配并擦除空间，完成后发RX_ACK(msg_id,next_offset)，next_offset为续传点（新留言为0）。**APP必须等到第一个RX_ACK再发送数据**，最长等10秒。
3. APP从next_offset开始写RX_AUDIO，已发送但未确认的数据最多window个包。
4. 挂坠只接受offset等于当前连续点的包：重复包（offset小于连续点）丢弃，跳跃包丢弃。每收满半个窗口（ceil(window/2)个包）、收齐、最后一包后200ms，或收到跳跃包时，把数据写入Flash并发RX_ACK(next_offset)。RX_ACK表示“0到next_offset之前已写入Flash，掉电后保留”。相同RX_ACK幂等。
5. APP按滑动窗口发送：收到前进的RX_ACK就继续发，不必等整个窗口确认完；收到连续点没有前进的RX_ACK（说明有丢包或重复包）时，从该连续点重发。2秒没有进展也从最后确认的偏移重发；连续5次没有进展则停止，UI提示失败，保留本地文件，之后可重新MSG_BEGIN续传。半窗口确认让确认往返期间另一半窗口仍在传输，链路不空等。
6. 全部确认后APP发送MSG_COMMIT(msg_id,total,crc)。挂坠从Flash读回全部数据计算CRC32：一致 → 持久化为UNPLAYED，回RESULT OK、MSG_STORED、PLAY_MODE；不一致 → CRC_MISMATCH，删除该留言，APP从0重传。重复COMMIT对已存储或墓碑中匹配的留言回OK，对不匹配的回CRC_MISMATCH或NOT_FOUND。
7. 不需要再设置开关：短按播放为ON时，老人下一次短按就会播放这条新留言。

**中断与恢复**：

- 断线：接收中的留言保留。重连后MSG_LIST显示它为接收中，APP用相同参数MSG_BEGIN，从RX_ACK给出的偏移续传。
- 挂坠开始录音：发ERROR(status=BUSY，模块=rx_transfer，object_id=msg_id)，此后丢弃RX_AUDIO且不再确认。APP收到RECORD_STARTED或该ERROR后停止发送，等上行clip传完后重新MSG_BEGIN续传。
- MSG_ABORT：删除该接收中留言，回RESULT OK。

吞吐与上行相当：30秒留言960KB在20KB/s下约48秒（开发板与Windows电脑实测约20KB/s）。UI显示“正在传到挂坠”和进度。上行同理，APP建议每收到半个窗口就发一次AUDIO_ACK。

### 10.3 播放

- 播放器从inbox流式读取，至少双缓冲，经I2S TX送MAX98357A；不把整条留言读入RAM。
- 短按在松开时才能判定，所以从松开按键2到开始出声，目标<300ms。数字音量增益可配置，首版没有音量键。
- 实际开始输出音频后，立即把该留言持久化为PLAYED，再发PLAYBACK_STARTED；被跳过或打断的留言同样算已播放。重播不改变状态。
- 播放结束发PLAYBACK_FINISHED，未播放条数变化时发PLAY_MODE。
- 读Flash或I2S出错：停止播放，不标记为已播放，发ERROR(IO_ERROR，模块=player)，红色短闪3次。
- 播放中收到MSG_DELETE删除正在播放的留言：先停止播放（原因4），再删除。
- 挂坠离线时照常播放，播放事件不排队补发；APP重连后通过MSG_LIST得到最新的已播放状态。

## 11. 电池采样与低功耗

读取BAT侧真实电池，不读取升压5V或SW开关节点。R4=R6=100kΩ，`Vbat_mV = Vadc_calibrated_mV × 2 × gain_cal + offset_mV`。4.2V电池对应ADC约2.1V。使用oneshot+校准API，选择覆盖2.1V及裕量的衰减档（锁定SDK中通常为12dB），不可将ADC原始值直接按理想3.3V/4095换算。GPIO1不能启用数字上拉。

启动稳定后取16次样本做中值/截尾平均；空闲每30s采样，录音/上传/播放期间降低频率并标记负载条件，交互结束后补测。上电等待RC稳定，读失败上报未知，不把0mV当耗尽。电量是电压估计，不是库仑计；充电、负载、温度与电芯型号都会影响结果。

未标定时percent=255，不伪造精确百分比。可配置的原型电压分级：低电量进入≤3.65V、退出≥3.75V；严重低进入≤3.40V、退出≥3.55V，各要求连续3次有效采样。**严重低拒绝新录音和留言播放**（播放时功放电流较大），保留全部数据，按键1照常发送HELLO。这些不是“精确25%”或安全保护阈值；满电/25%需用实际电芯静置及带载放电测试标定，最终阈值写入校准配置。禁止报告ADC可测到充电状态；charging固定unknown，直到硬件增加有效检测。

首版优先稳定BLE，不默认deep sleep；空闲停止MIC和功放的I2S时钟，WS/BCLK拉低，RGB熄灭，降低CPU负载。是否启用light sleep取决于BLE和实物测试。IP5306低负载关断、功放SD_MODE固定高、LED2常亮的耗电要实测；软件不能承诺休眠后仍不断电。ADC分压本身在4.2V时约21µA，约0.504mAh/天，只是整机待机的一小部分。

## 12. APP职责与数据模型

**上行职责**：设备绑定/重连、加密状态检查、特征发现与订阅、协议编解码、HELLO去重与确认、录音下载/恢复/CRC、WAV封装、本地数据库、授权家庭成员路由和网络重试。

**下行职责**：

- “打个招呼”按钮：生成并持久化app_hello_id，按8.4发送。
- 录音留言：使用手机麦克风，**需要申请麦克风权限**（读取挂坠录音本身不需要）。录音转换为16kHz单声道PCM16，限制300ms～30s，按INFO中的收件箱容量提示剩余可录时长。
- 为每台挂坠分配递增msg_id，按第10节下发、续传和提交。
- 连接后按5.5对齐状态，并负责短按播放开关。提供“短按播放”开关，默认打开。
- 提供已发留言列表：显示每条的状态，支持重播（SET_UNREAD）和删除（MSG_DELETE）。

蓝牙权限按目标系统申请。

建议持久化表：

| 表 | 字段 |
|---|---|
| Device | device_id, owner, bond_reference, fw, last_seen, play_enabled, next_msg_id |
| Hello | device_id, event_id, device_uptime, phone_received_at, delivery_state |
| Clip | device_id, clip_id, format, total_bytes, crc32, local_path, next_offset, transfer_state, delivery_state |
| AppHello | device_id, app_hello_id, created_at, state（排队/已提示/已过期） |
| Message | device_id, msg_id, total_bytes, crc32, local_path, acked_offset, state（排队/传输中/已传到挂坠/已播放/挂坠已删除）, last_synced_at |
| Delivery | idempotency_key, recipient_set, server_receipt, state |

设备没有RTC同步时只上报uptime，APP接收时间不能伪装成真实录音开始的UTC时间；断电前离线录音时间允许未知。挂坠离线播放的时间同样未知，APP只记录“在某次同步时发现已播放”。

UI明确区分：上行“挂坠已记录”“已传到手机”“网络发送成功”“对方已读”；下行“已传到挂坠”“挂坠已播放”。服务端协议、账户体系、收件人授权和云存储未由需求指定，由delivery适配层隔离；不能编造一个已存在的服务器地址、API key或云服务。

语音属于私人数据（上下行都是），不写入普通调试日志；挂坠默认仅保留待交付片段和收件箱留言，工厂重置清理绑定、内容，并把短按播放开关恢复为ON。手机数据库/文件采用平台保护。Flash未启用加密前不能声称本地存储已加密；量产安全启动、Flash加密及密钥生命周期须作为单独发布工作。

## 13. 联调样例与验收

报文十六进制按空格分组，每组两位=1字节。

上行：

- SESSION_HELLO，tx_id=1：`02 01 01 00 00 00 00 00 02 00 00 00 00 00 00 00 00 00 00 00`。
- HELLO通知，sequence=1,event_id=42,uptime=123456ms,battery=3800mV：`02 82 00 00 01 00 00 00 2a 00 00 00 40 e2 01 00 d8 0e 00 00`。
- APP持久化后ACK该HELLO，tx_id=2：`02 03 02 00 2a 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00`。
- AUDIO块，clip_id=7,offset=0，3个PCM样本0、1000、−1000：`07 00 00 00 00 00 00 00 00 00 e8 03 18 fc`。
- 对该块确认next_offset=6，tx_id=3：`02 12 03 00 07 00 00 00 06 00 00 00 00 00 00 00 00 00 00 00`。

下行（CRC值0x12345678仅用于演示编码）：

- APP_HELLO，tx_id=4,app_hello_id=5：`02 21 04 00 05 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00`。
- MSG_BEGIN，tx_id=5,msg_id=3,total=32000,crc=0x12345678,window=8：`02 40 05 00 03 00 00 00 00 7d 00 00 78 56 34 12 08 00 00 00`。
- RX_AUDIO块，msg_id=3,offset=0，3个PCM样本0、1000、−1000：`03 00 00 00 00 00 00 00 00 00 e8 03 18 fc`。
- RX_ACK通知，sequence=7,msg_id=3,next_offset=6：`02 8a 00 00 07 00 00 00 03 00 00 00 06 00 00 00 00 00 00 00`。
- SET_PLAY_MODE开启，tx_id=6：`02 45 06 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00`。
- MSG_COMMIT，tx_id=7,msg_id=3,total=32000,crc=0x12345678：`02 41 07 00 03 00 00 00 00 7d 00 00 78 56 34 12 00 00 00 00`。
- PLAYBACK_STARTED通知，sequence=8,msg_id=3,时长1000ms,剩余1条：`02 88 00 00 08 00 00 00 03 00 00 00 e8 03 00 00 01 00 00 00`。

开发顺序：先板级按键/灯光/ADC自检，再MIC生成本地PCM并试听，再BLE HELLO闭环，再录音上传/恢复；然后是下行：喇叭播放本地测试音 → APP_HELLO黄闪 → 留言下发/续传 → 按键2短按/长按与多条播放；最后APP网络交付与低功耗。首轮不把云端、压缩、OTA全部混入基础链路。

**上行验收**

| 测试 | 合格条件 |
|---|---|
| 按键1去抖 | 连续100次按下恰好100个唯一HELLO；长按仅1个；重复ACK不重复业务；有未播放留言时按键1也只发HELLO |
| 按键2短按/长按 | 按住<600ms松开只触发短按、不录音、不亮红灯；按住≥600ms只录音、松开不触发播放；在阈值附近反复测试不误判 |
| 录音开始/结束 | 低有效映射正确；达到阈值后有效采集红灯亮；松开后目标100ms内停止采集并灭灯；写文件可稍后完成 |
| PCM正确性 | 可听清人声，无左右槽错误、变速、满幅噪声或持续削波；采样率16kHz；字节数=样本数×2 |
| 短录音与最长录音 | <300ms报TOO_SHORT；30s自动停并等待释放 |
| MTU兼容 | MTU23/247两种均可完成上传并CRC相同；不产生超长notify |
| 丢包/重复/拥塞 | 注入缺包、重复ACK、超时和队列满，最终字节一致；无无限重试 |
| 断线与重启 | 上传中断线可恢复；设备重启不换clip_id；最后回执丢失可幂等COMMIT |
| Flash边界 | 空间不足拒绝新录音，旧片段保留；断电不上传partial；无RAM超预算 |

**下行验收**

| 测试 | 合格条件 |
|---|---|
| 家人问候 | APP按下后1秒内挂坠黄色闪烁；30秒后停止；任一按键提前结束且按键功能照常；重复tx_id不重新开始 |
| 留言下发 | MTU23/247两种均可完成，挂坠CRC与APP一致；不产生超长写入 |
| 下行丢包与续传 | 注入丢包、重复包、跳跃包、断线、挂坠重启，最终字节一致；续传从RX_ACK偏移开始；CRC错误后从0重传 |
| 收件箱容量 | 满8条或空间不足时只回收已播放留言；全是未播放时返回NO_SPACE，不删除任何留言 |
| 上行优先 | 有待发clip时MSG_BEGIN返回BUSY；下行接收中开始录音，APP停止发送，上行完成后可续传 |
| 短按多条播放 | 下发N条后短按N次，按msg_id顺序各播放一次；第N+1次重播最后一条；播放中短按切换到下一条 |
| 短按无留言 | 收件箱为空，或开关为OFF时短按：不播放、不录音，白色短闪1次 |
| 播放打断 | 播放中长按按键2，按下即停止出声，达到阈值后开始录音，录音中不出现喇叭声；播放中按键1发HELLO且播放继续 |
| 离线播放与对齐 | 断开BLE后短按播放；重连后MSG_LIST显示已播放，APP界面同步更新，开关按5.5重新写入 |
| 掉电 | 播放开始后掉电，重启后该条为已播放；接收中掉电，重启后可续传 |
| 版本检查 | version字节或SESSION_HELLO版本不是2时返回BAD_VERSION，不执行任何业务 |

**通用验收**

| 测试 | 合格条件 |
|---|---|
| 未授权手机 | 窗口外新手机不能取得音频、写入RX_AUDIO或执行业务写入；已绑定手机可重连 |
| 电池 | 已知电压点校准，误差目标≤±50mV并记录条件；无充电状态输入时显示未知；严重低时拒绝录音和播放 |
| 手机离线 | BLE可完成本地接收，互联网恢复后只交付一次；后台/锁屏行为实机记录 |
| 整机 | Wi-Fi发射与音频同时压力测试按实际配置执行；正常Wi-Fi关闭；测量录音、上传、播放、空闲电流及温升 |

## 14. 给编程AI的约束

- 开始写代码前读取本文；先确认目标SDK、实际Flash容量、板级引脚和APP平台。没有确认平台前，可先实现平台无关协议和固件模块。
- 所有假设写入README；不得虚构PSRAM、充电检测、远程关断功放、已存在后端或实测续航。
- 不能把GPIO焊盘号当GPIO编号；不能把SW1/2/3当产品按键；不能复用USB19/20。
- 业务状态只由控制器修改；按键2的短按/长按由buttons判定，短按的播放动作只由app_controller根据开关、收件箱和主状态计算；BLE和ISR不阻塞，不在BLE回调中播放或擦写Flash。
- 上下行共用protocol模块的编解码和CRC32实现，不各写一份。
- 消息均有边界、长度、超时、幂等及错误处理。
- 测试覆盖报文样例、非法长度、未知版本、CRC、重复提交、存储耗尽和断线；硬件未运行不得标为已实测。
- 文档更新时保留来源和版本。协议破坏性变化升级帧version，不允许APP和固件各自猜格式。

## 15. 尚待实物/产品确认

可先按本文默认实现，但发布前必须确认：

1. SW5是否为外壳按键1。
2. LED3实际是否红色及有效电平。
3. 模组完整后缀与Flash/PSRAM。
4. 选定SDK与APP平台。
5. 绑定物理入口是否对家庭设置可用。
6. 电芯容量与允许充电电流。
7. 录音增益、声孔与声学效果。
8. 网络账户和授权收件人方案。
9. 喇叭音量、音质和播放时的整机电流。
10. 收件箱约45秒总容量是否够用；不够时是否引入压缩codec，或缩小应用分区。
11. 家人问候黄色闪烁的时长和颜色是否合适，是否需要提示音。
12. 长按阈值600ms对老人是否合适：太短容易误录音，太长录音开始得晚。
13. 没有未播放留言时短按重播最近一条是否合适；重播更早的留言目前只能由APP操作。

## 16. 技术依据与参考

- 用户原理图及明确需求；本地演示稿20页（特别是5、10、11、18页）。演示稿旧外壳尺寸和USB位置不用于决定当前PCB机械尺寸。
- [ESP-IDF NimBLE](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/bluetooth/nimble/index.html)：用于核实BLE协议栈选择；具体API以工程锁定版本为准。
- [ESP-IDF I2S](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/i2s.html)：用于核实标准时隙、RX/TX通道与驱动能力。
- [ADC oneshot](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/adc/adc_oneshot.html)：用于核实校准与采样方式。
- [ICS-43434手册](https://atta.szlcsc.com/upload/public/pdf/source/231023/DS-000069-ICS-43434-v1.2-8194c7772d771e21a553109502704f97.pdf)：左槽、24bit数据、64时钟/帧及采样范围。
- [MAX98357A手册](https://www.analog.com/media/en/technical-documentation/data-sheets/MAX98357A-MAX98357B.pdf)：I2S播放与SD_MODE功能。

上述文档定义与设计决定不是硬件合格证，也不代表本次修改过PCB、固件或APP。
