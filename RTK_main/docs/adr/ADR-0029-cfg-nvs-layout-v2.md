# ADR-0029 cfg NVS 布局 v2：按领域拆分命名空间与布局版本号

- 状态：已实施并修订（2026-12-11 `feat/cfg-layout-v2` 落地分域布局；2026-12-14 按用户决策去除测试期 `rtk/*` v1→v2 迁移代码，仅保留 C7 客户旧版 EEPROM→SN/PN 迁移，当前布局版本归为 `1`，待交付客户时再正式冻结为 V1）

控制台写入命令改为运行期权限判断，NVS 布局和键名保持不变。
- 日期：2026-12-11（2026-12-14 修订）
- 范围：`spiffs` cfg NVS 分区（0x3D0000，128 KB）中用户配置的命名空间划分、键名、记录版本、布局版本号与启动迁移；修订 ADR-0022 §2.2/§2.3
- 不变：`fac`/`facbk`（出厂身份）、`ca`（CA 信任库）、`fence`（围栏，ADR-0026）、`mig/done` 等 EEPROM 迁移记录、系统 NVS 分区

## 背景

- ADR-0022 §2.3 规划了 `gnss`、`rtk`、`link`、`dbg`、`boot`、`net`、`ntrip` 等命名空间，但实现时大部分非 GNSS 配置都写进了 `rtk`：

  | 现键（`rtk/*`） | 实际领域 |
  |---|---|
  | `ant_height`、`ppp_enable`、`sat_cfg` | GNSS |
  | `alarm_wl`、`pair_next` | 蓝牙链路 |
  | `json_srv`、`json_ext` | HTTP/JSON 服务器 |
  | `ntrip_v1`、`ntrip_tls`（G3 新增） | NTRIP |
  | `mqtt_v1` | MQTT |

- SN/PN 已迁到 `fac`/`facbk`，`rtk` 已不含设备身份，名字与内容不符。
- `link`、`ntrip` 两个命名空间从未被写入，`nvs_store_erase_user` 清它们只是空操作。
- 没有记录“当前 cfg 布局是第几版”，以后再调整只能靠探测旧键是否存在，迁移逻辑会越积越乱。
- 目前没有客户设备，只有内部测试机，改布局成本最低（2026-12-11 用户确认）。

## 决定

### 1. 命名空间划分（布局 v2）

每个模块只读写自己的命名空间。NVS 命名空间名 ≤15 字符，键名 ≤15 字符。

| 命名空间 | 内容 | 来源 | 被 `erase_user` 清 |
|---|---|---|---|
| `gnss` | 原有 GNSS 键 + `ant_h`、`ppp`、`sat_cfg` | `rtk/ant_height`、`rtk/ppp_enable`、`rtk/sat_cfg` | 是 |
| `link` | `alarm_wl`、`pair_next` | `rtk/*` 同名键 | 是 |
| `http` | `srv`（JSON 服务器记录，合并原 `json_srv` 与 `json_ext`） | `rtk/json_srv` + `rtk/json_ext` | 是 |
| `ntrip` | `cfg`（v2 记录，含 `tls`） | `rtk/ntrip_v1` + `rtk/ntrip_tls` | 是 |
| `mqtt` | `cfg`（v1 记录原样搬移） | `rtk/mqtt_v1` | 是 |
| `net` | `apn_v3`（不变） | — | 是 |
| `dbg`、`boot` | 不变 | — | 是 |
| `fence` | 不变 | — | 是（围栏属用户数据，恢复出厂语义不变） |
| `auth` | `web`（88 B v1 记录，含用户名、盐、PBKDF2-HMAC-SHA256 摘要和迭代次数） | Web 登录账号 | 是 |
| `rtk` | 当前布局不再写入；旧测试机遗留的 `rtk/*` 配置键不迁移（2026-12-14 修订），仅保留 SN/PN 兼容读取 | — | 是（清除遗留数据） |
| `fac`、`facbk` | 新增 `pins`，cfg 主副本与系统 NVS 备份 | 工厂引脚覆盖，见 ADR-0032 §3 | 否 |
| `ca`、`mig` | 不变 | — | 否 |

