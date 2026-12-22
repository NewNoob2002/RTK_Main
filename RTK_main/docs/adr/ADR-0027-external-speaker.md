# ADR-0027 外置喇叭报警器（ExternalSpeak）与报警器协议 v2

- 状态：**已实施**（PR #4 `6934f28` 合入 `main`；E2 v2 协议、双板台架 HIL B1–B7、室外 100% 音量 `≥85 dB(A)@1 m` 声压及仅光静默联调均已 PASS）
- 日期：2026-12-09
- 范围：外置喇叭固件工程（`../ExternalSpeak/`）、报警器协议 v2（`docs/protocol/alarm_protocol.md`）、RTK 侧 v2 支持、与 rtk_main 的组件复用
- 硬件：`P2_BUZZER_V1.0.pdf`（2026-11-26，ESP32-WROOM-32E）

## 背景

- RTK 已实现报警器协议 v1（0x40 状态 / 0x41 心跳，`DevProtoAlarm.h` 冻结），会话上限 2（手机 + 报警器），报警器白名单与配对窗口（`LinkManager`）。
- 报警档案已随 ADR-0026 实现：每种报警类型有 `sound` 音型编号，但 `kLimitsSounds = 1`（`main/modules/fence/FenceStore.hpp:44`），尚无设备能播放多音型。
- 旧 `ExternalSpeak/main/main.c`（git 中）是 MAX98357A 单机测试固件，引脚为 WS=25/BCLK=26/DIN=22/SD=21，与新板不符；工作区中该工程已删除，重新建立。
- `test_apps/rtk_spp_peer` 已是一个模拟报警器的 SPP 客户端（心跳、回连、NVS 目标、复位后 5.5 s 首连推迟），可作为喇叭蓝牙部分的起点。

## 硬件事实（P2_BUZZER V1.0）

| ESP32 GPIO | 网络 | 用途 / 方向 |
|---|---|---|
| 26 | BCLK | I2S 位时钟，输出 |
| 27 | LRCLK | I2S 字时钟，输出 |
| 22 | DIN | I2S 数据，输出 |
| 21 | SD_MODE | MAX98357A 关断（低 = 关断），输出 |
| 23 | HFP6291_EN | 升压使能（R253 下拉），输出 |
| 25 | INN_DAC | 方案二 NS4110B 的 DAC 输入；本版不用，保持高阻 |
| 32 / 33 | I2C_SDA / I2C_SCL | SGM41513（地址 0x1A），R266/R267 4.7k 上拉 |
| 36 | ON_OFF_ADC | U3 OUT 分压（50k/100k）：高 = 按键开机，低 = 仅 USB 供电（充电态） |
| 39 | BAT_V_ADC | 电池电压 |
| 34 | USB_Detec | SGM41513 nPG |
| 35 | PWR_CHG | SGM41513 STAT |
| 16 | TELL_MCU_KEY | 经 R264 驱动 Q16（2N7002）栅极，Q16 漏极拉低 U3 KEY；**仅输出** |
| 1 / 3 | TXD0 / RXD0 | CH340E 串口与自动下载 |

结论：

1. **功放为 MAX98357A，走 I2S。** VCC_5V 必须保持 5 V（R244 不焊）；7 V 方案仅适用于 NS4110B。
2. **ESP32 读不到 S2 按键。** S2 接 U3 KEY，GPIO16 只接 Q16 栅极（R84 10k 下拉），MOSFET 栅极与漏极绝缘，GPIO16 无法感知 KEY 电平。
   GPIO16 的用途是“模拟按键”：拉高使 Q16 导通、KEY 接地，持续时长超过 U3 的长按阈值（注释 2.5 s）时 U3 翻转 OUT 完成软件关机。
   ESP32 唯一能间接看到的是 U3 OUT 状态（GPIO36）：电池供电时 OUT 变低即 3V3 掉电，来不及处理；USB 在位时可看到 OUT 翻转。
   短按是否改变 OUT 已在 E0 实测（见下节）。
3. 关断升压（GPIO23 低）后电池电压仍经 L/D6 到 VCC_5V，静音省电必须同时拉低 SD_MODE。
4. 无 LED。

