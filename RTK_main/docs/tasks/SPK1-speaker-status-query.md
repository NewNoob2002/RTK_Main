# 任务卡 SPK1 — 外置报警器状态查询（Nav 0x45 + 网页只读显示）

状态：待 HIL（实现完成 2026-12-21；Codex 完成前三笔，Claude 收尾，见“实施记录”）
分支：`feat/spk-status-query`（独立 worktree `../RTK_Main-spk`）

## 目标

Nav App 和网页能看到外置报警器（ExternalSpeak）的状态：是否在线、电量、供电/故障标志、身份、音型和当前生效的参数。

- **Nav App 只查询、不设置**：新增手机报文 0x45，只回应 QUERY，SET 一律回 `02 02`。
- **网页只显示**：WS `status` 新增只读 `spk` 组，加一张「外置报警器」卡片，不做设置控件。
- **设置入口不变**：一是喇叭自己的上位机（修改喇叭默认参数），二是 P2 的业务逻辑（控制台、MQTT `cfg.set spk.*`）。
- **参数以谁为准**（用户 2026-12-21 决定）：P2 的业务逻辑没有显式设置过 `spk.*` 时，P2 不向喇叭下发 0xB3，改为用 0xB3 QUERY 回读，沿用喇叭的值（也就是上位机设的默认值）；显式设置过之后，以 P2 为准下发。
- MQTT 遥测不在本卡范围（用户 2026-12-21：本次不做）。

## 授权

- 上板 / 串口 HIL：完成后另行申请（P2 + ExternalSpeak 双板）。
- 外部账户与测试服务器：无。
- 跨工程：ExternalSpeak **预计不改**：它已经发送 HELLO（fw、serial、caps、tone_count）和 0x41 `[4]` power_flags，也已应答 0xB3 QUERY（`ExternalSpeak/main/Link.c`）。只要发现需要改喇叭侧，就停下来上报。
- 冻结文件：不改。`components/device_proto/include/proto/AlarmCodec.hpp`、`DevProtoAlarm.h`、`LinkManager.hpp` 都在冻结清单里；power_flags 在 `main/` 里直接从心跳原始载荷 `[4]` 读取。`DevProtoAlarmV2.h` 也在冻结清单里，0xB3 QUERY 用现有的 `spk_frame(..., DEV_PROTO_TYPE_QUERY, ...)` 和 `spk_decode_params()` 组帧、解码，不改头文件。
- 组件依赖表、预算阈值、版本号：未授权。
- 合入 `main`：HIL 通过后另行授权。

## 范围与设计

### 1. 数据源：数据中心新增 `speaker` 快照（`main/def/`）

| 字段 | 来源 | 现状 |
|---|---|---|
| link（无配对/离线/在线 v1/在线 v2） | 白名单 + `core::s_speaker.peer/active()` | 已有，散落各处 |
| MAC | 当前会话或最近一次连接 | 需要保存 |
| proto_ver、caps、tone_count、fw_version、serial | 0xB1 HELLO | **目前直接丢弃**（`SpeakerV2.hpp` `hello()`），需要保存 |
| 电量、本地状态 | 0x41 心跳 | 已有（`data.heartbeat`） |
| power_flags | 0x41 `[4]` | **未解析**，从原始载荷读取 |
| 上次心跳时间 | 0x41 | 需要记录 |
| 生效参数（16 B，与 0xB3 同布局） | 0xB3 QUERY 回读，或 P2 下发后收到 ACK | 当前只有 P2 侧 NVS 值，没有回读 |
| 参数同步状态（未下发/已发未确认/已确认/已回读） | `SpeakerV2` `s_state` | 已有部分字段 |
| 当前报警等级、音型 | 0x40 合成结果 | 已有 |

只在 kLink 链路任务里写，其他执行器经数据中心快照读取，不新增任务，热路径不分配堆。

### 2. 参数权威：「P2 未显式设置就沿用喇叭」

- `alarm/spk` NVS 记录改成表示 **P2 显式设置的值**：记录不存在 = 未设置。测试期不做旧格式兼容（ADR-0029 §4.1 归零窗口）。
- 握手后：
  - 未设置：发 0xB3 **QUERY**，把应答作为生效值，**不发 SET**。
  - 已设置：照旧发 0xB3 SET，收到 ACK 后把下发值记为生效值。
- 控制台或 MQTT 写某个 `spk.*` 键时，以当前生效值（回读值；没有回读时用协议默认值）为底合并该字段，再整条保存并下发。
- `cfg.get spk.*` 和控制台 `bt alarm tone show` 返回当前生效值，并标明来源（喇叭/P2）。
- `freset` 清除记录后回到“沿用喇叭”。
- 要在 ADR-0027 中写清的边界：P2 显式设置后，上位机改的默认值在下次连接时会被覆盖；需要恢复时用 `freset`，或者另行增加“清除 P2 覆盖”的命令（本卡不做）。

### 3. Nav 报文 0x45「外置报警器状态」（`docs/protocol/phone_protocol.md`）

- 仅 PHONE 角色可用。QUERY 载荷为空或 `[00]`，应答固定 64 B，小端；SET 回 `02 02`；超出的请求字节忽略。