- `NVS_STORE_NS "rtk"` 定义在 `components/nvs_store/NvsStore.c:13`（非冻结），`alarm_wl` 的读写改用新的 `link` 命名空间宏即可；冻结头 `NvsStore.h` 已有 `NVS_STORE_NTRIP_NAMESPACE "ntrip"`，无需改冻结文件。新增的命名空间宏放在 `.c` 或非冻结头中。
- `nvs_store_erase_user` 的清除列表同步加入 `http`、`mqtt` 以及 §3 中所有标为“是”的用户配置预留命名空间（`nvs_store_clear_namespace` 对未创建的命名空间直接返回 `ESP_OK`、无写盘开销，可防止后续功能落地时漏清）。清除列表与 §1/§3 一致，由主机测试检查。

### 2. 记录格式约定

- 多字段配置用 blob 记录，开头固定 4 字节头：`u8 ver`、`u8 rsv`（写 0）、`u16 len`（记录总长，含头，小端）。`len` 用 `u16`，因为现有 MQTT 记录已有 262 B，`u8` 装不下。
- 单条记录上限 1 KB，迁移与读写用静态或栈缓冲，不分配堆。证书、私钥、密钥这类大块数据（如 `pp/cert`、`pp/pkey`）不算记录，按原始 blob 存，不套记录头。
- 例外：`mqtt/cfg` 沿用原 `rtk/mqtt_v1` 按长度区分的格式（166 B / 262 B），不加记录头；下次修改 MQTT 记录结构时再换新键（如 `cfg2`）并改用本节格式。
- 工厂 `pins` 记录使用独立的版本、状态、次数、项数、功能编号与 GPIO 列表及 CRC。主副本为提交点，损坏时读备份；`freset` 保留，`factory erase` 同时清除两份。
- 读取规则：
  - `ver` 相同、`len` 一致 → 正常读取；
  - `ver` 相同、`len` 比当前结构短 → 旧版本写入，缺的尾部字段取默认值（以后只在结构末尾追加字段，不改已有字段含义和偏移）；
  - `ver` 不认识或 `len` 比当前结构长 → 视为该记录不可解析，按 §4.4 处理。
- 单值配置（开关、阈值）直接用 `u8`/`u16`/`u32` 键，不套记录头。
- 字段含义要改时换新键名（如 `cfg` → `cfg2`）并写迁移，不在原键上复用。

### 3. 预留命名空间与键

NVS 是键值存储，新增键或命名空间不会挪动已有数据，所以“预留”不是提前占空间，也不写占位值（占位值会被误当成用户设置，还浪费条目）。预留的意义是：**名字和归属现在定死**，以后加功能直接用，不再改布局版本。

本表结合 P2/E1 多产品硬件特性（`BoardProfile` 中的蜂鸣器/OLED/IMU/外置电台/SD 卡）、客户需求（REQ-001～022）及参考固件 `SparkFun_RTK_Everywhere_Firmware`（`Firmware/RTK_Everywhere/settings.h`）的配置域一并定名；所有命名空间名与键名均 ≤15 字符。