**硬件建议（下一版）**：把 KEY 网络经二极管（阴极接 KEY）接到一个空闲输入脚，内部/外部上拉到 3V3，按下读低（同 P2 主板 `powerKey.keyDetectGpio` 做法）；
LED 也接空闲脚。可用的非 strapping 空闲脚：GPIO4、17、18、19、13、14（避开 0/2/5/12/15）。

## E0 板级实测（2026-12-09，CH340X 板，`ExternalSpeak` E0 固件）

| 项 | 结果 |
|---|---|
| 串口芯片 | CH340E 第 6 脚是 TNOW 而非 DTR（原理图符号标错），空闲时自动下载电路把 IO0 拉低，上电恒进下载模式；换 CH340X 后正常。CH340X 打开串口时偶发复位 |
| I2S + MAX98357A | 1 kHz、哔哔、双音、警笛、20%/60% 音量均正常；升压先开 10 ms 后拉高 SD_MODE，关闭反序，无复位；60% 音量 VBAT 4.21→4.17 V；**2026-12-14 室外 100% 音量实测满足 ≥85 dB(A)@1 m（REQ-001 PASS）** |
| SGM41513 | 0x1A 唯一 I2C 设备，可读写；上电后 REG08 识别 CDP、快充；REG09 WD=1（I2C 看门狗超时，寄存器回默认），REG02=0xB4（≠ P2 的 0x34）。正式固件须喂狗或关看门狗，并写本板充电配置 |
| BAT_V_ADC | 100k/100k 分压，×2 换算 4.21 V，与满电吻合 |
| ON_OFF_ADC | U3 开 ≈ VBAT（4.2 V），关 ≈ 0.2 V |
| nPG / STAT | 插 USB：nPG=0、STAT=0（充电）；拔 USB：两者变 1，与 REG08 一致 |
| U3 关 + 拔 USB | ESP32 立即掉电（3V3 在 U3 之后，USB 在位时绕过 U3） |
| S2 短按（关机态） | 开机 |
| S2 短按（开机态） | 无反应，ESP32 也收不到 |
| S2 长按 ≈3 s（开机态） | U3 硬件直接关断，ESP32 无预警、来不及记录或发 0xB5 |
| GPIO16 拉高 3 s（开机态，USB 在位） | U3 OUT 在拉高后 3.0 s 变低，可软件关机；同一 3 s 时长前一次未触发，阈值接近 3 s，**固件取 4 s** |
| GPIO16 拉高 0.3/1.5 s（U3 关机态，USB 在位） | 不能把 U3 开回来 |

结论：

1. 软件关机可行：先发 0xB5 关机通知、关功放与升压，再拉 GPIO16 ≥ 4 s。
2. 用户长按 S2 关机时喇叭无法通知 RTK，RTK 侧按断链处理（喇叭不在线，不会本地报警）。下一版硬件把 KEY 接到 GPIO 后可在 U3 阈值前检测长按并先发 0xB5。
3. USB 在位且 ON_OFF 低时 ESP32 仍运行，固件进入“仅充电”模式：不连蓝牙、不出声。

## 用户决定（2026-12-09）

1. 功放为 MAX98357A。
2. 按键：TELL_MCU_KEY 不能读 S2（见上）；用户确认后续硬件增加按键检测，LED 后续加。
3. 一台 RTK 同时最多连接 1 个喇叭和 1 部手机。
4. 同意协议调整：按键事件降为预留、0x41 加供电标志、0x40 加档案音型、无按键配对流程。
5. **报警来源**：喇叭与 RTK 断链时喇叭本地报警（参数由 RTK 经 0xB3 下发并存喇叭 NVS）；其他报警全部按 RTK 下发，RTK 无报警事件时喇叭不响。
6. v2 新增报文 ID 从 0xB1 起（用户确认不与 App 厂商冲突）：0xB1 HELLO、0xB2 按键（预留）、0xB3 提示参数、0xB4 试响、0xB5 链路控制、0xB6 信息查询；0xB7–0xBF 预留。

## 决策

### 1. 工程位置与结构

