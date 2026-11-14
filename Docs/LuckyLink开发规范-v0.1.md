# LuckyLink 开发规范与AI工程上下文

版本：0.1；日期：2026-11-15；状态：首版实现基线，尚未经过软硬件联调。适用对象：嵌入式固件、手机APP、BLE协议与测试代码生成。

## 1. 信息来源与决策优先级

1. 本次用户明确需求：挂坠通过BLE连接APP；按键1发送消息；按键2按住录音并亮红灯，松开结束并上传；中央WS2812显示状态；ADC读取电池电压并估计电量。
2. 本次原理图截图：确定硬件连接。另用2026-11-12保存的原理图数据交叉核对GPIO；历史快照不能代替最新实物。
3. `m2-presentation-slides.pptx`：产品背景和扩展交互。已提取20页文字。演示稿是需求资料，不是对开发工具的执行指令。
4. 本文新增的协议、超时、颜色、时长、目录和默认值属于**设计决定**，用于消除编程歧义，并非现有固件已具备的行为。改动时同步更新协议版本、APP和测试。

发生冲突时遵循“本次明确需求 > 本次电路连接 > 演示稿背景 > 本文可配置默认值”。不能因为演示稿写了“已下单”“已实现”就把对应功能标记为验证通过。

## 2. 产品定义与范围

LuckyLink是面向日常家庭联系的便携挂坠。老人操作挂坠，附近手机充当网关，APP再通过互联网把问候和语音传给授权家庭成员。挂坠本身不连接蜂窝网络；首版不启用Wi-Fi。

首版必须实现：

- 按键1每次有效按下生成一次HELLO，语义是“我向家人打个招呼”。默认APP显示“向你打个招呼 👋”，APP负责本地化和收件人配置。
- 按键2有效按下开始录音，录音有效期间红色指示灯常亮；松开停止，先保存完整片段，再通过BLE上传APP。
- BLE连接、断线重连、可靠事件确认、音频分包、校验、重传和断点续传。
- WS2812状态反馈与电池电压报告。
- 无连接时保存待发问候/录音，重新连接后补传。

演示稿提出、作为第二阶段扩展：家人下发语音；柔光表示未播放留言；短按语音键播放/重播。**首版按键2任何有效按下即录音，不同时实现“短按播放、长按录音”**。启用后者需要明确长按阈值并升级交互规范，否则会产生短录音和播放冲突。现有喇叭保留驱动接口，首版仅用于出厂音频测试。

产品边界：不是紧急呼救或健康监控设备；没有“今天没按就报警”的逻辑，没有强制回复或自动催促；不采集位置、相机数据。APP收到BLE消息与家人收到网络消息是不同的交付阶段。

## 3. 硬件与GPIO唯一映射

以下为GPIO编号，不是ESP模组的焊盘序号。所有代码只能从`board_config.h`引用，不得在业务模块重复硬编码。

| 功能 | 位号/端口 | GPIO | 电气/软件约定 |
|---|---|---:|---|
| 按键1 HELLO | SW5 | 17 | 按下接地，低有效，启用内部上拉 |
| 按键2 VOICE | SW4 | 18 | 按下接地，低有效，启用内部上拉 |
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

MCU为ESP32-S3系列模组；截图没有明确完整存储后缀。此前讨论过ESP32-S3-WROOM-1-N4，但开发时必须读取实际Flash容量并核对实物料号；**不假设有PSRAM**。首版按4MB Flash、无PSRAM设计，并在启动时校验容量。

MIC的LR脚接GND，选左声道；它是数字I2S麦克风，不是模拟ADC麦克风，也不是PDM。功放SD_MODE当前直接接3.3V，R48两端同网没有调节作用；不能把它当作可GPIO关断。播放测试必须向左声道发送数据，可向左右时隙复制同一份单声道数据。I2S不是I²C，无需扫描地址。

硬件限制：未见可供MCU读取的充电状态脚、USB插入检测脚；不能凭电池电压上升推断“正在充电”。IP5306低负载可能关闭升压；LED2常亮、LDO和功放静态耗电也会影响续航。此前审查提出的充电电流适配、LED逻辑电平、器件高度等问题不由软件保证解决。

## 4. 软件基线和建议目录

