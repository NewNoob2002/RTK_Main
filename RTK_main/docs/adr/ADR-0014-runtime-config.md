# ADR-0014：运行期配置、出厂数据分区与恢复出厂

状态：已批准（2026-11-18）。决定来自用户（2026-11-17）；标 **〔提议〕** 的细节由 Claude 补充，用户 2026-11-18 全部同意。由 C 系列任务卡实施（C1–C5，见 §4；截至 2026-11-23 C1–C5a 完成，C5b 暂停，C5c 待定）
关联：ADR-0010 §2.4（流动站配置，本 ADR 修订）与 §2.10（NVS 目录）、ADR-0011（启动与内存）、ADR-0007（蓝牙会话）、
`docs/protocol/alarm_protocol.md`（报警器协议 v2，已随 ADR-0027 / PR #4 实施）

> 命名：仓库里 `R0`–`R8a` 已用于 2026-11 前的重构卡，本系列用 **C**（Config）编号，避免与历史卡和报告重名。

## 1 背景

现在的持久化只有 SN、报警器白名单、`gnss.config`（rate/gsv/out）、`gnss.cache`（探测提示）和 `debug`，都在 `nvs` 分区的
`rtk`/`gnss`/`debug` 命名空间里：

- 生产数据（SN）和用户数据在同一分区。`components/nvs_store/NvsStore.c:21` `nvs_store_init()` 遇到 `NO_FREE_PAGES` /
  `NEW_VERSION_FOUND` 会**整片擦除** `nvs`，SN 跟着丢。
- 接收机每次启动重新写 RAM 配置（ADR-0010 §2.4），用户改过的波特率、工作模式、基站参数无处保存。
- 没有面向客户的恢复出厂；`factory wl-clear` 只清白名单且要解锁。
- 启动日志对存储几乎不出声，加载失败被吞掉（`StorageModule::loadKeyTables`）。
- 蓝牙对任何配对请求自动接受（IO cap NONE、自动确认），无授权窗口。

目标：做到 SparkFun RTK 那种“改了就记住、重启还在”，同时不丢出厂数据。

## 2 决定

### 2.1 分区表（4 MB flash，2026-11-23 修订）

> 此处涉及分区布局、数据归属与擦除策略的决定由 ADR-0022 取代。

| 名称 | 类型 | 偏移 | 大小 | 说明 |
| --- | --- | --- | --- | --- |
| nvs | data/nvs | 0xA000 | 0x9000 | 用户数据，`freset` 清除 |
| phy_init | data/phy | 0x13000 | 0x1000 | 保留 |
| otadata | data/ota | 0x14000 | 0x2000 | 保留（本阶段无 OTA，ADR-0002 §9） |
| ota_0 / ota_1 | app | 0x20000 / 0x200000 | 0x1E0000 | 1.875 MB；2026-11-18 曾放大到 3 MB（按 8 MB），2026-11-23 改回，见下 |
| **nvs_fac** | data/nvs | 0x3E0000 | 0x6000 | **新增**：出厂数据，`freset` 不碰 |
| **fence** | data/undefined | 0x3E6000 | 0x8000 | **新增（2026-11-23，预留）**：电子围栏存储（REQ-004），2×16 KB 双槽轮换写，格式另立 ADR；`freset` 行为随该 ADR 定 |
| **coredump** | data/coredump | 0x3F0000 | 0x10000 | **新增**：崩溃转储到 flash，`freset` 不碰 |

- 删除未使用的 `spiffs`（原 0x360000 起 0x19000）。0x3EE000–0x3EFFFF（8 KB）留空。`fence` 在 OTA 发布前预留，因为分区表只能串口烧录更新、OTA 改不了。
- 2026-11-23 修订（用户选定）：带 F9P 的 P2 实测 4 MB flash，8 MB 头导致 `spi_flash` 探测失败、启动循环。所有产品改用同一张 4 MB 表（8 MB 板子用 4 MB 头同样启动），app 槽 1.875 MB（与旧 P2 一致），镜像约 1.52 MB。nvs/phy/otadata 位置不变；nvs_fac/coredump 移位，8 MB 老板子上原 0x620000/0x630000 的内容不再读取。（2026-12-24 更新：4 MB 表只用于 `p2-4m` 与 `esp32-4m`，`esp32-8m` 使用 `partitions_8mb.csv`，见 ADR-0032。）
- nvs/phy_init/otadata 不动：老板子的用户数据（白名单、蓝牙绑定）升级后仍在。
- 启用 `CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH`；启动时若有转储，打一行 W `Core dump found`；读取命令〔提议〕`sys coredump`。