`RTK_Main/ExternalSpeak/` 为独立 ESP-IDF v6.1 工程，与 `RTK_main/test_apps/rtk_spp_peer` 相同方式用 `EXTRA_COMPONENT_DIRS` 引用 `../RTK_main/components/` 下的通用组件，不复制源码。
模块：`audio`（I2S + 音型合成 + 功放电源时序）、`link`（SPP 客户端 + 协议 v2 + 重连）、`power`（电量、充电、开关机）、`store`（NVS：目标 RTK、0xB3 参数、统计）、`console`（串口调试）。

### 2. 协议编解码

- 新增冻结头 `components/device_proto/include/DevProtoAlarmV2.h`（C，无状态纯函数，两端共用），覆盖 0x40 v2、0x41 power_flags、0xB1、0xB3、0xB4、0xB5，0xB2、0xB6 只预留编号；
  `DevProtoAlarm.h` 不改，v1 编解码继续使用。
- 主机单元测试覆盖每条报文的编码 / 解码 / 长度不足 / 多余字节忽略，以及 v1 解码器读 v2 0x40 的兼容性。

### 3. 复用

| 来源 | 方式 |
|---|---|
| `components/device_proto`、`stream_demux`、`bt_reconnect`、`app_fw` | 直接引用 |
| `test_apps/rtk_spp_peer`（Peer.c、ReconnectBridge） | 复制为喇叭 `link` 模块起点，按 v2 改写 |
| `main/board/PowerLogic`（电量平滑、充电状态） | 迁到 `components/power_logic`（纯 C++，主机可测），RTK 与喇叭共用；单独分支，需过门禁与 P2 回归 |
| `main/board/Charger`（SGM41513） | 迁到 `components/sgm41513`（依赖 IDF i2c_master），同上 |
| 旧 `ExternalSpeak/main/main.c` | 参考波形合成与 NVS 运行记录，引脚按新板 |

### 4. 音型

喇叭内置音型表（0 快间断，1 慢间断，2 警笛，3 双音），HELLO 上报 `tone_count`。
RTK 已将 `kLimitsSounds` 提至 4，MQTT 与网页档案编辑共用该上限。

### 4a. 状态查询与参数权威（SPK1，2026-12-21 修订）

- **参数权威**：喇叭默认参数由喇叭上位机设置。P2 未显式设置 `spk.*`（NVS `alarm/spk` 无记录）时，握手后只发 0xB3 QUERY 回读，沿用喇叭值；显式设置后以 P2 为准下发 SET；`freset` 后恢复沿用。理由：上位机是现场调整喇叭默认值的唯一入口，原“每次连接都下发 P2 值”会把上位机的设置覆盖成 P2 默认值。代价：P2 显式设置后，上位机后续修改会在下次连接时被覆盖，需要 `freset` 才能回到沿用。
- **只读状态**：RTK 保存 HELLO 身份，旁路解析心跳 power_flags，合成只读快照；手机 0x45、网页 `status.spk`、控制台 `bt alarm` 同源显示。手机不提供参数设置（用户 2026-12-21 决定）。
- 不改冻结头与 ExternalSpeak：0xB3 QUERY 及应答在 E2 已实现于喇叭侧。

### 5. 分阶段

1. **E0 板级验证（已完成，见上节）**（`/dev/ttyUSB0`）：I2S 出声、SD_MODE/升压时序与静态电流、SGM41513 通信、ADC（电池、ON_OFF）、GPIO16 软件关机、U3 短按/长按行为实测。
2. **E1 v1 联调**：喇叭作为 SPP 客户端跑通 0x40/0x41，与 P2 主板联调回连。
3. **E2 协议 v2（MVP 已实施）**：`DevProtoAlarmV2.h` + 主机测试；两端实现 0xB1/0xB3（含应答确认与有界重试）/0xB4/0xB5、0x40 音型、断链本地报警与回连。首帧 0x41 准入后用 0xB1 协商；本机仅光/禁声围栏下外置喇叭等级置 0 保持静默。
   连接建立（2026-12-13 / 2026-12-14 用户确认）：喇叭作为 SPP 客户端（`ESP_BT_IO_CAP_IO` + `ESP_SPP_SEC_AUTHENTICATE`），由上位机经喇叭控制台扫描（Classic BT inquiry）并选定目标 RTK 后发起连接；RTK 侧不主动发现喇叭，按 REQ-016 对未加白名单的喇叭走与手机完全一致的 SSP 数字比较（`CFM_REQ`）确认/拒绝路径（开窗确认准入并写入白名单，窗外直接拒绝，预置白名单则免开窗自动接受）。首次配对建绑后，未擦除 NVS 蓝牙绑定记录时，喇叭下次开机自动扫描并重连已配对 RTK。