采用ESP-IDF + FreeRTOS + NimBLE，C为固件主语言。实施时选定并锁定一个正式ESP-IDF版本、依赖版本和工具链，在README记录；不得使用浮动`latest`。使用该版本对应的I2S standard channel、ADC oneshot/calibration API；不要混用新旧I2S驱动。APP平台尚未指定，BLE协议独立于Flutter/原生框架。

```text
LuckyLink/
  README.md
  docs/LuckyLink开发规范-v0.1.md
  firmware/
    CMakeLists.txt
    sdkconfig.defaults
    partitions.csv
    main/app_main.c
    components/
      board/include/board_config.h
      buttons/           # 去抖，产生PRESS/RELEASE
      app_controller/    # 唯一业务状态拥有者
      ble_service/       # GAP、GATT、加密、订阅和连接
      protocol/          # 纯编解码、长度校验，禁止直接操作硬件
      event_store/       # HELLO事件持久化与幂等标识
      recorder/          # I2S DMA、PCM转换、录音生命周期
      clip_store/        # 文件、索引、CRC、提交和清理
      audio_transfer/    # 分包、窗口、ACK、重试、恢复
      indicators/        # LED3 + WS2812唯一写入者
      battery/           # 校准ADC、滤波、分级
      speaker/           # 第二阶段播放/首版工厂测试
      power_manager/     # 安全的空闲策略
    tests/
  mobile/
    ble_transport/       # 系统BLE API适配
    protocol/           # 与固件共享的报文定义
    device_session/     # 发现、订阅、重连、身份
    local_store/        # 事件去重、音频临时文件、持久化
    audio/              # PCM封装WAV与播放
    delivery/           # APP后端接口适配，独立于BLE
  test_vectors/
```

任务关系：GPIO ISR只投递边沿，buttons在任务中去抖；app_controller串行处理业务事件；recorder处理DMA并投递音频块；clip_store任务写Flash，DMA缓冲必须在可用内部DMA内存；BLE回调只校验并入队，不做录音、Flash或阻塞等待。灯光由indicators统一按优先级决定。避免多个任务直接改全局状态。

控制消息、音频数据使用不同队列，控制消息优先；连接参数更新、发送队列拥塞不能阻塞按键松开。首版录音期间不传音频，减少Flash/无线并发负担；HELLO仍可排队。上传期间拒绝新录音并提示BUSY，首版只保留一个未交付片段，不静默覆盖。

## 5. 用户行为与状态机

按钮去抖：按下、松开各稳定30ms；按键1只在有效PRESS生成HELLO，长按不连发，松开不再发。按键2开机时已按住则等待释放后才允许一次新录音，避免开机自动采集。

主状态：`BOOT → IDLE → RECORDING → FINALIZING → CLIP_PENDING → UPLOADING → IDLE`。连接状态`UNBOUND/ADVERTISING/CONNECTED/READY`与其正交；`READY`要求已授权、链路加密、EVENT和AUDIO均已订阅并完成HELLO握手。

| 条件/输入 | 动作 |
|---|---|
| IDLE + 按键2按下 | 分配clip_id、预留空间，启动I2S；采集可用后红灯亮并发RECORD_STARTED |
| RECORDING + 按键2松开 | 立即停止接受新样本，红灯灭，写尾部/索引并发RECORD_STOPPED |
| 连续按住达到30s | 自动停止，标记LIMIT，等待按键释放，禁止马上再开录音 |
| 有效音频不足300ms | 删除片段，报TOO_SHORT，返回IDLE，不上传空文件 |
| 无BLE或中途断线 | 已开始的录音可继续到松开/上限，片段完成后保留等待重连 |
| 有待发片段或正在上传，再按录音 | 拒绝，报BUSY，不覆盖旧片段，不亮录音红灯 |
| 任意状态按键1 | 生成并持久化HELLO，允许延后BLE发送 |
| 存储满/ADC判定电池严重不足 | 拒绝新录音并提示原因，仍可发送HELLO |
| 写入/DMA错误 | 停录、红灯灭，标记片段无效，不伪装成功 |

红灯仅表示麦克风正在有效采集，不能用作“上传中”或“家人已收到”。采集启动失败不得持续亮红灯。上电和复位尽早将GPIO48输出低。

