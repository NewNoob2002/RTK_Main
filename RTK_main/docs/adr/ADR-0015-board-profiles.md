# ADR-0015：P2 板级识别与硬件配置表（Board Profile）

状态：已批准（2026-11-18，用户）。由 B 系列任务卡实施（B1 起，见 §5）。

维护控制台的运行期权限门控沿用本 ADR 的板级能力判断，详见 ADR-0031。
关联：ADR-0011（启动步骤与内存）、ADR-0012（GNSS 驱动）、ADR-0014（启动早期配置）、AGENTS.md §1（板级引脚须经 ADR）。
硬件依据：`docs/hardware/P2/schematic/p2v1.41.pdf`；行为参考（只读）：P2 V2.7 Arduino 固件
`ESP32_PROJ/P2 手持式GNSS接收机项目/源码/P2 V2.7 基于V2.6增加电子围栏多区块/P2_V2.7/`（下称 V2.7）。

> 命名：B = Board。
>
> 范围补充（用户 2026-11-23）：RTK_main 后续要适配多个产品，不只 P2。本 ADR 的 GPIO35 识别与配置表即“启动前产品识别 → 运行对应产品适配”的机制，
> P2 v1.41 是首个登记项；新增产品沿用 §2.1 窗口规则登记，产品特有的外设与流程另立 ADR。

## 1 背景

- 量产目标是 P2 手持接收机；E1-5.4 板只作台架测试，不是产品（用户 2026-11-18）。P2 v1.41 之前的板已停产，不兼容。
- 现固件按 E1-5.4 引脚写死：启动第 1 步把 GPIO26 拉高做电源保持，GNSS 电源 GPIO25。P2 上 GPIO26 是 4G 模块使能，
  GPIO25 是开关机检测输入，GPIO13/15/2 是蜂鸣器/马达/充电状态——**现固件不能直接跑在 P2 上**。
- 目标：一份固件支持 P2 后续各硬件版本，启动时识别版本并按配置表驱动引脚与模块（参照 SparkFun RTK Everywhere 的
  `productPropertiesTable` + GPIO35 ID 分压）。

## 2 决定

### 2.1 识别：GPIO35 分压

> **已被取代（用户 2026-12-24，FC1）**：固件不再读取 GPIO35，本节与 §2.2 的识别步骤、§2.3 的 `idMinMv` / `idMaxMv` 仅作历史记录。
> 现行规则：`p2-4m` 使用编译期默认板型（P2 v1.41），因为电源保持早于读 NVS；
> 读到配置后再核对 PN。`esp32-4m` / `esp32-8m` 按 PN 主型号选板。无有效 PN 时的处理见 ADR-0032 §6。

- P2 每个硬件版本在 GPIO35（`DEVICE_SENSE`，ADC1_CH7，仅输入）上焊一对分压电阻：3V3 —R134— IO35 —R135— GND。
  v1.41：R134 = R135 = 100k → 标称 1650 mV（用户确认）。
- 读法：ADC1 oneshot，衰减 12 dB，12 bit，校准方案 line fitting；丢弃首次采样后取 8 次平均，换算 mV。
  eFuse 无 Vref 数据时仍用 line fitting + 标称 1100 mV（12 dB 档非线性，理想线性换算会偏出窗口），打一行 W。
- 匹配：配置表每项带闭区间 `[idMinMv, idMaxMv]`；落在某窗口内 → 该版本；否则 → 未知。
- 窗口规则（host 测试强制）：各窗口互不重叠，相邻窗口间隔 ≥ 100 mV，且都在 [150, 2450] mV（ESP32 12 dB 线性区）。
- v1.41 窗口：**[1500, 1800] mV**（1% 电阻、3V3 ±3%、ADC 校准误差合计约 ±100 mV，再留余量）。
- 新硬件版本须换分压比，优先选与已有窗口相距 ≥ 250 mV 的标称值（例：100k/47k ≈ 1060 mV，47k/100k ≈ 2245 mV，
  100k/22k ≈ 595 mV）；硬件负责人登记到本 ADR §3 再出板。

