# P2 客户需求缺口梳理与状态（REQ-001～REQ-022）

- 分支：`feat/req-gap-closure`（基于 `chore/idf-v6.1.1` `7c35c52`，ESP-IDF v6.1.1）。
- 需求来源：[P2 下一代设备客户需求](P2-nextgen-customer.md)（客户文档 2026-10-22）。本表在其 §2（2026-12-07 同步）基础上，按 2026-12-11 代码与合入记录逐项复核。
- 状态图例：✅ 已满足（固件侧）｜🟡 部分满足｜❌ 未开始｜⛔ 非固件（硬件/App），固件仅配合。
- HIL 列：`PASS` / `部分` / `NOT_RUN`，依据为 `docs/reports/` 中的报告；没有报告的项写 `NOT_RUN`。

## 1. 总表

| REQ | 需求摘要 | 状态 | 固件现状（证据） | 剩余缺口 | HIL |
|---|---|---|---|---|---|
| 001 | 报警 ≥85 dB(A)@1 m | ⛔🟡 | 板载蜂鸣器为 GPIO13 开关（`main/board/BoardProfile.cpp:10`）；外置喇叭 ExternalSpeak E1 v1 链路固件已合入（`3761807`，ADR-0027 仍为“提议”） | 声压实测；ADR-0027 定稿 | NOT_RUN |
| 002 | 扬声器不在背面 | ⛔ | — | 结构设计 | — |
| 003 | LED 10 m 迎光可见 | ⛔ | 固件支持常亮/闪烁节奏（IND1） | 硬件选型与目视测试 | NOT_RUN |
| 004 | ≥10 围栏×40 点，double ≥7 位，设备端判断，报警 ≤1 s | ✅ | F1/F1b 10×40 本地围栏、蓝牙 0x60/0x61/0x62（ADR-0026） | 报警时延 ≤1 s 未专项计时；40 点 0x61 满长导入、满 10 槽堆/栈复测、写槽后断电恢复（`docs/reports/F1F2-HIL.md`） | 部分 |
| 005 | 空中加载/更新单个或全部围栏，API 有文档 | ✅ | MQTT `fence.put/patch/del/sync.*` 原子同步（F4+S2）、v1.1 标准主题 `p2/<SN>/req` | 平台侧适配联调；对外正式文档按 2026-12-01 决定待本地围栏完整测试后发布 | 部分 |
| 006 | 网络（RTK 改正+MQTT）数秒内自动恢复；长断网与围栏报警区分显示 | 🟡 | 恢复：N1 链路恢复、NW1 交接唤醒、NW2 失败诊断；OLED 有网络状态文本（`main/def/NetStatusText.hpp`） | **长断网独立告警缺失**：`main/def/IndicatorDef.hpp:13` `PatternId` 无断网节奏；需定义断网阈值、指示方式及与围栏报警的优先级 | 部分 |
| 007 | 充电时不自动开机 | 🟡 | 充电待机模式 `BootMode::kChargeStandby`，长按才开机（`main/modules/power/PowerModule.cpp:577`、B2/B3/PW1） | 客户 2.4.0.9 现象未复现；B2 硬关断、注入类项未测 | 部分 |
| 008 | 完整 API 文档（MQTT/RPC、载荷、应答） | 🟡 | `docs/protocol/mqtt_fence_protocol.md`、`docs/protocol/mqtt/v1_1/`（schema+vectors）、CA3 扩展、交接包 `docs/handoff/sw-2026-12-10/` | 面向客户的正式版 API 文档（含 TLS/证书、错误码、版本策略）未出 | — |
| 009 | 围栏类型 1 字节，可小消息修改 | ✅ | `warn_type` + 16 项报警档案，`fence.patch` / `alarm.profile.set` | — | 部分 |
| 010 | 声+光/仅声/仅光，≥2 种声音，闪烁频率可调或常亮 | ✅ | P2 本机：IND1 数据驱动节奏，档案 `mode`(0–3)/`blink_ms`/`motor` 可配；板载蜂鸣器只有一种声音（`main/modules/fence/FenceStore.hpp:67` `kLimitsSounds = 1U`），按 2026-12-11 决定**多声音由外置喇叭 ExternalSpeak 实现**（I2S 功放 + 模拟 DAC，E1 已能播放三级音型） | 档案 `sound` 编号到 ExternalSpeak 音型的映射与报警器协议 v2（ADR-0027）随外置喇叭工作推进，见 G9 | 部分 |
| 011 | 抗震 | ⛔ | — | 结构 | — |
| 012 | KlickFast 支架 | ⛔ | — | 结构 | — |
| 013 | （可选）蓝牙音频到 Peltor 耳机 | ❌ | 无 A2DP/HFP 实现；ExternalSpeak 走 I2S 本地喇叭，不覆盖此项 | 评估 RAM/Flash 预算（BT 堆已紧张）与 A2DP Source 可行性 | — |
| 014 | HTTP/NTRIP/MQTT 用 TLS 1.2/1.3，校验证书，文档化密码套件 | 🟡 | MQTT over TLS 1.2 ✅（N3a，SSL ctx 2）；HTTPS 证书链探测 ✅（CA4 `HttpProbe`，SSL ctx 3，合入 `95edb0c`） ；NTRIP over TLS 1.2 ✅（G3，SSL ctx 1，`ntrip.tls` 开关 + `ca/ntrip`，真机见 `docs/reports/HIL-g3-ntrip-tls.md`） | HTTPS 仅探测、无业务通道；**密码套件未固化与文档化**（ADR-0021 Q5 待 EC600U 实测）；Wi‑Fi 模式 MQTT 的 TLS 待核 | 部分 |
| 015 | CA 信任库可更新 | ✅ | CA1–CA3：`ca` 存储 + 7 步 X.509 校验、网页 `/ca*`、蓝牙 0x34、MQTT `cfg.ca.*` 两段提交与回滚；CA4 接通 `ca/http` | CA3 平台联调；CA1/2 的 D4/D5/C4 与 `production` 只读补测 | PASS（CA3 16/16） |
| 016 | 仅用户显式操作后允许蓝牙配对（工厂例外） | 🟡 | 窗口外默认拒绝、白名单放行（`main/modules/bt_link/BtPairing.cpp:21` `pairQuery`）；OLED 按键开窗 + 数字比较确认（`main/modules/oled/OledActions.cpp:119`）；SSP IO cap `IO` | 已连接手机发 0x44 开窗不要求设备端确认（`components/link_core/services/PairService.cpp:115`，`confirm=false`）需评估；工厂例外策略未成文；完整流程 HIL 未做 | NOT_RUN |
| 017 | 无定位时不得向 RTK 服务发送 GGA | ✅ | Q1 GGA 有效门控（`ggaGateStatus`） | 实网长时间验证 | 部分 |
| 018 | 可编程配置 API | 🟡 | 蓝牙 0x12/0x33/0x34 等；MQTT 仅 `fence.*`/`alarm.*`/`dev.*`/`cfg.ca.*` | **通用远程配置 `cfg.*` 仍为预留**（`docs/protocol/mqtt_fence_protocol.md:9`）；需确定开放键白名单 | — |
| 019 | 初始配置后仅授权方可改配置 | ✅ | 按 2026-12-11 决定由 Nav App 激活码机制实现：只有已激活手机上的 App 可修改配置，未激活只能查看；固件侧另有工厂解锁（`main/modules/system/FactoryCmds.cpp:352`）与按调用方拒绝（`settings::Error::kLocked`）。原 2026-11-26 固件 SN 锁定方案 b 不再作为本需求的验收条件 | App 侧激活码实现；MQTT 远程配置开放时的授权见 G6 | — |
| 020 | SingularNav App 可靠 | ⛔ | 固件侧配合项见 `docs/handoff/sw-2026-12-10/NAV-APP-requests.md` | App 侧 | — |
| 021 | 2.4.0.9 连不上 PointPerfect Flex；蜂鸣间隔/时长错；断网不恢复 | 🟡 | 蜂鸣节奏改由独立定时器（不再绑 GGA）✅；断网恢复见 006 ✅ | **PointPerfect Flex 实网联调未做**（代码与文档无相关实现/记录），需账号与 caster 参数，确认是否需 NTRIP TLS（关联 014） | NOT_RUN |
| 022 | 各台特性一致（音调、闪烁规律） | ✅ | 节奏由固件定时器统一；音型一致性随多声音一起放到 ExternalSpeak（数字合成音型，各台一致），P2 板载自激蜂鸣器（2.7 vs 3 kHz）仅作单一提示音 | 随 G9 | — |