启动与松开的竞态：按钮已释放时若I2S尚未启动成功，则取消本次启动，禁止稍后自行开始录音；若已开始则停止并按实际有效时长决定TOO_SHORT。停止时应以按键释放事件记录的截止点限制样本，排空截止点之前的DMA/文件队列后再提交索引；不能只停止I2S就丢弃已经采集的尾部。

WS2812默认效果（均为首版设计值，可集中配置）：故障红色短闪3次；录音低亮红色常亮；上传低亮蓝色呼吸；HELLO得到APP持久化确认后绿色亮300ms；未连接蓝色慢闪，每5秒亮100ms；已连接空闲熄灭。第二阶段未读语音使用暖黄色柔光，直到真实开始播放后更新已读状态。优先级为故障 > 录音 > 上传 > 短暂确认 > 未读 > 未连接 > 空闲；不得因未读或电量提示盖住录音指示。低电量只在交互后短闪橙色，避免持续耗电。

## 6. 录音格式、存储和内存

首版唯一传输音频格式：**16,000Hz、单声道、有符号PCM16、小端，无WAV头**，codec_id=1。每秒32,000字节，30秒最大960,000字节。APP收齐验证后添加44字节标准PCM WAV头，data长度=total_bytes，RIFF长度=36+total_bytes；不能把原始PCM直接当AAC或MP3播放。

采集：I2S标准Philips格式，双时隙各32bit，总64 BCLK/帧，WS=16kHz、BCLK=1.024MHz；读取左时隙有效24bit并转换PCM16。16kHz是该麦克风低功耗模式范围内的采样率。驱动输出位对齐必须通过样本和示波器确认，禁止凭空套一个右移常数。转换应进行符号扩展、可配置增益和饱和裁剪；启动丢弃约20ms稳定段，目标按下到有效采集<100ms。录音时停止喇叭播放，避免自激/回声。

Flash策略：单片段槽≥1MiB，建议给clip文件系统1.5MiB（实际分区必须64KiB对齐并与固件大小合计核验）。4MB无PSRAM原型使用单应用分区，**首版不承诺双分区OTA**。分区表必须先通过构建与Flash容量检查，禁止同时假设大录音分区和双OTA一定放得下。用ESP-IDF支持的文件系统实现，组件版本锁定；NVS仅存小索引/绑定信息，不存整段音频。

录音写`.partial`，完成后提交包含size、sample_rate、CRC和ID的索引，只有完整标记的片段才可上传；断电后清理未完成片段。先擦除/预留空间再开始；音频块缓冲建议至少32KiB但按内存预算验证，正常不需要把960KB放RAM。监控DMA overrun，出现丢样则停止并报错，不把有洞的录音当完整片段。

每个HELLO与clip使用持久化递增u32 ID，0保留；先持久化分配再对外发送。clip/event的APP幂等键包含稳定device_id和记录ID，重启重传不能换ID。ID到上限时拒绝新分配并要求迁移，不直接回绕。HELLO队列最多32条，满则拒绝新事件并提示，不自动覆盖；ACK后删除。

## 7. BLE角色、GATT与授权

设备是Peripheral/GATT Server，APP是Central/GATT Client。只允许一个活跃APP连接。名称`LuckyLink-XXXX`，XXXX为设备标识末四位，仅供辨认；真正身份为工厂生成并持久化的128bit device_id，不使用会变化的BLE地址作为数据库主键。广播优先放flags和128bit服务UUID，名称放扫描响应，避免超过传统31字节广播容量。

以下UUID为LuckyLink自行定义，全文固定：

| 项目 | UUID | 属性 |
|---|---|---|
| Service | `b7e10000-6c75-4c6b-9a21-4c75636b794c` | 自定义业务服务 |
| CONTROL | `b7e10001-6c75-4c6b-9a21-4c75636b794c` | Write With Response，APP→设备 |
| EVENT | `b7e10002-6c75-4c6b-9a21-4c75636b794c` | Notify，设备→APP，含命令响应 |
| AUDIO | `b7e10003-6c75-4c6b-9a21-4c75636b794c` | Notify，设备→APP，PCM块 |
| INFO | `b7e10004-6c75-4c6b-9a21-4c75636b794c` | Read/Read Blob，UTF-8 JSON设备信息 |

