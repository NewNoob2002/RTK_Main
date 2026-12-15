# P2 下一代设备客户需求（存档与规划）

- 来源：客户需求文档《P2下一代设备需求_中文译本.pdf》（2026-10-22，8 页，REQ-001～REQ-022）。
- 状态：**仅存档规划，未排期**。当前主线仍是完善 RTK_main 现有功能（见 PROGRESS.md）。
- 对照基线：旧固件 `P2_V3.1_IDF`（`main.c` 版本串 `V3.0.1`）；客户报告的问题固件为 **2.4.0.9**，需确认客户现场版本与该源码是否同一分支。

## 1. 需求与差距

| REQ | 需求摘要 | 旧固件现状（源码证据） | 归属 |
|---|---|---|---|
| 001 | 报警 ≥85 dB(A)@1 m | 自激蜂鸣器，GPIO 开关 | 硬件 |
| 002 | 扬声器不在背面 | — | 硬件 |
| 003 | LED 10 m 迎光可见 | — | 硬件 |
| 004 | ≥10 围栏×40 点，double ≥7 位小数，设备端判断，报警 ≤1 s | `user_geofence.h`：5×20；随 GGA 触发判断 | 固件 |
| 005 | 空中加载/更新单个或全部围栏，API 有文档 | 围栏仅蓝牙下发；MQTT RPC 只有 `query_status`/`set_status`/`warning` | 固件+服务器+App |
| 006 | 网络（RTK 改正+MQTT）数秒内自动恢复；长断网与围栏报警区分显示 | `GSM_NetState` 初始化后不复位；`QMTSTAT` 仅清 `Thingsboard_status`，未见 PDP/socket/MQTT 重建 | 固件 |
| 007 | 充电时不自动开机 | `main.c:119` 充电界面需长按 2.5 s 才开机，需 HIL 复现客户现象 | 固件/硬件 |
| 008 | 完整 API 文档（MQTT/RPC、载荷、应答） | 无 | 固件+服务器 |
| 009 | 围栏类型 1 字节，可小消息修改 | `warn_type` 1 内/2 外 | 固件+App+服务器 |
| 010 | 声+光/仅声/仅光，≥2 种声音，闪烁频率可调或常亮 | 每围栏 led/beep/motor 开关；无 PWM，节奏绑 GGA 频率 | 固件+App |
| 011 | 抗震 | — | 硬件 |
| 012 | KlickFast 支架 | — | 硬件 |
| 013 | （可选）蓝牙音频到 Peltor 耳机 | 无 | 评估 |
| 014 | HTTP/NTRIP/MQTT 用 TLS 1.2/1.3，校验证书，文档化密码套件 | 全部明文 TCP（`AT+QIOPEN ..."TCP"`，`QMTOPEN` 无 SSL） | 固件+服务器 |
| 015 | CA 信任库可更新 | 无 | 固件+服务器/App |
| 016 | 仅用户显式操作后允许蓝牙配对（工厂例外） | `xyz_bluetooth.c:48-54` 自动接受，IO cap `NONE` | 固件+App |
| 017 | 无定位时不得向 RTK 服务发送 GGA | `user_gsm.c:288` 无条件发送 `GGA_buff` | 固件 |
| 018 | 可编程配置 API | 部分 BT 协议 | 固件+服务器 |
| 019 | 初始配置后仅授权方可改配置 | 无 | 固件+服务器+App |
| 020 | SingularNav App 可靠 | — | App |
| 021 | 2.4.0.9 连不上 PointPerfect Flex；蜂鸣间隔/时长错；断网不恢复 | 见 006/010/017 | 固件 |
| 022 | 各台特性一致（音调、闪烁规律） | 音调由自激蜂鸣器决定（2.7 vs 3 kHz） | 硬件+固件 |

## 2. RTK_main 现状（2026-12-07 同步）