| 命名空间 | `erase_user` | 预留键 | 用途（对应需求/硬件/参考来源） |
|---|---|---|---|
| `gnss` | 是 | `ant_ext` | 天线扩展记录：相位中心偏移（APC mm）、杆尖高程输出开关、RTCM 1033 天线描述符/序列号/Setup ID |
| `gnss` | 是 | `rover` | Rover 扩展记录：动态模型、截止仰角 `min_elev`、最低信噪比 `min_cn0`、多径抑制、RTK 最大差分龄期/差分源类型/可靠性等级 |
| `gnss` | 是 | `ppp_cfg` | PPP 扩展记录：PPP 模式（禁用/B2b/HAS/Auto）、参考基准 datum、超时秒数、水平/垂直收敛阈值（配合已有 `gnss/ppp` 开关） |
| `gnss` | 是 | `base_ext` | 基站扩展记录：固定基站坐标类型（ECEF/大地）与 ECEF XYZ、Survey-In 起始精度阈值、RTCM 最低仰角、大地水准面高差扣除 |
| `gnss` | 是 | `corr_pri` | 差分源仲裁记录：多差分源优先级表（外置电台/蓝牙/4G NTRIP/Wi-Fi/PPP/PointPerfect/ESP-NOW 等）与差分超时寿命秒数 |
| `gnss` | 是 | `msg_ext` | 扩展报文速率覆盖：Rover 侧 RTCM / 原始观测及厂商专有报文（PQTM/UBX/Unicore/SBF）输出速率 |
| `gnss` | 是 | `pulse` | 外部 1PPS 脉冲记录：使能、脉宽、极性、周期（硬件支持时启用） |
| `marks` | 是 | `m0`～`m7` | 常用固定基站已知点坐标簿（参考 SparkFun `StationCoordinates-ECEF/Geodetic`）：按槽存名称、坐标类型及 ECEF/大地坐标，支持外业快速选点 |
| `imu` | 是 | `cfg`、`cal` | P2 已有 `Feature::kImu`：倾斜补偿开关、安装角与杆臂偏移（`cfg`）；用户现场标定状态与参数（`cal`；若为出厂一次性标定则放入 `fac`） |
| `alarm` | 是 | `net_lost`、`spk`、`beep` | REQ-006/010/022：长断网告警（`net_lost`：阈值秒、指示方式、是否蜂鸣，G2）；外置喇叭（`spk`：音量、音型映射，G9 / ADR-0027；**记录存在即表示 P2 显式设置**，不存在时沿用喇叭回读值，SPK1 2026-12-21）；本机蜂鸣器总开关（`beep`，u8） |
| `link` | 是 | `bt_name`、`pair_pol`、`bt_mode`、`serial` | REQ-016 / G5：蓝牙名后缀（`bt_name`）、配对策略（`pair_pol`：0x44 开窗确认与工厂例外）、蓝牙工作模式（`bt_mode`：SPP/BLE/双模/关闭）、外部串口与数据口复用（`serial`：数据口/电台口波特率、USB 透传 GNSS、复用通道） |
| `ntrip` | 是 | `prof1`、`prof2` | REQ-021 / G8：备用 NTRIP Client 配置（与 `cfg` 同格式，主备切换或 PointPerfect Flex）；`srv0`、`srv1`：基站模式 NTRIP Server 上传配置（caster 地址、端口、挂载点、密码、TLS，参考 SparkFun 最多 4 路 `ntripServer_*`，本机先留 2 路）。当前不实现 NTRIP Server / Caster |
| `pp` | 是 | `cfg`、`ztp`、`keys`、`cert`、`pkey` | PointPerfect / SSR（REQ-021 / G8）：服务模式（Disabled/Flex/IP-MQTT/L-Band）、地理区域、自动续期、Localized Distribution 开关与瓦片等级、AssistNow、无固定解超时重置（`cfg`）；ZTP Token/ClientID/Broker/主题（`ztp`）；当前与下一周期 SPARTN 密钥及有效期（`keys`）；mTLS 客户端证书（`cert`）与私钥（`pkey`，区别于根信任库 `ca`，随 `erase_user` 清除） |
| `mqtt` | 是 | `cfg_new`、`cfg_cmt`、`remote` | REQ-018 / G6（ADR-0030）：承载组两段提交暂存记录（`cfg_new`）、双记录原子前滚提交标记（`cfg_cmt`，`BearerCommitMarker` 12 B v2，用于 `net`+`mqtt` 同单提交防掉电撕裂）与预留远程策略（`remote`） |
| `net` | 是 | `cfg_new`、`cell`、`pri`、`tcp_cli`、`tcp_srv`、`udp_srv`、`mdns`、`ntp`、`eth` | REQ-018 / G6（ADR-0030）：承载组 APN 两段提交暂存记录（`cfg_new`）；蜂窝扩展（`cell`：SIM PIN、漫游、制式偏好，与 `apn_v3` 解耦）；多网卡优先级与写超时（`pri`：4G/Wi-Fi STA/以太网）；TCP Client 原始流（`tcp_cli`）；TCP Server 转发（`tcp_srv`）；UDP Server 广播（`udp_srv`）；mDNS 开关与主机名（`mdns`）；GPS 授时 NTP Server（`ntp`：端口、poll/precision/ref_id/root_delay/root_disp、请求记录开关）；以太网 DHCP/静态 IP（`eth`，仅含以太网硬件的产品使用） |
| `wifi` | 是 | `sta`、`ap` | STA 模式多组 SSID/密码（最多 4 组）与连接超时（`sta`）；SoftAP 信道、AP/STA 配置模式开关、Captive Portal 开关、Web HTTP 端口（`ap`；当前仅 AP 且 `WIFI_STORAGE_RAM`） |
| `radio` | 是 | `cfg`、`espnow` | E1 已有 `Feature::kRadio`（5002D）及后续 LoRa/UHF 电台：电台开关、模式、频点/信道、波特率、发射功率、协议与自动存 Flash 标记（`cfg`）；ESP-NOW 开关与已配对 MAC 列表（`espnow`） |
| `log` | 是 | `cfg` | E1 已有 `Feature::kSd`（区别于系统调试 `dbg`）：SD 记录总开关、NMEA/RTCM/RINEX 格式开关、文件整点对齐、单文件/总时长上限、RINEX 时长与采样间隔、ARP 定时记录、外部事件触发极性 |
| `boot` | 是 | `last_st`、`pass`、`gnss_dirty`、`rst_cnt` | 启动恢复与一次性标志（扩展已有 `boot/fails`）：上次工作状态恢复（`last_st`：Rover/Base/NTP/WebConfig）；一次性串口透传/固件升级标志（`pass`：GNSS/Radio/IMU 直通，开机消费即清）；跨重启待下发 GNSS 配置脏位图（`gnss_dirty`）；累计复位计数（`rst_cnt`，u32） |
| `ui` | 是 | `oled`、`led`、`btn` | 显示与按键设置：OLED 亮度/熄屏时间/语言/方向（`oled`）；LED 亮度与策略（`led`）；按键双击间隔与禁用功能键防误触（`btn`） |
| `power` | 是 | `auto_off`、`chg` | REQ-007 与续航：无操作或未充电自动关机分钟数（`auto_off`）；充电待机行为（`chg`） |
| `ota` | 是 | `srv`、`req` | 远程升级：升级清单/服务器 URL、自动检查开关与周期（`srv`）；跨重启待执行的组件升级请求（`req`：ESP32/GNSS/Radio/IMU） |
| `prof` | 是 | `meta`、`p0`～`p7` | 多场景用户配置档（参考 SparkFun 最多 8 套 User Profiles）：当前活动档号与各档名称表（`meta`）；各档差异配置或索引（`p0`～`p7`；若单档超 4 KB 则仅存索引，正文放文件系统） |
| `sys` | 是 | `tz`、`unit`、`reboot`、`cfg_rev` | 系统通用设置：跨域配置序号（`cfg_rev`，u32，缺失为 0，ADR-0030）、本地时区偏移时/分/秒（`tz`）；计量单位（米/英尺）与坐标输入格式（`unit`）；无人值守定时重启周期分钟数（`reboot`） |
| `auth` | 是 | `nav_act` | REQ-019：Nav App 激活绑定信息（如激活码摘要/设备绑定标记，若设备端需要保存） |