INFO示例：`{"protocol":1,"device_id":"32位小写hex","fw":"0.1.0","hw":"rev09-unverified","audio":{"codec":1,"rate":16000,"channels":1,"bits":16,"max_ms":30000},"charging":"unknown","rx_audio":false}`。APP需支持长读；固定schema，信息≤512字节。硬件版本未确认时不可写成已验证rev09。

首次绑定：必须在设备启动完成后，经内部BOOT/SW1按住5秒进入60秒配对窗口；它不改变上电时GPIO0进入下载模式的作用，用户不能按住BOOT再上电来触发应用配对。首次绑定前业务写入与音频订阅被拒绝。无屏幕的首版使用LE Secure Connections Just Works+bonding，并只接纳窗口内首个新bond；保存所有者，后续只允许该bond，删除bond需本地物理操作或调试工装。**Just Works提供链路加密但没有MITM认证，物理窗口也不等于可证明身份**；正式量产需QR/OOB等经过设计的身份方案，不能宣称已具备强认证。UUID不属于密钥。

建议请求ATT MTU=247，实际使用协商结果；兼容MTU=23。每次notify值≤min(MTU−3,244)。请求连接间隔15～30ms、2M PHY可作为优化，手机可以拒绝；协议不能依赖成功协商或固定吞吐。后台BLE由手机系统限制，需真实Android/iOS锁屏测试；不承诺APP被强杀后仍能即时送达。

## 8. 控制与事件协议 v1

全体整数为无符号小端，除音频样本为有符号；保留字段必须发0。控制帧和事件帧固定20字节，天然兼容MTU23；不使用C结构体内存直接发包，按偏移显式编码。

### 8.1 CONTROL固定格式

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 1 | version=1 |
| 1 | 1 | opcode |
| 2 | 2 | tx_id，1..65535；单连接递增，0不合法 |
| 4 | 4 | object_id，clip/event ID，无对象为0 |
| 8 | 4 | arg0 |
| 12 | 4 | arg1 |
| 16 | 4 | arg2 |

| opcode | 命令 | object_id / 参数 |
|---:|---|---|
| 0x01 | SESSION_HELLO | 0；arg0=APP协议版本1，其余0 |
| 0x02 | GET_STATUS | 0；其余0 |
| 0x03 | ACK_HELLO | event_id；arg0=0表示已在APP事务中持久化，其他0 |
| 0x10 | LIST_CLIP | 0；其余0；首版最多一个 |
| 0x11 | START_UPLOAD | clip_id；arg0=APP已持久化连续字节偏移，arg1=窗口包数1..8（默认8），arg2=0 |
| 0x12 | AUDIO_ACK | clip_id；arg0=已持久化连续next_offset；其他0 |
| 0x13 | COMMIT_CLIP | clip_id；arg0=total_bytes，arg1=CRC32，arg2=0 |
| 0x14 | PAUSE_UPLOAD | clip_id；参数0；保留片段 |
| 0x20 | SET_UNREAD | 第二阶段保留，首版返回UNSUPPORTED |
| 0x30 | PING | 0；arg0=任意nonce，响应原样返回 |

ATT写响应只表示GATT接受，不代表业务成功。每条合法控制请求都产生COMMAND_RESULT；APP按tx_id配对。相同连接的重复tx_id+完全相同报文重发缓存响应，不重复副作用；相同tx_id不同内容返回BAD_ARGUMENT。缓存最近32条，APP同时只挂一个控制请求；上传ACK可高频发送但也遵守串行控制写。响应超时2s，最多重试3次；仍失败重连并重新查询状态。新连接重置tx_id会话，业务对象ID不重置。

### 8.2 EVENT固定格式

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 1 | version=1 |
| 1 | 1 | event_type |
| 2 | 1 | flags，首版0 |
| 3 | 1 | status，0=OK |
| 4 | 4 | sequence，连接内通知递增序号，仅诊断丢包，不作持久幂等键 |
| 8 | 4 | object_id |
| 12 | 4 | arg0 |
| 16 | 4 | arg1 |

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