| 偏移 | 类型 | 字段 |
|---|---|---|
| 0 | u8 | ver = 1 |
| 1 | u8 | link：0 无配对，1 离线，2 在线（v1），3 在线（v2 已握手） |
| 2 | u8 | 喇叭电量 %，0xFF 未知 |
| 3 | u8 | 本地状态：0 空闲，1 鸣响，2 静音，3 试响，0xFF 未知 |
| 4 | u8 | power_flags：bit0 充电，bit1 USB 在位，bit2 功放故障，bit3 电池低电；0xFF 未知 |
| 5 | u8 | 喇叭协议版本，0 未知 |
| 6 | u16 | caps（HELLO） |
| 8 | u8 | tone_count，0 未知 |
| 9 | u8 | 参数状态：0 未知，1 已回读（沿用喇叭），2 P2 已下发待确认，3 P2 已下发已确认 |
| 10 | u8[6] | 喇叭 MAC（离线时为最近一次连接的那台，从未连过则全 0） |
| 16 | char[12] | 喇叭固件版本（不足补 0） |
| 28 | char[16] | 喇叭序列号（不足补 0） |
| 44 | u8[16] | 生效参数，布局同 0xB3（`alarm_protocol.md` §4.5） |
| 60 | u8 | 当前报警等级（0x40 level） |
| 61 | u8 | 当前音型（0x40 sound，0xFF 无） |
| 62 | u16 | 距上次心跳的秒数，封顶 0xFFFE；0xFFFF 未知 |

- 离线时：@2–@4 填 0xFF，身份和参数字段保留最近一次连接的值（@1 能区分在线/离线）。
- 0x45 原是报警器 v2 的预留号，已迁到 0xB1（`alarm_protocol.md` §7），现在空闲；交接时请 App 厂商确认不冲突。

### 4. 网页（`docs/web/ws-protocol.md` 新增 §11）

- `status` 新增只读 `spk` 组：`link`、`mac`、`fw`、`sn`、`proto`、`caps`、`tones`、`batt`、`chg`、`usb`、`amp_fault`、`low`、`state`、`level`、`sound`、`params:{...}`、`params_src`、`hb_age_s`。
- 节拍复用 1 Hz `status`：`link`、`state`、标志位、`level` 一变化当拍就发；`batt` 和 `hb_age_s` 只变化时按至少 5 s 节流（参照 §9.1）。不具备蓝牙能力的构建省略该组。
- 前端：新增只读卡片「外置报警器」（放在诊断或状态页），中英文 i18n；离线时显示最近一次的身份并标灰。按 `doc-map` 跑 G2-webui，提交 `npm run build:ui` 产物。

### 5. 控制台

`bt alarm` 补充显示 HELLO 身份、power_flags、参数来源（DEV/PRODUCTION 都只读）。

## 验收

- 门禁：`run_gates.sh` 全量（含全部 G3 档位、G2-webui、G2-external_speak/G3b-external_speak：本卡不改共享组件，但仍要确认 ExternalSpeak 不受影响）。
- 主机测试：
  - 0x45 编码：在线 v2、在线 v1、离线、从未配对四种状态的字节级用例；SET 回 `02 02`。
  - HELLO 字段保存、power_flags 解析。
  - 参数权威：未设置时只发 QUERY，不发 SET；设置单个字段时以回读值为底合并；`freset` 后恢复为沿用喇叭。
  - WS `spk` 组的差分与 5 s 节流。
- HIL（P2 + ExternalSpeak）：
  1. 上位机改喇叭音量后连接 P2，P2 不覆盖，0x45 和网页显示喇叭的值；
  2. MQTT 或控制台改 `spk.volume` 后，以 P2 为准下发，0x45 @9 = 3；
  3. 充电/拔 USB 时 power_flags 跟着变；
  4. 断链后 0x45 @1 = 1，身份字段保留；
  5. 网页卡片与 0x45 一致；
  6. 堆和栈高水位与基线对比。

## 文档影响

- `docs/protocol/phone_protocol.md`：新增 0x45（冻结文件，用户 2026-12-21 授权修改并更新 `docs/frozen.sha256`）；`alarm_protocol.md` §4.9 只做指引。
- `docs/protocol/alarm_protocol.md`：§4.2 RTK 保存 HELLO 字段；§4.5 参数权威与 0xB3 QUERY 回读；§6 E2 实现。
- `docs/web/ws-protocol.md`：新增 §11 `spk` 组。
- `docs/adr/ADR-0027`：修订记录（参数权威）。
- `docs/adr/ADR-0030`：`spk.*` 读取语义（生效值与来源）。
- `docs/handoff/`：Nav App 厂商交接包增加 0x45 说明。
- 按 `docs/dev/doc-map.md` 核对其余映射项。

## 实施记录（2026-12-21）

- 网页 `spk` 组**单独成帧**（未放进主 `status` 帧）：最大取值时与主分组合计会超过 1 KiB；复用 `buildStatusFrame(part=kSpeaker)`，不新增栈白名单条目。每拍最多一帧、客户端轮转、不占控制预留。
- 快照比 RX 处理晚一轮发布（每轮 `pollSpeaker` 末尾），约 1 个 tick 的延迟。
- 网页卡片放在“蓝牙”页；离线以徽标“离线”表示，未做整卡置灰。
- 2026-12-21 用户决定移除网页外置报警器状态卡片与 WS `status.spk`（Wi-Fi 模式下 P2 不启动蓝牙，无法连接喇叭更新数据）。
- `tools/web_mock` 未加 `spk` 组（需复核项，未改）。