- **明确不纳入 NVS 预留的参考项**（避免把平台耦合或临时调试项带入配置布局）：
  - FreeRTOS 核绑定、任务优先级、UART/环形缓冲尺寸、PSRAM 阈值（本固件按架构静态定死，不禁用也不开放用户修改）；
  - 单模块串口调试打印开关（本固件已由 `dbg/mask`、`dbg/hex`、`dbg/loglv`、`dbg/report` 统一管理）；
  - Apple MFi `eaProtocol` 与非持久开发者/临时覆盖标志（如 `otaDeveloperOptions`、`baseCasterOverride`）。
- 预留表是本 ADR 的一部分；实际实现某项时在对应任务卡里引用本表，不需要提升布局版本（新键读不到即用默认值）。
- 新增不在本表中的命名空间或键，需修订本 ADR。
- 容量：128 KB 分区共 32 页，每页 126 个 32 B 条目，其中 1 页留作回收（可用 31 页 ≈ 124 KB）。即使上表所有预留项（含 `pp/cert`+`pkey` 约 3 KB、`marks/m0..m7` 约 0.5 KB、`prof` 约 2 KB 及其他常规配置约 6 KB）在单台设备上同时落盘，加上 `fence`（10×40 点约 6.4 KB）与现有键（约 2 KB），总占用仍约 20 KB（< 分区容量的 18%）。实现时用 `nvs_get_stats` 在真机上记录一次占用，写入任务卡报告。