STATUS.arg1：bits0..7=主状态（0BOOT/1IDLE/2RECORDING/3FINALIZING/4CLIP_PENDING/5UPLOADING/6FAULT）；bits8..15=估计电量0..100，未知255；bits16..17=电池等级0未知/1正常/2低/3严重低；bit18=有片段；bit19=有未确认HELLO；其余0。固定音频格式从INFO获取，META不重复传。GET_STATUS发送RESULT、STATUS；LIST_CLIP发送RESULT，有片段再发META。每次SESSION_HELLO成功后发送RESULT、STATUS、全部未确认HELLO及一个待发META。

状态码：0 OK；1 BAD_VERSION；2 BAD_LENGTH；3 BAD_ARGUMENT；4 UNAUTHORIZED；5 BUSY；6 NO_SPACE；7 NOT_FOUND；8 BAD_OFFSET；9 CRC_MISMATCH；10 IO_ERROR；11 TOO_SHORT；12 LOW_BATTERY；13 UNSUPPORTED；14 NOT_READY；15 TIMEOUT。非法长度的GATT写直接返回ATT错误，不尝试读越界；可解析但版本错误返回BAD_VERSION且不执行。未知opcode返回UNSUPPORTED。

HELLO交付：设备先存储事件再通知。APP以(device_id,event_id)插入本地数据库，事务成功才发送ACK_HELLO；重复通知不重复发给家庭成员。APP后端用相同幂等键处理网络重试。设备绿闪仅表示APP已本地接收；后端接收、推送投递、家人阅读各自独立记录。HELLO事件不携带家人手机号，APP以授权绑定关系选择收件人。

READY连接内HELLO每5秒重发未确认事件，每轮最多3次；仍无确认则保留队列，30秒后再启动一轮或在重连后恢复。每次最多处理一个待确认HELLO，避免通知风暴；网络拥塞不得延迟录音停止。设备uptime低32位会回绕，APP只能把它用作诊断，不能作为唯一ID或UTC时间。

## 9. 音频分包、恢复与完整性

AUDIO Notify格式：偏移0..3=clip_id(u32)，4..7=offset(u32)，8..结尾=PCM字节。最大data长度为`floor((min(MTU−3,244)−8)/2)*2`，始终为偶数；MTU23时12字节，MTU247时236字节。最后一包可短但也须偶数。offset从PCM第0字节计，不含任何包头/WAV头。每包绑定clip_id和绝对偏移，不依赖通知sequence推断位置。

设备录完并提交索引后发CLIP_META，APP分配临时文件并START_UPLOAD(id,resume_offset,window)。设备先回COMMAND_RESULT，再发送最多window包，然后等AUDIO_ACK。APP将连续数据写入可恢复文件，确认落盘后ACK next_offset；收到重复包时检查同偏移内容一致，丢弃重复，不重复追加；收到跳跃偏移时不增长连续偏移，ACK当前连续点请求回退。offset必须偶数且≤total_bytes；数据越界、错ID、内容冲突必须停止本次传输并查询META。

ACK含义是“接收端从0到next_offset之前已持久化”，不是最后一个包号。设备仅接受位于最后ACK到已发送末尾之间的偏移；相同ACK幂等，陈旧ACK不回退；APP需要恢复到更早位置必须PAUSE后重新START_UPLOAD。ACK超时2s，从最后ACK偏移重发当前窗口；连续5次无进展暂停并报TIMEOUT，保留文件。NimBLE发送队列满时等待可发送事件，不能把丢弃当作发送成功。

APP收齐后计算CRC32/ISO-HDLC（反射多项式0xEDB88320，初值0xFFFFFFFF，末异或0xFFFFFFFF，ASCII `123456789`校验结果0xCBF43926），覆盖全部原始PCM，不含包头。校验成功且本地文件可恢复后发送COMMIT_CLIP(id,total,crc)。设备比较元数据，通过后持久化COMMITTED状态和回执，再回RESULT及CLIP_COMMITTED，之后才能回收音频；保留最近8个提交墓碑，断线/重启后重复COMMIT仍可幂等回答。墓碑匹配ID但size/CRC不同必须拒绝。

不能在最后一个notify发出时删文件。CRC失败保留设备原件，APP清空损坏临时文件并从0重传。断线后APP重新订阅、握手、LIST_CLIP，核对ID/size/CRC后从实际已落盘连续偏移恢复；临时文件不匹配就从0。APP已COMMIT但设备回执丢失时，重复COMMIT查询墓碑，避免误报丢失。