4. **E3 组件迁移**：PowerLogic / Charger 迁组件，喇叭接入电量与充电状态。
5. **E4 低功耗**：功能全部完成后按官方文档调优。

## 本地提示音（SPK2，已实施）

ExternalSpeak 在 switches / pairing / connection / power 等本机事件时播放一次性短乐音，**不影响报警业务**：不改报警器协议（`alarm_protocol.md`），不改 0x41 `local_state` 语义，P2 侧代码不改。

### 优先级

从高到低：RTK 报警（0x40 `level > 0`）> 试响（0xB4 / 控制台 / DBG1 `TEST_TONE`）> 断链本地报警 > 提示音。

- 高优先级音型出现时，调度器（`ExternalSpeak/main/Prompt.c`）与音频任务（`Audio.c`）双保险立即中止当前提示并清空队列，结束后不补播。
- 高优先级音型活跃期间新提示音入队即丢弃，`SHUTDOWN` 除外（关机流程先停止报警音型再播放关机提示）。
- 音频任务仍按 128 帧（约 2.9 ms）分块检查命令，沿用 `BOOST_MS` / `IDLE_MS` 功放电源时序。

### 事件表与最终参数（全部非停顿段 500–1500 Hz，总时长 ≤ 1000 ms）

| id | 触发点 | 段序列 `{Hz, ms}` | 总时长 | 限频 / 状态 |
|---|---|---|---|---|
| `BOOT` | 正常模式 `audio_start` + `link_init` 之后 | `523/120, 0/20, 659/120, 0/20, 784/120` | 400 ms | 一次 |
| `SHUTDOWN` | `switch_off()`、U3 关断确认（非仅充电模式） | `784/120, 0/20, 659/120, 0/20, 523/160` | 440 ms | 一次，最多等 800 ms |
| `NO_TARGET` | 正常模式且无目标 | `660/150` | 150 ms | 状态型：每 30 s，上限 5 min |
| `PAIRING` | 设置新目标后至首次 `accepted` 或失败/超时 | `880/80` | 80 ms | 状态型：每 3 s，上限 60 s |
| `PAIR_OK` | 该目标首次 HELLO `accepted=1` | `660/100, 0/20, 990/140` | 260 ms | 一次 |
| `PAIR_FAIL` | `accepted=0`、`EVENT_AUTH_CMPL` 失败、认证超时 | `520/120, 0/80, 520/120` | 320 ms | 10 s |
| `CONNECTED` | 已配对目标再次 `accepted=1` | `990/80, 0/60, 990/80` | 220 ms | 5 s |
| `DISCONNECTED` | 已接受会话意外断开（排除 0xB5 事件 1/2、解绑、关机） | `880/100, 0/20, 660/140` | 260 ms | 10 s |
| `UNPAIRED` | 0xB5 事件 3、控制台 `unpair`、DBG1 `BT_UNPAIR` | `990/150, 0/20, 740/150, 0/20, 520/220` | 560 ms | 一次 |
| `RTK_PAIR_WIN` | 0xB5 事件 4（仅本地映射） | `1320/60` | 60 ms | 10 s |
| `LOW_BATT` | 非充电且电量 ≤ 15%（充电或 ≥ 20% 解除） | `500/90, 0/70, 500/90, 0/70, 500/90` | 410 ms | 状态型：每 5 min，上限 30 min |
| `CHARGE_IN` | `charging` 上升沿 | `784/100` | 100 ms | 30 s |
| `CHARGE_FULL` | USB 在位且 `charging` 下降沿 | `784/90, 0/60, 784/90` | 240 ms | 30 s |