### 2.2 数据归属

> 此处涉及分区布局、数据归属与擦除策略的决定由 ADR-0022 取代。

| 归属 | 分区/命名空间 | 内容 | 谁能写 |
| --- | --- | --- | --- |
| 出厂数据 | `nvs_fac` / `fac` | SN、板卡信息、校准、注册码（**只预留槽位**，格式待定） | `factory ...`（需解锁） |
| 用户配置 | `nvs` / `gnss`、`link`、`dbg`、`boot` … | 接收机设置、蓝牙策略、诊断开关 | 用户命令、手机 App |
| 用户数据 | `nvs` / `rtk` | 报警器白名单、蓝牙绑定（IDF `bt_config`） | 运行期 |
| 缓存 | `nvs` / `gnss` 的 cache 键 | 上次探测的家族/型号/波特率 | 固件自动 |

- `nvs_store_init` 只允许在 `nvs`（用户分区）上做擦除重试，**绝不擦 `nvs_fac`**；`nvs_fac` 初始化失败 → 启动继续，
  SN 回退到 MAC 派生名并打 E。
- SN 迁移（C1）：启动时 `fac/sn` 不存在而 `rtk/sn` 存在 → 复制到 `fac/sn`，校验读回一致后删除 `rtk/sn`；任一步失败保留旧值并下次重试。
- 任务栈大小**不可配置**（编译期常量）。任务优先级与核心也**不可配置**（用户 2026-11-18）。
- `config set` 只放在 factory 命令集里（解锁后可用），普通用户用各模块自己的命令（如 `gnss out`）。

### 2.3 启动顺序：两段加载