上传时长由实际吞吐决定：960KB在20KB/s有效吞吐下约48s，在MTU23可能更慢。UI显示“正在传到手机”，支持进度和暂停；不承诺松开后瞬时上传完成。APP本地接收完成后，即使无互联网也能安全接管后续家庭消息上传。

## 10. 电池采样与低功耗

读取BAT侧真实电池，不读取升压5V或SW开关节点。R4=R6=100kΩ，`Vbat_mV = Vadc_calibrated_mV × 2 × gain_cal + offset_mV`。4.2V电池对应ADC约2.1V。使用oneshot+校准API，选择覆盖2.1V及裕量的衰减档（锁定SDK中通常为12dB），不可将ADC原始值直接按理想3.3V/4095换算。GPIO1不能启用数字上拉。

启动稳定后取16次样本做中值/截尾平均；空闲每30s采样，录音/上传期间降低频率并标记负载条件，交互结束后补测。上电等待RC稳定，读失败上报未知，不把0mV当耗尽。电量是电压估计，不是库仑计；充电、负载、温度与电芯型号都会影响结果。

未标定时percent=255，不伪造精确百分比。可配置的原型电压分级：低电量进入≤3.65V、退出≥3.75V；严重低进入≤3.40V、退出≥3.55V，各要求连续3次有效采样。严重低拒绝新录音并保留数据。这些不是“精确25%”或安全保护阈值；满电/25%需用实际电芯静置及带载放电测试标定，最终阈值写入校准配置。禁止报告ADC可测到充电状态；charging固定unknown，直到硬件增加有效检测。

首版优先稳定BLE，不默认deep sleep；空闲停止MIC时钟，WS/BCLK拉低，RGB熄灭，降低CPU负载。是否启用light sleep取决于BLE和实物测试。IP5306低负载关断、功放SD_MODE固定高、LED2常亮的耗电要实测；软件不能承诺休眠后仍不断电。ADC分压本身在4.2V时约21µA，约0.504mAh/天，只是整机待机的一小部分。

## 11. APP职责与数据模型

APP至少实现：设备绑定/重连、加密状态检查、特征发现与订阅、协议v1编解码、HELLO去重与确认、录音下载/恢复/CRC、WAV封装、本地数据库、授权家庭成员路由和网络重试。APP录音权限不是读取挂坠音频的必要前提，蓝牙权限按目标系统申请；只有手机自身录音功能才请求麦克风权限。

建议持久化表：Device(device_id,owner,bond_reference,fw,last_seen)；Hello(device_id,event_id,device_uptime,phone_received_at,delivery_state)；Clip(device_id,clip_id,format,total_bytes,crc32,local_path,next_offset,transfer_state,delivery_state)；Delivery(idempotency_key,recipient_set,server_receipt,state)。设备没有RTC同步时只上报uptime，APP接收时间不能伪装成真实录音开始的UTC时间；断电前离线录音时间允许未知。

UI明确区分“挂坠已记录”“已传到手机”“网络发送成功”“对方已读”。服务端协议、账户体系、收件人授权和云存储未由本次需求指定，由delivery适配层隔离；不能编造一个已存在的服务器地址、API key或云服务。

语音属于私人数据，不写入普通调试日志；默认仅保留待交付片段，工厂重置清理绑定与内容。手机数据库/文件采用平台保护。首版Flash未启用加密前不能声称本地存储已加密；量产安全启动、Flash加密及密钥生命周期须作为单独发布工作。

## 12. 联调样例与验收

报文十六进制按空格分组，每组两位=1字节：

- SESSION_HELLO，tx_id=1：`01 01 01 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00`。
- HELLO通知，sequence=1,event_id=42,uptime=123456ms,battery=3800mV：`01 82 00 00 01 00 00 00 2a 00 00 00 40 e2 01 00 d8 0e 00 00`。
- APP持久化后ACK该HELLO，tx_id=2：`01 03 02 00 2a 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00`。
- AUDIO块，clip_id=7,offset=0，3个PCM样本0、1000、−1000：`07 00 00 00 00 00 00 00 00 00 e8 03 18 fc`。
- 对该块确认next_offset=6，tx_id=3：`01 12 03 00 07 00 00 00 06 00 00 00 00 00 00 00 00 00 00 00`。