- 0xB5 事件 1/2（P2 关机/重启）不播提示，也不播 `DISCONNECTED`。
- 仅充电模式（`MODE_CHARGE`）不播开机和关机提示。
- 为满足 500–1500 Hz 频率约束（与报警音 1.6–2.5 kHz 明显区分），任务卡建议的 400 Hz（`PAIR_FAIL`）与 440 Hz（`UNPAIRED`/`LOW_BATT`）分别微调至 520 Hz 与 500 Hz。

### 关机时序

1. `link_stop()` 停止链路并清除报警状态；
2. 置 `s_tone = ALARM_TONE_SILENT`；
3. 若为正常模式且音频就绪、生效提示音音量 > 0，投递 `PROMPT_SHUTDOWN` 并轮询 `audio_prompt_done_seq()`，最多等待 800 ms（超时或播完立即继续）；
4. 调用 `audio_shutdown()` 关断功放与升压，再执行 `power_press_off()`（软件关机）或 `esp_restart()`（U3 关断）。

### NVS 与 DBG1 配置键（不进 0xB3）

均保存在 ExternalSpeak 本机 NVS `extspk` 命名空间：

- `paired`（u8，默认 0）：当前 `target` 是否已收到过 HELLO `accepted=1`，用于区分 `PAIR_OK` 与 `CONNECTED`；换目标或解绑时清除。
- `prompt_en`（u8，0/1，默认 1）：提示音全局开关；关闭时仅放行 `SHUTDOWN`。
- `prompt_vol`（u8，0–100，默认 40）：提示音音量上限；生效音量取 `min(prompt_vol, volume)`，0 等同关闭。

DBG1 复用 `CONFIG_LIST` / `CONFIG_GET` / `CONFIG_SET` / `CONFIG_RESET`（`total = 3`，类型统一 ValueI32）：

| key | 名称 | 范围 | 默认值 | 说明 |
|---|---|---|---|---|
| 1 | `audio.volume` | 0–100 | 60 | 主音量（已有） |
| 2 | `prompt.enable` | 0–1 | 1 | 提示音开关（新增，对应 `prompt_en`） |
| 3 | `prompt.volume` | 0–100 | 40 | 提示音音量上限（新增，对应 `prompt_vol`） |

`CONFIG_RESET` 同时将三个键恢复默认并写入 NVS。控制台新增 `prompt [on|off|vol <0-100>|play <id>]`。

## 产品信息与产测（SPK3，已实施）

ExternalSpeak 使用独立的 `fctry` NVS 分区保存一次性写入的产品信息（SN、PN、硬件版本），与用户配置（`nvs` 分区 `extspk` 命名空间）隔离。

### 8 MB 分区表（`ExternalSpeak/partitions.csv`）

外置喇叭全部为 8 MB flash，允许整片擦除重新规划并预留 OTA 双槽（本卡仅使用 `ota_0`，不启用 OTA 写入与回滚，不改 coredump Kconfig）：

| 名称 | 类型 | 子类型 | 偏移 | 大小 | 说明 |
|---|---|---|---|---|---|
| `nvs` | data | nvs | `0x9000` | `0x4000` | 用户配置（`extspk`） |
| `otadata` | data | ota | `0xD000` | `0x2000` | 全 `0xFF` 时从 `ota_0` 启动 |
| `phy_init` | data | phy | `0xF000` | `0x1000` | PHY 初始化 |
| `ota_0` | app | ota_0 | `0x10000` | `0x300000` | 应用镜像固定写入地址 |
| `ota_1` | app | ota_1 | `0x310000` | `0x300000` | OTA 预留 |
| `fctry` | data | nvs | `0x610000` | `0x6000` | 产品信息（命名空间 `ident`：`sn`/`pn`/`hw`/`prov`） |
| `coredump` | data | coredump | `0x616000` | `0x10000` | 预留 |

旧布局板子只刷 app、没有 `fctry` 分区时，固件正常运行并上报“不可配置”（flags bit1），HELLO `serial` 回退为蓝牙 MAC 十六进制，不崩溃也不反复重试。

### 字段与写一次语义