> 本节为 2026-12-07 快照，逐项最新状态以 [REQ-GAP-STATUS.md](REQ-GAP-STATUS.md)（2026-12-13 按 `integ/v2-foundation` 源码同步）为准。
- **已合入 `main`**：
  - 4G（EC600U）：N1 链路恢复、N2 NTRIP + RTCM 来源仲裁 + Q1 GGA 有效门控（REQ-017）、N3a MQTT over TLS 1.2、N3b 服务器 `warning` 报警、F2 Wi-Fi 模式 MQTT、NW1 跨任务交接唤醒、N3c 0x33 接入、NW2 失败诊断、N3d 可配置 MQTT 身份、N5–N8 以及 GNSS/4G UART ISR 绑 core1 修复均已合入（ADR-0021）。
  - 电子围栏（WP-FENCE）：F1/F1b（10×40 点本地围栏、蓝牙 0x60/0x61/0x62）、S0 冻结协议 v1.0.1、S1 联调测试服（`server/fence-test/`）、JSON1 零分配 JSON 解析、F4+S2 MQTT 围栏原子同步、F3a/F3b 网页围栏/档案/校时、S3 平台交接包与坐标编辑均已闭环合入（ADR-0026，覆盖 REQ-004/005/008/009）。
  - 指示器（IND1）：LED/马达/蜂鸣器优先级与节奏调度已合入（GPIO 开关节奏，无 PWM 多音调）。
  - 电源/充电待机（B2/B3/PW1）：已合入；网页 OTA 与回滚（O1–O3）、分区统一与旧配置迁移（C6/C7）、WebUI V2（WV2）已合入。
  - 运行期 CA 信任库上传与管理（REQ-015 CA1+CA2，合入 `8f6cd86`）：Kconfig 默认空 CA、`spiffs/ca` 存储与 7 步 X.509 校验、`MqttClient` 动态加载、网页 `/ca*` + WebUI `#/system/certs`、蓝牙 `0x34`/`0x33` 均已合入并完成 HIL 回归（`docs/reports/HIL-ca1-ca2.md`）。
- **进行中**：
  - B4 电池电量估算与充电防跳格（`feat/b4-battery-soc` 已实现待 HIL）。
- **尚未落地的主要需求缺口**：
  - REQ-006 长断网独立告警显示；REQ-010 / 022 多音调 PWM 与闪烁模式（WP-ALARM，需硬件定频蜂鸣器）。
  - REQ-014 / 015 其余项：MQTT `cfg.ca.*` 远程两段提交（CA3）、NTRIP over TLS（待测试 caster 开放 TLS 端口）、4G HTTPS、密码套件固化文档。
  - REQ-016（WP-BT-PAIR 完整按键配对与工厂策略）、REQ-018 / 019（远程可编程配置 API 与授权锁定）、REQ-021（PointPerfect Flex 实网联调）。

## 3. 拟定工作包（未排期）
1. **WP-NET**：4G 连接状态机（PDP→socket→MQTT/NTRIP 分级重连）、TLS+CA 更新、GGA 有效性门控、PointPerfect Flex 联调、MQTT 配置/围栏 API 与文档 —— REQ-005/006/008/014/015/017/018/019/021。先出 ADR。
2. **WP-FENCE**：围栏引擎与固定容量持久化（≥10×40 或 8/16 kB 预算）、类型字节、≤1 s 报警 —— REQ-004/009。
3. **WP-ALARM**：LEDC PWM 生成音调与闪烁模式，报警模式/声音选择 —— REQ-010/022（音调一致性需可定频驱动的蜂鸣器）。
4. **WP-BT-PAIR**：按键开启配对窗口 + 工厂例外 —— REQ-016。

## 4. 待与服务器/App 同事确认
- 服务器是否已有围栏管理与下发接口（旧固件 MQTT 侧未见围栏 RPC，只能确认设备端）。
- MQTT 载荷上限：服务器 broker 与 EC600 `AT+QMTPUB` 单包长度上限需查实后再定分包方案。
- 设备身份与授权（access token / X.509、配置归属锁定）。
- TLS 端点（MQTTS/HTTPS/NTRIPS）与证书链、CA 更新通道。