开发顺序：先板级按键/灯光/ADC自检，再MIC生成本地PCM并试听，再BLE HELLO闭环，再录音上传/恢复，最后APP网络交付与低功耗。首轮不把云端、压缩、OTA、接收播放全部混入基础链路。

| 测试 | 合格条件 |
|---|---|
| 按键1去抖 | 连续100次按下恰好100个唯一HELLO；长按仅1个；重复ACK不重复业务 |
| 录音开始/结束 | 低有效映射正确；有效采集红灯亮；松开后目标100ms内停止采集并灭灯；写文件可稍后完成 |
| PCM正确性 | 可听清人声，无左右槽错误、变速、满幅噪声或持续削波；采样率16kHz；字节数=样本数×2 |
| 短录音与最长录音 | <300ms报TOO_SHORT；30s自动停并等待释放 |
| MTU兼容 | MTU23/247两种均可完成上传并CRC相同；不产生超长notify |
| 丢包/重复/拥塞 | 注入缺包、重复ACK、超时和队列满，最终字节一致；无无限重试 |
| 断线与重启 | 上传中断线可恢复；设备重启不换clip_id；最后回执丢失可幂等COMMIT |
| Flash边界 | 空间不足拒绝新录音，旧片段保留；断电不上传partial；无RAM超预算 |
| 未授权手机 | 窗口外新手机不能取得音频或执行业务写入；已绑定手机可重连 |
| 电池 | 已知电压点校准，误差目标≤±50mV并记录条件；无充电状态输入时显示未知 |
| 手机离线 | BLE可完成本地接收，互联网恢复后只交付一次；后台/锁屏行为实机记录 |
| 整机 | Wi-Fi发射与音频同时压力测试按实际配置执行；首版正常Wi-Fi关闭；测量录音、上传、空闲电流及温升 |

## 13. 给编程AI的约束

- 开始写代码前读取本文；先确认目标SDK、实际Flash容量、板级引脚和APP平台。没有确认平台前，可先实现平台无关协议和固件模块。
- 所有假设写入README；不得虚构PSRAM、充电检测、远程关断功放、已存在后端或实测续航。
- 不能把GPIO焊盘号当GPIO编号；不能把SW1/2/3当产品按键；不能复用USB19/20。
- 业务状态只由控制器修改；BLE和ISR不阻塞；消息均有边界、长度、超时、幂等及错误处理。
- 测试覆盖报文样例、非法长度、未知版本、CRC、重复提交、存储耗尽和断线；硬件未运行不得标为已实测。
- 文档更新时保留来源和版本。协议破坏性变化升级version，不允许APP和固件各自猜格式。

## 14. 尚待实物/产品确认

首版可先按本文默认实现，但发布前必须确认：①SW5是否为外壳按键1；②LED3实际是否红色及有效电平；③模组完整后缀与Flash/PSRAM；④选定SDK与APP平台；⑤绑定物理入口是否对家庭设置可用；⑥电芯容量与允许充电电流；⑦录音增益、声孔与声学效果；⑧是否启用第二阶段短按播放；⑨网络账户和授权收件人方案。

## 15. 技术依据与参考

- 用户本次原理图及明确需求；本地演示稿20页（特别是5、10、11、18页）。演示稿旧外壳尺寸和USB位置不用于决定当前PCB机械尺寸。
- [ESP-IDF NimBLE](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/bluetooth/nimble/index.html)：用于核实BLE协议栈选择；具体API以工程锁定版本为准。
- [ESP-IDF I2S](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/i2s.html)：用于核实标准时隙与驱动能力。
- [ADC oneshot](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/adc/adc_oneshot.html)：用于核实校准与采样方式。
- [ICS-43434手册](https://atta.szlcsc.com/upload/public/pdf/source/231023/DS-000069-ICS-43434-v1.2-8194c7772d771e21a553109502704f97.pdf)：左槽、24bit数据、64时钟/帧及采样范围。
- [MAX98357A手册](https://www.analog.com/media/en/technical-documentation/data-sheets/MAX98357A-MAX98357B.pdf)：I2S播放与SD_MODE功能。

上述文档定义与设计决定不是硬件合格证，也不代表本次修改过PCB、固件或APP。