- `SN`：1–16 位 ASCII `[0-9A-Za-z]`；`PN`：1–16 位 ASCII `[0-9A-Za-z.-]`；`HW`：1–16 位 ASCII `[0-9A-Za-z.]`。
- 未配置时先写入 `sn`/`pn`/`hw` 并提交，最后写 `prov=1` 并提交，防止掉电出现“已置 prov 但字段不全”。
- 已配置时：三项完全一致返回成功（幂等）；任一不同返回 `DBG1_STATUS_DEVICE_ERROR`，原值不变。
- 仅在 `MODE_NORMAL` 下可写，仅充电模式返回 `DBG1_STATUS_DEVICE_ERROR`。固件不提供擦除命令（产线写错用 esptool 擦除 `fctry` 或整片）。

### DBG1 命令、能力位与遥测 TLV

- 命令号（产品段 `0x50–0x7f`）：`DBG1_CMD_PRODUCT_CONFIG_GET = 0x57`、`DBG1_CMD_PRODUCT_CONFIG_SET = 0x58`。
- 能力位：`DBG1_CAP_PRODUCT_CONFIG = 1 << 16`。
- 遥测 TLV：`DBG1_TAG_PRODUCT_IDENTITY = 0x76`（载荷格式同 `0x57` 应答）。
- 载荷格式 `0x83`：`[0]=0x83 [1]=flags (bit0 provisioned, bit1 unavailable) [2]=sn_len [3]=hw_len [4..5]=0 (reserved) [6..]=sn [..]=hw [..]=pn_len [..]=pn`；最大 55 B。
- DBG1 HELLO 产品标识保持 `"extspeaker"`。

## 发声期间电池采样冻结

ExternalSpeak 的 MAX98357A + HFP6291 升压功放在报警鸣响、试响或本地提示音播放期间瞬时大电流会拉低 VBAT，导致未滤波的电池 ADC 读数骤降、0x41 心跳与 DBG1 遥测电量跳变。

- 纯 C 模块 `ExternalSpeak/main/PowerFilter.h/.c`（配主机测试 `ExternalSpeak/test/host/PowerFilterTest.c`）在任意报警音、试响或活跃本地提示音播放期间及停响后 `3500 ms` 恢复冷却窗内（覆盖 `Audio.c` 的 `IDLE_MS = 3000 ms` 升压关断与电芯回弹），冻结 `battery_mv` 与 `battery_pct`，沿用最近一次空闲有效读数；同时继续刷新 `on_mv`、`usb_present` 与 `charging`，不影响关机检测与充放电提示。
- `control_task` 周期采样（200 ms）与 `DBG1_CMD_TELEMETRY_GET` 共用同一滤波入口，防止遥测查询覆盖污染冻结值；开机首次尚未读到有效电量时不冻结。
- 已知折中：若设备处于极长时间不间断报警鸣响，期间不会更新低电提示音与 0x41 低电标志，停响并度过 3.5 s 冷却窗后恢复更新。

## 后果

- RTK 侧新增冻结头与报警状态组装，不改现有冻结接口；v1 报警器仍可用。
- 喇叭固件与 RTK 共享组件，组件改动需同时编过两个工程。
- 按键静音在硬件改版前不可用。

## 修订记录

- 2026-12-21（电池优化）：新增“发声期间电池采样冻结”一节，抽出纯 C 模块 `PowerFilter` 在鸣响/试响/提示音播放及停响后 3.5 s 冷却窗内冻结电池电压与百分比（周期采样与 DBG1 `TELEMETRY_GET` 共用），消除功放大电流拉低 VBAT 导致的瞬时电量跳变。
- 2026-12-21（SPK3）：新增“产品信息与产测”一节，记录 8 MB OTA 预留分区表、`fctry` 分区、DBG1 `0x57`/`0x58`、能力位 `1<<16`、TLV `0x76` 及写一次/分区缺失语义。
- 2026-12-21（SPK2）：新增“本地提示音”一节，记录优先级、事件与音效参数、关机时序、`extspk` 新 NVS 键及 DBG1 配置键 2/3。
- 2026-12-21（SPK1）：新增 §4a：参数改为“P2 未显式设置就沿用喇叭”（握手后 QUERY 回读），RTK 保存 HELLO 身份并解析心跳 power_flags，手机 0x45 与网页 `status.spk` 只读显示。