## 2. 统计

| 状态 | 数量 | REQ |
|---|---:|---|
| ✅ 已满足 | 8 | 004、005、009、010、015、017、019、022 |
| 🟡 部分满足 | 8 | 001、006、007、008、014、016、018、021 |
| ❌ 未开始 | 1 | 013 |
| ⛔ 非固件 | 5 | 002、003、011、012、020 |

（001 同时涉及硬件与外置喇叭，计入 🟡。）

2026-12-11 用户决定：REQ-019 由 Nav App 激活码满足；REQ-010/022 的多声音由 ExternalSpeak 承担，P2 本机保持单一提示音。

## 3. 待补齐固件工作项（建议顺序）

| # | 工作项 | 覆盖 REQ | 依赖/阻塞 | 状态 |
|---|---|---|---|---|
| G1 | ~~SN 锁定~~：2026-12-11 用户决定改由 Nav App 激活码机制满足 REQ-019，固件不做 | 019 | — | 取消 |
| G2 | 长断网告警：定义阈值（如 4G/MQTT/NTRIP 持续断开 N 分钟）、新增 `PatternId`/OLED 提示，优先级低于围栏报警 | 006 | 需用户定阈值与指示方式 | 未开始 |
| G3 | NTRIP over TLS（EC600U `QSSLOPEN` + `ca/ntrip`） | 014、021 | 自建 TLS 测试 caster（已用） | ✅ 完成（门禁 49/49，HIL T0–T8 PASS，2026-12-11）；后续 `feat/ntrip-tls-errors` 已区分 579 `tls_handshake`（门禁 49/49 PASS，HIL `NOT_RUN` 暂缓）；公网 caster 待 G8 |
| G4 | 密码套件固化与文档（MQTT/HTTPS/NTRIP 的 `QSSLCFG ciphersuite`） | 014、008 | EC600U 实测支持列表 | 未开始 |
| G5 | 蓝牙配对策略收口：0x44 开窗是否需设备端确认、工厂例外成文、完整 HIL | 016 | 需用户确认策略 | 部分 |
| G6 | MQTT `cfg.*` 通用远程配置（开放键白名单，`NOT_AUTHORIZED` 落地） | 018 | 需与服务器定开放范围，先出 ADR | 未开始 |
| G7 | 面向客户的 API 正式文档 | 008、005 | G4、G6 结论；本地围栏完整测试 | 部分 |
| G8 | PointPerfect Flex 实网联调 | 021 | 账号/挂载点；可能依赖 G3 | 未开始 |
| G9 | 多声音与音型一致：在 ExternalSpeak 上实现（I2S 喇叭 / 模拟 DAC），P2 档案 `sound` 编号映射到外置喇叭音型，报警器协议 v2 | 010、022 | ADR-0027 定稿 | 方案已定 |
| G10 | 补测：报警时延 ≤1 s 计时、40 点满长与满槽、断电恢复、充电不开机复现 | 004、007 | 台架/外场 HIL 授权 | 未开始 |
| G11 | 蓝牙音频到 Peltor 耳机可行性评估 | 013 | 可选需求 | 未开始 |

## 4. 需用户/外部确认

1. G2 断网告警阈值与指示方式（OLED 图标 / LED 节奏 / 是否蜂鸣）。
2. G5 已连接手机发起 0x44 开窗时是否仍需设备端按键确认；工厂例外范围。
3. G6 MQTT 远程配置开放哪些键（授权由 App 激活码负责）。
4. G3/G8 测试用 TLS caster 与 PointPerfect 账号。
5. G9 ExternalSpeak 音型清单与 ADR-0027 定稿。