### 4. 布局版本号与启动迁移

#### 4.1 版本号

- 新增 `mig/layout`（`u16`）。不受恢复出厂影响（`mig` 不在 `erase_user` 列表中）。
- **2026-12-14 修订**：当前仅存在内部测试机，客户手中均为旧版 `P2_V3.1_IDF`（只需 C7 迁移 SN/PN），因此去除测试期 `rtk/*` → 分域命名空间的 `migrateV1` 搬移代码，将当前优化后的分域布局版本号归为 **`1`**（`kCfgLayoutCurrent = 1`、`kCfgLayoutMin = 1`）。当前布局尚未最终冻结，交付客户时再正式冻结为 V1；后续交付版本若需调整布局，再提升版本号并增加对应迁移步骤。
- **2026-12-21 修订（SPK1）**：`alarm/spk` 记录的“存在”本身带语义：存在 = P2 显式设置喇叭参数，以 P2 为准下发；不存在 = 沿用喇叭回读值（ADR-0027 §4a）。记录格式不变。
  - 缺失 `mig/layout`（全新出厂机或客户旧固件首次升级）→ 直接写入 `mig/layout = 1`；
  - `layout == 1` → 正常启动，无写入；
  - `layout > 1`（降级到旧固件）→ 记警告日志、不改动任何数据，返回 `kNewer`；
  - `layout < 1`（非法/过旧版本）→ 清除除围栏外全部用户命名空间后写 `mig/layout = 1`。

#### 4.2 启动流程

在 ADR-0022 的 EEPROM 迁移（`mig/done`）之后、各模块读取配置之前执行（`main/modules/storage/LegacyMigration.cpp` `migrateCfgLayout`）：

1. 读 `mig/layout`；缺失时直接写入当前版本（见 §4.1）。
2. 等于当前版本 → 什么都不做。
3. 高于当前版本（降级到旧固件）→ 不改动任何数据，只记一条警告日志；能读懂的键照常读，读不懂的用默认值。
4. 低于 `kCfgLayoutMin` → 按 §4.4 清除后写当前版本。
5. 读写失败 → 记警告日志，不改版本，下次启动重试。
6. 恢复出厂（`erase_user`）后用户命名空间为空，`mig/layout` 不受影响。

#### 4.3 后续布局升级的单步迁移规则

当前没有迁移步骤（2026-12-14 已移除测试期 v1→v2 搬移）。以后交付版本需要提升布局版本时，新增的迁移步骤遵守：