## 5. 旧版协议文档（参考基线）
位置：`P2 手持式GNSS接收机项目/文档类/`（仓库外）。
- `MQTT平台指令交互.doc`：自定义 MQTT（v3.1/3.1.1，ClientID+用户名+密码）；上行 `v1/devices/me/telemetry` `{"gga","warn_status","client_id"}`；下行 `v1/devices/<SN>` `{"params":{"warning":"1|2","warning_precision":"4.0"}}`；1 min 无下行自动报警。**无围栏下发、无应答、无 TLS。**
- `P2本地电子围栏专用协议指令-20260707.docx`：蓝牙二进制 0x60（列表）/0x61（单围栏读写：名称16B+enable/led/beep/motor/warn_type/point_num+2B 保留+n×(lat,lon double)，记录长 24+16n，40 点=664 B）/0x62（手动打点 Set_Code 1–5）。
- `P2 JSON交互协议说明书.doc`：TCP JSON（motor/beep/led/GGA/upload/GNSS/query_status/set_status）。
- `ThingsBoard OTA升级 - 副本.docx`：ThingsBoard 标准 OTA 主题（`v2/fw/response/+/chunk/+`）。

## 6. 协议制定分工（建议）
- **固件侧起草设备端协议**（MQTT 主题/载荷/应答/错误码、围栏记录格式、分包与版本/CRC、BT 0x60–0x62 扩展）：受存储容量、EC600 单包上限、报警时延等设备约束决定。围栏 MQTT 载荷建议复用 0x61 二进制记录（扩展类型/报警模式字段），保证 BT 与 4G 同一数据模型。
- **服务器/App 同事负责并评审**：围栏主数据归属与冲突策略、授权与设备身份、对客户的服务器 API 文档、App 编辑/配对/锁定流程。
- 双方签字后写 ADR（4G/围栏），再排期实现。