### 2.2 启动顺序

- 新增启动步骤 **`identify`**，位于 `kBootSteps` 第一位（`power` 之前），原因：`power` 及之后的步骤都要按板驱动引脚。
  `identify` 先调用 `installDirectLog()`（从 `stepPower` 前移），再读 GPIO35、匹配配置表、打 I `board <名称> id=<mV> mV`；
  成功后只设置 §2.5 的安全输出电平，其余输出脚不动。
- 识别失败（未知窗口或 ADC 失败）：打 E `board unknown id=<mV> mV`，步骤返回 kFail。2026-12-24 起不再进 console-only，按无外设板型继续启动，保留蓝牙与 Wi-Fi OTA（ADR-0011 §7.2）。
  不做电源保持、不驱动任何板级输出；电池供电时松开按键即断电，USB 供电时控制台可用于诊断。
  这是有意的：错误的引脚表比关机更危险。
- 结果存入 `AppContext`（`const board::Profile *`，constinit 表内指针，启动后只读），各模块通过访问函数读取。

### 2.3 配置表 `app::board::Profile`

`board::current()` 在 P2 早期供电时返回产品默认表；NVS 就绪后，启动任务按 [ADR-0032 §3](ADR-0032-product-provisioning.md#3-引脚产品默认值加受限覆盖) 发布按 `hw_rev` 与已校验覆盖合成的 `Profile`，供资源规划与组件初始化使用。从未写过覆盖时，单份 NVS 存储区读不出不影响启动，仍用默认表。

> 2026-12-24（ADR-0032，PP1）：每个产品的配置放在 `main/board/products/<产品>.hpp`，`BoardProfile.cpp` 只保留注册表与判定函数。
> `main/board/ResourceCheck.hpp` 在编译期检查注册表中每个产品的引脚与串口：引脚不存在、占用 Flash/PSRAM 引脚、只能输入的引脚作输出、重复占用、串口超限或重复、I2C 引脚不一致，均编译失败并给出编号。
> 新增引脚字段时须同步加入该检查；字段数变化会使其守卫编译失败。

代码放 `main/board/`（命名空间 `app::board`）：`BoardProfile.hpp/.cpp` 为纯值类型与 `constexpr` 表、窗口匹配函数，无 IDF 头，
在 `tools/main_host_check` 测试；ADC 读取与电源保持放同目录的 IDF 文件。字段（B1 起，按需增加）：

| 字段 | 含义 |
| --- | --- |
| `id`（`enum class BoardId`） | `kP2V141`、`kTestBoard`、`kS20`（E1 DevKit 已于 2026-12-25 移除） |
| `name` | 启动横幅与 `status` 显示，如 `"P2 v1.41"` |
| `gnss` | UART 号、RX/TX GPIO、电源 GPIO（-1 = 无）、电源有效电平 |
| `powerHold` | 方式 `kNone` / `kLatchGpio`（E1：GPIO 高电平保持） / `kKeyEmulate`（P2，见 §2.4）及参数 |
| `safeOutputs` | 识别后立即置为安全（关闭）电平的输出脚与电平列表（≤ 8 项） |
| `hardwareVersion` | 手机 0x01 `@24` 硬件版本字符串（B3：P2 `"V1.41"`，E1 `"V1.1.0"`） |
| `batteryAdcGpio` | 电池电压 ADC1 脚，-1 = 无（B3：P2 GPIO34） |
| `powerKey` | 按键、USB 检测、STAT 脚及有效电平（B2/B3） |
| `charger` | I2C 端口/引脚/地址与 REG02[5:0]、REG03 目标值，`i2cPort=-1` = 无充电芯片（B2/B3） |
| `can` | TWAI TX/RX GPIO（-1 = 无 CAN 收发器；S20 为 TX=GPIO22、RX=GPIO21，编译期资源检查要求成对填写；`board::resource::checkPin()` 提供按产品族封装/PSRAM 约束的单脚校验，供 `n2k selftest` 等运行期诊断复用并允许无收发器单脚回环） |
| `features` | 位掩码：`kCellular`、`kOled`、`kImu`、`kCharger`、`kBeeper`、`kMotor`、`kLeds`、`kRadio`、`kSd`、`kCan`、`kDualAntenna` |

- 引脚类 Kconfig（`RTK_GNSS_RX_GPIO`、`RTK_GNSS_TX_GPIO`、`RTK_GNSS_POWER_GPIO`、`RTK_GNSS_POWER_ACTIVE_HIGH`）删除，
  由配置表给出；`RTK_GNSS_UART_NUM` 保留（编译期 `static_assert` 与控制台 UART 冲突检查依赖它），配置表中的 UART 号
  须与之相等（host 测试 + 运行期断言）。
- 不再提供选择板型的 Kconfig。原 `RTK_BOARD`（`AUTO` / `FORCE_*`）与 E1 DevKit 配置已移除，因为已没有 E1 板（用户 2026-12-25）；本文其余 E1 内容仅作历史记录。

### 2.4 P2 电源保持（`kKeyEmulate`）

P2 无保持脚。GPIO4（`TELL_MCU_KEY`）经 Q16 模拟按键按下，电源锁存芯片据此保持；GPIO25（`ON_OFF_ADC`，ADC2_CH8）
读回电源通路状态（V2.7 `P2_V2.7.ino` setup：`TELL_MCU_KEY=HIGH; while(analogRead(ON_OFF_ADC) < 2000); TELL_MCU_KEY=LOW`）。

- 开机：GPIO4 输出高 → 每 10 ms 读一次 GPIO25（ADC2，12 dB，校准换算 mV）→ 连续 3 次 ≥ `senseOnMv` 视为保持成功 →
  GPIO4 拉低。超时 `holdTimeoutMs` 未成功：GPIO4 拉低，打 E，`power` 步返回 kFail（记录后继续启动，ADR-0011 §7.2）。V2.7 无超时，此处必须有。
- 参数（v1.41）：`senseOnMv = 1600`（V2.7 阈值 2000/4095 @ Arduino 默认 11 dB 约 1.6–1.7 V，**待 HIL 校准**），
  `holdTimeoutMs = 5000`，GPIO25 读取期间保持输入、不上下拉。
- ADC2 与 Wi-Fi 冲突；本固件不开 Wi-Fi，且读取只在启动早期，蓝牙启动前完成。
- 关机（B2 实施，此处只定协议）：无 USB 供电时 GPIO4 高 2 s，然后高/低各 3.1 s 交替直至掉电（V2.7 `screen_power_off()`）；
  有 USB 供电时不能断电，改为关 4G（GPIO26 低）、复位 GNSS、进入充电显示。
- B3 / PW1 实施：有 USB 时关机请求改为重启进入 `charge_standby`（OLED 卡前无充电显示）。低电关机（无 USB、低电状态自首次 <10% 起满 `kLowBatteryHoldMs = 120000 ms`）复用 B2 关机仲裁，计时中插入 USB 取消；硬件保护电压即时关机预留位在 CM680/F9P 实测确认前保持关闭。
- 低温/4G 突发压降防护：`PowerModule` 20 点电池 ADC 排序后剔除最低 50% 谷值与最高 20% 噪声尖峰，取 `[10..15]` 上半稳健均值；`BatteryEstimator` 对电池放电的换算电量做时间常数 60 s 的一阶平滑后再与显示值比较（避免显示跟随 4G 瞬间压降的谷值），正常放电限速 90 s/1%、低电确认后才绕过限速直接跟随，仅电池放电路径在回温/卸载后原始值持续高出显示值 ≥10% 满 3 min 时允许每 3 min 缓升 1%（USB 在位暂停充电态禁回弹，未知样本/插拔/满电复位回弹计时）。
- 充电状态来源（BAT1）：P2 有两种充电芯片，启动时按 I2C 0x1A 是否应答区分。
  - **SGM41513**（I2C）：读 REG08，充电中冻结显示值，终止后显示 100%；拔电 60 s 后只向上对齐，低于显示值时按 90 s/1% 缓降。
  - **RN9523**（无 I2C）：读 GPIO2 上的 `CHG#`（低=充电，高=截止或未充电，NTC 异常闪烁；规格书 Rev1.0）。该脚为开漏且板上无上拉，固件必须开内部上拉。稳定为低 2 s 才算充电；本次插电期间确认过充电，随后连续为高 10 s 且电压 ≥4.2 V 才显示 100%。4.2 V 只用来排除中途停充，不代表电池规格。`CHG#` 从未变低时不显示充电、不判满，电量冻结。
  - 没有充电状态信号的板型只冻结，不判满。原“电压 ≥4.18 V 持续 15/25/40 min 判满”已删除：RN9523 充电截止电压为 4.35 V±20 mV，插电后端电压很快超过 4.18 V，现场出现 12%~50% 的电池插电约 40 min 误报 100%。
  - RN9523 与无状态信号的板型：拔电 90 s 后按第 60～90 s 的平均电压双向一次对齐（单次 ADC 均值只覆盖约 0.2 s，负载下波动可达 50 mV）；对齐前不写 RTC 延续记录，此时复位直接用实测值起步。带 USB 冷启动没有插电前基线，按扣除 180 mV 的估算值冻结，可能与实际不符，拔电后对齐。
- 低电判断（BAT1，`board::LowBatteryMonitor`）：实测电量 <10% 持续 30 s 进入，≥12% 持续 30 s 解除，插电或样本失效立即清除。报警、喇叭低电位（`PowerSnapshot::batteryLow`）与关机使用同一结论，电量显示用同一规则直接跟随，解除时一次回到实测值。4G 上电门控仍按实测电量单独判断（ADR-0021）。
- PW1 收尾参与者与超时：关机保存与静默期收尾由静态参与者登记表（`ShutdownParticipant`，覆盖存储/GNSS 栅栏与落盘、BT/Web 待存设置、射频暂停、安全 GPIO、日志排空及 OLED 终帧）统一轮询，超时日志按参与者名列出未完成项，并由表项派生 OLED 进度；`kShutdownSaveTimeoutMs` 放宽至 `3000 ms`（兼容 spiffs/NVS 大 blob 多页写入），进入 `kCutPower` 后的 `30 s` 强制回退不变。新增关机来源 `ShutdownReason::kWeb`（仅预留枚举与 trace/OLED 文案，暂不新增协议命令）。低电 HIL 测试支持通过 dev 控制台 `power simbat` 或 Kconfig `RTK_LOW_BATTERY_HOLD_MS`（默认 120000 ms）缩短验证，不改变产品默认值。
- OL3 / PW1 在 OLED 在线时等待各中间阶段完整刷出后停留 250 ms。电池路径先刷 `POWER OFF`，确认后再停留 300 ms，才启动 GPIO4 断电脉冲。若进入断电阶段后 100 ms 未确认终帧，记录超时并按原协议断电。USB 路径在 U3 关断后刷 `RESTARTING`，确认后停留至少 300 ms 再重启；电池与 USB 终帧就绪标志和停留截止各自独立，避免电池终帧停留期插入 USB 时跳过 `RESTARTING` 画面。U3 未断开的 30 s 回退计时仍从进入断电阶段开始。终帧截止与显示细节见 ADR-0020 §5.3。
- OL4 防误触与按住进度：物理短按上限与长按浮层起显时刻统一为 `600 ms`（`kKeyShortMaxMs = 600`），600–2500 ms 期间松开不触发短按亦不关机；`PowerModule` 通过 `UiEventBus` 无锁原子向 OLED 暴露按住状态、按下起点与长按阈值（以及待机 `StandbyWakeSm` 确认态）。OLED 在线时，正常模式长按 2.5 s 仅向 UI 投递长按到达事件，由 `POWER OFF?` 确认页双击后经 `OledAction::kShutdownKey` 调用 `power::requestShutdown(kKey)`；为防止 OLED 任务卡死或未消费长按导致无法关机，正常模式持续按住达到 `kForcePowerOffHoldMs = 8000 ms` 时 `PowerModule` 不经 UI 直接调用 `power::requestShutdown(kKey)` 强制兜底。无 OLED（`Feature::kOled` 关闭）或运行期 OLED 连续 4 次 I2C 刷屏失败进入离线态清除 `kOledActive` 后，长按 2.5 s 直接发起关机（面板恢复写出后重新置位）。低电、console、手机及预留 Web 来源仍不经确认页直接关机。

### 2.5 P2 安全输出电平（识别成功后立即设置）

| GPIO | 网络 | 安全电平 | 依据 |
| --- | --- | --- | --- |
| 13 | BEEP_POWER | 高（蜂鸣器关，低有效） | V2.7 `BEEP_PWREN_OFF HIGH` |
| 15 | MOTOR_PWREN | 低（马达关） | V2.7 `gpio_init` |
| 23 | LED_POWER_ON | 低（LED 关） | V2.7 `gpio_init` |
| 26 | 4G_PWREN | 低（4G 关；B 系列 4G 模块实现前不开） | V2.7 关机路径 `GSM_PWREN LOW` |
| 4 | TELL_MCU_KEY | 低（由 §2.4 接管） | V2.7 `gpio_init` |

- 不动：GPIO12（OLED_POWER_ON，MTDI 启动绑定脚，B 系列 OLED 卡再定）、GPIO2（PWR_CHG，输入）、GPIO0/5/14/19（未用或绑定）。
- GPIO15、GPIO2、GPIO12 是启动绑定脚：只在固件运行后驱动，不加外部状态假设。

### 2.6 不变

- 蓝牙名按板卡产品名 `<product>-<SN>`（N1，2026-11-19）；NVS 命名空间 `"rtk"`、产品 Kconfig 前缀 `RTK_*` 不变（AGENTS.md §2）。是否按板改蓝牙名另行决定。
- 模块清单 `module_list.inc` 仍编译期决定。按 `features` 在运行期跳过模块的机制，等第一个 P2 专有模块（4G/OLED/充电）
  落地时由对应任务卡引入（YAGNI）。

## 3 P2 v1.41 引脚表（原理图 sheet 7 U11，按 WROOM-32 焊盘号换算 GPIO）

| GPIO | 网络 | 方向 | 用途 / 使用卡 |
| --- | --- | --- | --- |
| 35 | DEVICE_SENSE | ADC1 输入 | 板级识别（B1） |
| 16 / 17 | GNSS_UART_TX1 / RX1 | UART2 RX / TX | UM980 COM1（B1，同 E1） |
| 4 | TELL_MCU_KEY | 输出 | 电源保持 / 关机（B1 / B2） |
| 25 | ON_OFF_ADC | ADC2 输入 | 电源通路检测（B1） |
| 18 | PWR_KEY_DETEC | 输入 | 按键（V2.7 `key_pin`，INPUT_PULLUP），B2 |
| 34 | BAT_V_ADC | ADC1 输入 | 电池电压，R217/R218 100k/100k ×2 分压，IDF 线性拟合校准（替代旧固件系数 1.12），B3；HIL：无 USB 时误差 +30 mV |
| 27 | VBUS_DET_ESP32 | 输入 | USB 供电检测，高有效，无内部上下拉（R164/R165 100k/100k），B3 首选来源；HIL 插拔通过 |
| 39 | USB_Detec | 输入 | SGM41513 nPG（v1.41 实板测得插拔均为 0 V 且固件读高，不可用，B2 禁用并改走 I2C 0x1A） |
| 2 | PWR_CHG | 输入 | 充电状态（低有效开漏）：SGM41513 板接 STAT（R237 10k 上拉），RN9523 板经 10k 接 `CHG#`、无外部上拉，固件开内部上拉，B2/BAT1；B3 起 USB 检测顺序 GPIO27 → I2C REG08 → STAT |
| 21 / 22 | I2C SDA / SCL | I2C | SGM41513 充电芯片 0x1A（B3：启动探测，无应答打一行 W 后停用 I2C 路径；REG02 读改写保留 [7:6]、[5:0]=0x34 即 1980 mA，REG03=0xAA）、SH1106 OLED 0x3C（后续）。扫描只见 0x3C 的板为 RN9523 版本（无 I2C），见 §2.4 |
| 32 / 33 | ESP32_UART_RX2 / TX2 | UART | EC600U/Air600 4G 模块，后续 |
| 26 | 4G_PWREN | 输出 | 4G 使能（B1 置低） |
| 13 / 15 / 23 | BEEP / MOTOR / LED_POWER_ON | 输出 | B1 置安全电平；驱动后续 |
| 12 | OLED_POWER_ON | 输出（绑定脚） | OLED，后续 |
| 1 / 3 | TXD0 / RXD0 | UART0 | 控制台 + CH340 |

ID 窗口登记：

| 版本 | R134 / R135 | 标称 | 窗口 |
| --- | --- | --- | --- |
| P2 v1.41 | 100k / 100k | 1650 mV | [1500, 1800] mV |

## 4 风险与未知

- `senseOnMv` 与 ID 实测值需 HIL 校准（B1 验收项）。
- 4G 模块在 GPIO26 低时的漏电与状态未测；B 系列 4G 卡处理。
- `UNKNOWN`：锁存芯片（sheet 5 U3）型号与最短按压时间；以 V2.7 行为为准，超时 5 s 覆盖。

## 5 实施

| 卡 | 内容 | 状态 |
| --- | --- | --- |
| B1 | 配置表 + `identify` 步骤 + P2 电源保持 + 安全电平 + GNSS 引脚改读配置表 | 已合入 main（`a2deda2`） |
| B2 | P2 按键与关机（§2.4 关机协议），任务卡已清理，见 git 历史；报告 `docs/reports/B2-power-key.md` | 已实现，分支 `feat/b2-power-key`（`612ff8a`）；2026-11-23 主路径 HIL PASS，已合入 main（`00f73c2`） |
| B3 | 充电芯片探测、GPIO27 USB 检测、电池 ADC、低电关机 | 已合入 main（`d2d4f44`），报告 `docs/reports/B3-charger-usb-battery.md` |
| OL1–OL6 | P2 OLED 显示与表盘 UI（ADR-0020） | 已合入 main（`2eb65ba`、`c2e9293`），2026-11-25 HIL 通过 |
| 低温放电优化 | `BatteryEstimator` 放电限速 15 s→90 s/1%、低电直降去抖 10 s→30 s、电池放电路径回温/卸载 ≥10% 持续 3 min 慢回弹 1%（USB 暂停禁回弹），`PowerModule` 20 点 ADC 改取 `[10..15]` 上半稳健均值抑制 4G 脉冲压降 | 已合入 main（PR #27，`e94b3664`） |
| BAT1 | RN9523 充电状态、取消按电压与时长判满、拔电双向对齐、低电判断统一、放电平滑（§2.4） | 已合入 main（PR #29，`db818fd1`），RN9523 充满显示待补测，报告 `docs/reports/BAT1-battery-soc-low-battery.md` |
| PF1 | 按产品族拆分注册表（`p2-4m` 保留 GPIO35；`esp32-4m`/`esp32-8m` 不读 GPIO35，改按 PN 主型号选取）；新增 DEV 档测试板 `00`（`TestBoard.hpp`），未编入组件上报 `kNotBuilt`/`kUnsupported` | 已合入 main（PR #41，`64678f2b`；ADR-0032） |
| 后续 | IMU；4G（ADR-0021）与蜂鸣器/马达/LED（IND1）已另行合入，组件按产品与 PN 启停见 ADR-0032 | IMU 未开始 |