- 对每个旧键：读出 → 转换 → 写新键 → 读回比对 → 一致后删除旧键 → `nvs_commit`；新旧键并存（中途断电）时以旧键为准重新写，保证可重入。
- **暂时失败**（NVS 读写错误、读回不一致）保留旧键、不升级 `mig/layout`，下次启动重试；**永久失败**（旧记录长度或校验不对）删除旧键并用默认值，视为已处理。
- 所有已知旧键处理完毕后才把 `mig/layout` 写成该步目标版本；不认识的键不迁移也不删除，只记日志。
- 迁移在启动任务中同步执行，非 ISR；缓冲按 §2 上限（1 KB）用栈或静态缓冲，注意 `main_task` 栈余量（2026-12-14 HIL 曾因旧 `migrateV1` 击穿 3.5 KiB 栈，`099ebde`）。

#### 4.4 不可迁移时的处理

- **布局版本低于 `kCfgLayoutMin`**：无法知道哪些键还有效，清除 §1/§3 中标为 `erase_user = 是` 的全部用户命名空间（`fence` 除外），再把 `mig/layout` 写成当前版本。
- **布局已是当前版本，但某条记录不可解析**（`ver` 不认识或 `len` 超长，见 §2）：由各模块读取配置时处理，只删除该键并用默认值，记日志；不清整个命名空间，也不改 `mig/layout`。
- 不做整体 `erase_user`；`fence`、`ca`、`fac`、`facbk`、`mig` 任何情况下都不由布局迁移清除。
- 理由：`erase_user` 会清掉围栏，客户一次 OTA 就丢失围栏，违背 REQ-004/005。

### 5. OTA 回滚

- 本布局固件不删除也不读取旧 `rtk/*` 配置键；回滚到旧布局固件时，旧固件仍能读到它自己留下的 `rtk/*` 配置，而在新布局下修改的配置不会带回旧固件。
- 目前无客户设备，接受这个代价。以后发布到客户的版本若再改布局，在对应 ADR 中重新评估回滚策略。

## 对已有测试设备的影响

- 内部测试机与旧版 `P2_V3.1_IDF` / V3.1.x 设备**可以直接 OTA/烧录升级，不需要先 `erase_user`**：缺 `mig/layout` 时直接写 `1`，不搬移 `rtk/*`。
- 保留：SN/PN（`fac`/`facbk`，含 C7 EEPROM 迁移与 `rtk` 兼容读取）、CA、围栏、`net/apn_v3`、蓝牙绑定、`gnss` 原有键。
- 恢复默认（需重新配置）：NTRIP、MQTT、JSON/HTTP 服务器、报警器白名单 `alarm_wl`/`pair_next`、天线高、PPP、`sat_cfg`。
- 已执行过 EEPROM 迁移的设备 `mig/done` 已存在，不会重复迁移。若升级后配置异常，可单独 `erase_user`（会清围栏），或只清对应命名空间。

## 验证要求

- 主机测试（`test/nvs_store/TestLegacyMigration.cpp`）：缺 `mig/layout` 首启写 `1` 且不破坏已有数据、二启零写入；`layout` 高于当前版本保留数据且不写入；低于最低版本清除除围栏外全部用户域并写回 `1`；短记录按结构默认值补足（`TestLegacyMigration.cpp`）；`erase_user` 清除列表由 `test/nvs_store/TestNvsStore.c` 覆盖。
- 真机：升级后 `mig/layout = 1`、重启不再写入，并记录一次 `nvs_get_stats` 占用。

## 后果

- 每个模块只碰自己的命名空间，按模块恢复默认可直接 `nvs_erase_all` 一个命名空间。
- 以后加配置按预留表落地，不再动布局；真需要改格式时有版本号可依。
- 代价：从旧测试布局升级的设备需重新配置网络与部分 GNSS 设置（见“对已有测试设备的影响”）；新布局下的修改不会随回滚带回旧固件（见 §5）。