## 7. 已定决策
| 日期 | 决策 | 依据与约束 |
| --- | --- | --- |
| 2026-11-25 | 用户批准：蓝牙帧 payload 上限由 256 B 提高到约 1 KB（拟 `DEV_PROTO_MAX_PAYLOAD` = 1024），不在 BT 侧做围栏分片。 | 40 点围栏记录 24+16×40 = 664 B 超出现行 256 B（`components/device_proto/include/DevProtoFrame.h:19`、`proto/Frame.hpp:21` `kMaxPayload`）；长度字段为 u16，旧固件 `BT_RX_BUFF` 2048 B。随 WP-FENCE 实施：修改冻结头需同步 `docs/frozen.sha256` 与 `docs/protocol/phone_protocol.md`，实测各帧缓冲的 DRAM 增量并写入该工作包报告；当前不改代码。 |
| 2026-11-26 | 用户选定生产 SN 方案 b：SN 为空或出厂默认值时手机 `0x08` 可写；已有有效 SN 后 `0x08` 返回“已锁定”，改写需工厂密钥解锁（调试控制台或 Web 工厂页）。后续 App 增加注册码，未注册只读。 | 现状 `0x08` 无鉴权（`main/modules/bt_link/BtLinkModule.cpp:448` `onStartSnPn`）；满足 ADR-0016 Q1 的非控制台产线写入通道。 |
| 2026-11-26 | 用户批准报警默认表（WP-ALARM）：进栏快 100/100 ms 声光振同步；出栏慢 500/500 ms；精度丢失每 3 s 两短声、LED 常亮、无振动；低电 <10% 每 30 s 一短声；开机一短、关机一长（保留）。每围栏 `led/beep/motor` 开关与 `warn_type`/报警配置按此表；节奏由独立定时器产生，不再绑 GGA。 | REQ-010/021/022。蜂鸣器 YS-SBZ9650DYB05 经 P-MOS SI2333DS 高边开关（BEEP_POWER），若为有源（自激）器件则音调固定，“≥2 种声音”以节奏区分；PWM 调音需确认器件类型，必要时改无源蜂鸣器（硬件）。 |
| 2026-11-26 | 旧 App 兼容：客户使用配套 nav App（`app-release.apk`）。V3.1 仅在连接方**不是** nav App 时（`bt_connect_type != Connect_Nav_APP`，`P2_V3.1_IDF/main/user_src/user_gnss.c:377`）把原始 NMEA（含 ZDA 0.2 Hz、VTG/GLL 1 Hz）转发到蓝牙；nav App 经 0x04 查询取 GGA。故 ZDA/VTG/GLL 只影响第三方测量软件。 | 是否补输出待定。 |
| 2026-12-01 | 用户：报警处理方式按围栏类型由客户自定义组合（声/光/振及节奏），客户自行设置并绑定本地电子围栏；2026-11-26 默认表仅作默认处理。指示输出调度器按数据驱动节奏描述符实现（IND1）。 | REQ-009/010。档案存储与设置入口随 WP-FENCE。 |
| 2026-12-01 | 用户确定顺序：IND1 指示驱动 → N3b 服务器 `warning` 驱动报警 → WP-FENCE 本地围栏。服务器 `warning` 与本地围栏报警同时触发时取高优先级。客户一般不用在线（服务器判定）围栏，N3b 保持最小实现。 | REQ-004/005/010。 |
| 2026-12-01 | 用户：MQTT 远程设置/添加/删除设备本地围栏的通信设计，待本地围栏完整测试通过后再输出正式文档，交服务器软件同事在原平台适配联调；在此之前 `mqtt_fence_protocol.md` §4–§5 围栏部分仅为草案，不对外。 | REQ-005。 |
| 2026-12-11 | 用户：REQ-019 改由 Nav App 激活码机制满足——仅已激活手机上的 App 可修改配置，未激活只能查看；2026-11-26 固件 SN 锁定方案 b 不再作为验收条件。 | 缺口梳理见 `REQ-GAP-STATUS.md`。 |
| 2026-12-11 | 用户：P2 本机只保留一种声音；REQ-010/022 的多声音与音型一致由外置喇叭 ExternalSpeak（I2S 喇叭 + 模拟 DAC）实现。 | ADR-0027。P2 板载蜂鸣器仍为单音；档案 `sound` 上限随 G9 提至 `kLimitsSounds = 4U`（`main/modules/fence/FenceStore.hpp:67`），sound 0–3 映射到喇叭的快间断/慢间断/警笛/双音。 |
| 2026-12-13 | 用户：外置喇叭由喇叭侧上位机经控制台扫描 RTK 并发起 SPP 连接；RTK 开启配对窗口并确认配对后即可连接，或预先把喇叭蓝牙 MAC 加入 RTK 白名单。RTK 侧不实现喇叭自动发现。 | REQ-016、ADR-0027 E2。 |
| 2026-12-15 | 用户：REQ-006 按现有实测判定合格（服务端双断 ≤11.10 s、EC600U 冷复位 11.4–12.5 s 予以接受），不再按 ≤10 s 验收；长断网告警不转发外置喇叭符合预期。 | `REQ-GAP-STATUS.md` REQ-006、G11。D1 射频断接保留为补充测试。 |
| 2026-12-15 | 用户：REQ-013（蓝牙音频到 Peltor 耳机）不考虑，报警音频由外置喇叭 ExternalSpeak 承担；G12 取消。 | ADR-0027。 |
| 2026-12-15 | 用户已注册 PointPerfect 测试账户（每月 40 h 免费额度），G8 实网联调可排期。 | REQ-021。 |
| 2026-12-15 | 用户：G6 远程配置按 `REQ-GAP-STATUS.md` §5 开放；断网告警参数开放（网页/手机/MQTT）；配对策略不新增任何修改入口。 | [ADR-0030](../adr/ADR-0030-mqtt-remote-config.md)，REQ-018/006/016。 |