引脚覆盖按 [ADR-0032 §3](ADR-0032-product-provisioning.md#3-引脚产品默认值加受限覆盖) 在 NVS 就绪且判定 PN 后结算。待确认覆盖的失败先于普通 BootGuard 档位，三次失败停用后进入首次配置且不切槽。

1. banner 之后、分配之前新增 `stepEarlyConfig`：初始化两个 NVS 分区，读 `boot.*`、`gnss.port.*`、`dbg.*` 到 `BootConfig`，逐项校验，
   越界值用缺省并打 W。
2. 启动失败计数 `boot.fails`：进 `stepEarlyConfig` 时 +1，`boot done` 时清 0；连续 ≥3 次〔提议：阈值 3〕 → 本次忽略用户配置用缺省启动，
   打 W `Boot failed N times, using default settings`（不擦 NVS，用户可 `freset`）。
   - **PR #4 修订（`833ee61`）**：已升级为 `BootGuard` RTC+NVS 双计数分级恢复（区分安全默认与 Wi-Fi 恢复档，避免连续异常重启锁死设备）。
3. 其余键表仍在 `stepStorage` 加载。
4. 存储启动日志（SparkFun 风格，每类一句 I）：NVS 用量（`nvs_get_stats`）、SN、白名单条数、每组 `N saved, M default`、
   gnss.cache 名称。逐键明细只在 `RTK_BOOT_VERBOSE` 或该组有加载失败时打印；每个失败键单独一行 W。
   `config` 命令和启动明细共用同一个键值格式化函数。

### 2.4 接收机配置持久化（修订 ADR-0010 §2.4）

- **NVS 是唯一事实来源**；启动仍按 NVS 内容把配置写进接收机 RAM（保持“上电即确定”）。
- **SAVECONFIG**（2026-11-18 用户修订）：按“ESP32 每次启动能否自己重新下发”区分：
  - 报文输出、定位频率：每次启动由 ESP32 按 NVS 写接收机 RAM → 修改**只写 NVS，不自动保存**到接收机。
  - 连板口（COM2）波特率：ESP32 必须先连上接收机才能下发，接收机必须自己记住 → `gnss baud` 验证成功后**自动保存**一次。
  - 工作模式切换（移动站↔基站/smartBase，大量报文）：成功后**自动保存**一次，接收机上电即处于正确模式。
  - 其他 COM 口（经 `gnss send` 透传）：ESP32 不记录也不重放 → 只能手动 `gnss save`。
  启动流程本身**不**发 SAVECONFIG。兜底：开机探测成功后若实际波特率与 NVS `gnss/baud` 不同（保存失败、外部改动、换模块），
  自动切到 NVS 值并保存一次；失败只打 W、本次开机不再重试。
- 持久化的接收机设置：主机口波特率、接收机端口号、各报文速率、工作模式（rover / base / smartbase）、基站参数（§2.6）。
- `gnss freset`：向接收机发出厂复位（Unicore `FRESET`；u-blox CFG-CFG clear），**同时**把 NVS 的 gnss 用户键恢复缺省，再重新探测。

### 2.5 统一输出命令 `gnss out`（单位 Hz）

```
gnss out                       # 显示当前表
gnss out gga 1                 # 1 Hz；0 或 off 关闭
gnss out gsv 0.2               # <1 Hz 只接受 1/n：0.5/0.2/0.1 …
gnss out rtcm 1005 0.1         # 基站 RTCM 报文（§2.6）
gnss out rtcm msm 7            # MSM4 或 MSM7 整组
gnss out default               # 恢复缺省
```

- `gnss rate` 保留为 `gnss out` 定位类报文的快捷方式，帮助文本指向 `gnss out`。
- NVS 与蓝牙协议里的 int8 编码不变（正数 = Hz，负数 = 周期秒数；`GnssService::intervalToPeriodMs`），只改控制台解析和显示。
- **N6 存储修订**：`gnss.config` 的 `rate`/`gsv`/`out`/`gga_gate`/`gga_min_sats` 合并写入单条 `gnss/cfg_v1`（111 B，单次 `writeBlob` 提交），`gnss/baud` 因与启动早期读取和探测/切速路径耦合而保留独立单键；不再兼容旧散键，**升级前需擦除配置分区（工厂配置除外）**。

### 2.6 工作模式与基站

- 模式：`rover`（缺省）/ `base` / `smartbase`，〔提议〕`gnss mode <...>` 设置并持久化（`gnss.base` 组；N6 起与其余基站参数一并写入单条 `gnss/base_v1` 44 B 记录，单次 `writeBlob` 提交，不再兼容旧 10 键，控制台 `config gnss` 仍按字段与枚举名显示；**升级前需擦除配置分区（工厂配置除外）**）。
- 基站 RTCM 报文集合用户可选：1005/1006/1033、MSM4 或 MSM7（1074/1084/1094/1124 … 或 1077/1087/1097/1127 …）、1230、星历；
  存 `gnss.base`。输出去向（sink 枚举）第一阶段只有蓝牙 SPP。
- 基站坐标：手工输入或测量（survey-in）。
- 工作模式状态机（2026-11-18 用户批准，C5a）：GNSS 模块内独立的小状态机（与 Controller 链路状态机分开），
  唯一入口 `requestMode()`（控制台、蓝牙 App、smartBase 都只提交请求，由 kIo 任务在 poll 中切换）；定位质量不进状态机。
  状态：`kRover` → `kBaseConfig` →（测量）`kSurveyWait`（等水平精度）→ `kSurvey`（接收机自测平均）→ `kBaseTx`；固定坐标直接 `kBaseConfig` → `kBaseTx`；
  失败/超时 → 回退 `kRover` 并打 W（NVS 中的模式不改，下次开机再试）。接收机命令由驱动提供（同 C2 saveStep），经 Controller `kMaintenance` 下发。
- survey-in 缺省（用户 2026-11-18，存 NVS、可配置）：平均 **20 s**、起测水平精度 **≤1.5 m**、总超时 **120 s** 后回退移动站。
- 基站 RTCM 缺省集合（参照 SparkFun RTK Everywhere UM980/ZED 缺省）：1005 1 Hz、MSM4（1074/1084/1094/1124）1 Hz、1033 0.1 Hz（Unicore）/ 1230 0.1 Hz（u-blox）。
  命令：`gnss mode rover|base|smartbase`、`gnss base survey <s> <m> [timeout_s]`、`gnss base fixed <lat> <lon> <h>`、`gnss out rtcm ...`。
- **smartBase**：最多 4 个已记录站点；开机定位后若与某站点距离 ≤1 m，自动以该坐标启动基站；都不匹配 → 运行配置的缺省模式。
  控制台或手机 App 可随时切换。

### 2.7 恢复出厂与诊断开关

> 此处涉及分区布局、数据归属与擦除策略的决定由 ADR-0022 取代。

- `freset`（客户可用，需二次确认，〔提议〕`freset yes`）：清 `nvs` 中的用户配置、报警器白名单、蓝牙绑定、gnss 缓存；保留 `nvs_fac`、
  `phy_init`、`coredump`；完成后重启。
- `factory erase`：需 `factory unlock`，额外清 `nvs_fac`（产线返修用）。
- 诊断开关（`dbg.*`）在早期加载，决定启动期 trace 类别与 `RTK_BOOT_VERBOSE` 等，`freset` 恢复缺省。

### 2.8 蓝牙配对授权（C4）

- 设备**始终可被发现**；配对窗口外的配对请求一律拒绝，**白名单设备除外**。
- 窗口由用户手动打开（〔提议〕控制台 `bt pair open [s]` / 手机 App / OLED 菜单 / 网页预约重启），**首次开机也不自动开窗口**。
- 窗口内可选“逐个确认”模式；配对成功后可选择加入白名单（角色 phone/alarm）。
- **PR #4 G5 修订（`571f176`）**：策略持久化于 `link/pair_pol`（`PairPolicy`），默认手机 0x44 与网页开窗均要求 OLED 6 位数字比较确认，工厂解锁且开启旁路时可免开窗/免确认；仅 DEV 档 `bt pair policy set` 可修改。

## 3 后果

> 此处涉及分区布局、数据归属与擦除策略的决定由 ADR-0022 取代。

- 分区表变更需要整片烧录（含分区表）；已出货板子上的 SN 靠 §2.2 迁移保住，`spiffs` 无数据可丢。
- coredump 分区占 64 KB，换来现场崩溃可追。
- 多一步早期加载，启动时间预计增加 <20 ms（C1 实测记录）。
- ADR-0010 §2.4 “不 SAVECONFIG”改为“仅连板口波特率变更与工作模式切换后自动 SAVECONFIG，其余手动 `gnss save`”。

## 4 实施计划（C 系列）

> C1 的分区布局和存储归属由 ADR-0022 取代。

| 卡 | 内容 | 依赖 | 状态 |
| --- | --- | --- | --- |
| C1 | 分区表 + coredump；`nvs_fac` 与 SN 迁移；`nvs_store_init` 只擦用户分区；存储启动日志（§2.3-4）；`config` 共用格式化 | — | 已完成（`e400e74`、`422a43a`） |
| C2 | 接收机配置持久化（波特率/端口/模式键）、`gnss save`（自动保存仅随波特率变更与 C5a 模式切换）、`gnss freset`、统一 `gnss out`（Hz） | C1 | 已完成（`a2d70a1`、`df668f2`） |
| C3 | `stepEarlyConfig` 两段加载、`BootConfig` 校验、启动失败计数回退 | C1 | 已完成（`bbc23f0`） |
| C4 | `freset` / `factory erase`、诊断开关、蓝牙配对窗口 | C1、C3 | 已完成（`837d12d`、`b318f55`、`ee1b73c`） |
| C5a | 工作模式与基站 RTCM 报文集合 | C2 | 已完成（`2f78b0e`；遗留清理 C5a2 `abf1178`）；外场 HIL 待测，见 `docs/reports/C5a.md` 末尾 |
| C5b | smartBase（4 站点、1 m） | C5a | **暂停**（用户 2026-11-18） |
| C5c | 其他输出去向（sink） | C5a，待用户再定 | 未开始，待用户定 sink 种类 |

每张卡：主机测试覆盖新逻辑，IDF 构建 0 warning，G5b/G7b/format/doc_check 全过，上板 HIL；分区或 NVS 布局变化的卡附“老板子升级”实测
（先烧旧固件写入 SN 和白名单，再烧新固件确认迁移）。

## 5 开放问题


- 注册码格式与校验方式（只预留 `fac/reg` 槽位）。
- 板卡信息/校准数据的具体字段（C1 只建 `fac` 命名空间与 SN）。
- C5c 的 sink 种类（NTRIP、UART 透传…）。
