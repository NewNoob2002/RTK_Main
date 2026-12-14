# P2 客户需求缺口梳理与状态（REQ-001～REQ-022）

- 分支：`integ/v2-foundation@947dff7`（尚未合入 `main`；`main` 停在 `8bf9827` 即 `feat/req-gap-closure` 合入点），ESP-IDF v6.1.1。
- 需求来源：[P2 下一代设备客户需求](P2-nextgen-customer.md)（客户文档 2026-10-22）。本表在其 §2（2026-12-07 同步）基础上逐项复核：2026-12-11 首版，2026-12-13/14 按 `integ/v2-foundation` 源码与首轮台架 HIL（`builds/hil-integ-v2/2026-12-14-1826M0056/`）同步。
- 状态图例：✅ 已满足（固件侧）｜🟡 部分满足｜❌ 未开始｜⛔ 非固件（硬件/App），固件仅配合。
- HIL 列：`PASS` / `部分` / `NOT_RUN`，依据为 `docs/reports/` 中的报告；没有报告的项写 `NOT_RUN`。

## 1. 总表

| REQ | 需求摘要 | 状态 | 固件现状（证据） | 剩余缺口 | HIL |
|---|---|---|---|---|---|
| 001 | 报警 ≥85 dB(A)@1 m | ⛔🟡 | 板载蜂鸣器为 GPIO13 开关（`main/board/BoardProfile.cpp:10`）；外置喇叭 ExternalSpeak E2 v2 协议固件已合入 `integ/v2-foundation`（ADR-0027 为“E2 MVP 已实施”） | 声压实测；ADR-0027 定稿 | NOT_RUN |
| 002 | 扬声器不在背面 | ⛔ | — | 结构设计 | — |
| 003 | LED 10 m 迎光可见 | ⛔ | 固件支持常亮/闪烁节奏（IND1） | 硬件选型与目视测试 | NOT_RUN |
| 004 | ≥10 围栏×40 点，double ≥7 位，设备端判断，报警 ≤1 s | 🟡 | F1/F1b 10×40 本地围栏、蓝牙 0x60/0x61/0x62（ADR-0026）；`FenceModule` 同时统计确认帧时延 `alarm_lat_ms` 与首帧越界时延 `crossing_lat_ms`（含 2 帧去抖），并已修复零交集槽抢占 | 1 Hz 下双帧去抖自身占约 1 s，需实测并确认是否需要提高默认定位频率；40 点 0x61 满长导入、满 10 槽堆/栈复测、写槽后断电恢复（`docs/reports/F1F2-HIL.md`） | 部分 |
| 005 | 空中加载/更新单个或全部围栏，API 有文档 | ✅ | MQTT `fence.put/patch/del/sync.*` 原子同步（F4+S2）、v1.1 标准主题 `p2/<SN>/req` | 平台侧适配联调；对外正式文档按 2026-12-01 决定待本地围栏完整测试后发布 | 部分 |
| 006 | 网络（RTK 改正+MQTT）数秒内自动恢复；长断网与围栏报警区分显示 | 🟡 | 恢复：N1 链路恢复、NW1 交接唤醒、NW2 失败诊断、G11 恢复计时与退避重置（MQTT 封顶 30 s、串流重开唤醒退避中 MQTT）。长断网告警（G2，`4353b35`）：`main/def/NetLostConfig.hpp` 默认启用、阈值 300 s（10–3600 s）、监视 PDP/NTRIP/MQTT（位掩码），持久化于 cfg；OLED 网络类告警页 + `PatternId::kNetLost`（LED 1 s/1 s，可选每 5 s 两短声 100/100/100/100+4600 ms），优先级 1，低于围栏报警（`main/modules/indicator/IndicatorModule.cpp`、`AlarmCoordinator`） | **D3 `net reset` 5/5 实测恢复 11.4–12.5 s**（EC600U 冷复位占 ~9.7 s，略超暂定 10 s 目标）；D1/D2 射频及服务端阻断待测；B8 阈值触发与自动清除实机 PASS，配置仅 DEV 控制台可改（PRODUCTION 只读） | 部分 |
| 007 | 充电时不自动开机 | 🟡 | 充电待机模式 `BootMode::kChargeStandby`，长按才开机（`main/modules/power/PowerModule.cpp:577`、B2/B3/PW1） | 客户 2.4.0.9 现象未复现；B2 硬关断、注入类项未测 | 部分 |
| 008 | 完整 API 文档（MQTT/RPC、载荷、应答） | 🟡 | `docs/protocol/mqtt_fence_protocol.md`、`docs/protocol/mqtt/v1_1/`（schema+vectors）、CA3 扩展、交接包 `docs/handoff/sw-2026-12-10/` | 面向客户的正式版 API 文档（含 TLS/证书、错误码、版本策略）未出 | — |
| 009 | 围栏类型 1 字节，可小消息修改 | ✅ | `warn_type` + 16 项报警档案，`fence.patch` / `alarm.profile.set` | — | 部分 |
| 010 | 声+光/仅声/仅光，≥2 种声音，闪烁频率可调或常亮 | 🟡 | P2 板载蜂鸣器单音，档案 mode、blink_ms、motor 可配；ExternalSpeak 按档案 sound 0–3 播放快间断、慢间断、警笛、双音；已通过 `FenceAlarmSnapshot::audible` 确保仅光/禁声围栏下外置喇叭保持静默 | B5 四音型双板播放 PASS；室外/轨迹源围栏仅光静默联调待补 | 部分 |
| 011 | 抗震 | ⛔ | — | 结构 | — |
| 012 | KlickFast 支架 | ⛔ | — | 结构 | — |
| 013 | （可选）蓝牙音频到 Peltor 耳机 | ❌ | 无 A2DP/HFP 实现；ExternalSpeak 走 I2S 本地喇叭，不覆盖此项 | 评估 RAM/Flash 预算（BT 堆已紧张）与 A2DP Source 可行性 | — |
| 014 | HTTP/NTRIP/MQTT 用 TLS 1.2/1.3，校验证书，文档化密码套件 | 🟡 | MQTT over TLS 1.2 ✅（N3a，SSL ctx 2，Wi‑Fi 模式与蓝牙模式共用 EC600U 同一 MQTT 客户端，F2 仅去掉模式门控）；HTTPS 证书链探测 ✅（CA4 `HttpProbe`，SSL ctx 3，合入 `95edb0c`）；NTRIP over TLS 1.2 ✅（G3，SSL ctx 1，`ntrip.tls` 开关 + `ca/ntrip`，真机见 `docs/reports/HIL-g3-ntrip-tls.md`；579 区分为 `tls_handshake`） | HTTPS 仅探测且允许 `useCa=false` 降级 `seclevel=0`，无业务通道；**密码套件未固化与文档化**（源码无 `QSSLCFG ciphersuite` 设置，沿用 EC600U 默认；ADR-0021 Q5 待实测） | 部分 |
| 015 | CA 信任库可更新 | ✅ | CA1–CA3：`ca` 存储 + 7 步 X.509 校验、网页 `/ca*`、蓝牙 0x34、MQTT `cfg.ca.*` 两段提交与回滚；CA4 接通 `ca/http` | CA3 平台联调；CA1/2 的 D4/D5/C4 与 `production` 只读补测 | PASS（CA3 16/16） |
| 016 | 仅用户显式操作后允许蓝牙配对（工厂例外） | 🟡 | G5（`571f176`）：手机 0x44 默认要求设备端确认，OLED 支持按键开窗及 6 位数字比较确认，网页预约重启开窗始终要求确认，策略存 `link/pair_pol`。窗外仅白名单可配对，工厂解锁且允许旁路时免开窗、免确认。外置喇叭（`ExternalSpeak/main/Link.c` `947dff7`）采用 `ESP_BT_IO_CAP_IO` + `ESP_SPP_SEC_AUTHENTICATE`，由上位机经喇叭扫描并发起连接，在 P2 端与手机走同一 SSP 数字比较确认/拒绝路径；首次配对建绑并入白名单后，未擦除 NVS 绑定记录时开机自动重连 | 双板 B1–B4（DBG1 扫描、关窗拒绝、开窗 6 位码拒/接、重启免窗 NVS 绑定直连）实机 PASS；真实手机 App 对照与工厂解锁旁路待补 | 部分 |
| 017 | 无定位时不得向 RTK 服务发送 GGA | ✅ | Q1 GGA 有效门控（`ggaGateStatus`）+ `NtripGga.hpp` 5 s 时效与内容复核 | 实网长时间验证（C5） | 部分 |
| 018 | 可编程配置 API | 🟡 | 蓝牙 0x12/0x33/0x34 等；MQTT 仅 `fence.*`/`alarm.*`/`dev.*`/`cfg.ca.*`；WebUI 尚无 `ntrip.rev2`/`net_lost`/`pair_pol`/`spk` 入口 | **通用远程配置 `cfg.*` 仍为预留**（`docs/protocol/mqtt_fence_protocol.md:9`）；0x12 长 host(>32 B)/mount(>16 B) 回写截断与 0x33 15 B 密码限制待定；需确定开放键白名单 | — |
| 019 | 初始配置后仅授权方可改配置 | ⛔ | 按 2026-12-11 决定由 Nav App 激活码机制实现：只有已激活手机上的 App 可修改配置，未激活只能查看；固件侧另有工厂解锁（`main/modules/system/FactoryCmds.cpp:352`）与按调用方拒绝（`settings::Error::kLocked`）。原 2026-11-26 固件 SN 锁定方案 b 不再作为本需求的验收条件 | App 侧激活码实现与验收；若开放 MQTT `cfg.*`（G6），固件侧需补授权 | — |
| 020 | SingularNav App 可靠 | ⛔ | 固件侧配合项见 `docs/handoff/sw-2026-12-10/NAV-APP-requests.md` | App 侧 | — |
| 021 | 2.4.0.9 连不上 PointPerfect Flex；蜂鸣间隔/时长错；断网不恢复 | 🟡 | 蜂鸣节奏改由独立定时器（不再绑 GGA）✅；断网恢复与长断网告警见 006；NTRIP 兼容性：63 B 凭据、NTRIP Rev2 请求、chunked 响应（P1-pkg4 `8bbe19d`）；NTRIP TLS（G3） | **PointPerfect Flex 实网联调未做**（代码与文档无相关记录），需账号与 caster 参数 | NOT_RUN |
| 022 | 各台特性一致（音调、闪烁规律） | 🟡 | 固件统一节奏，ExternalSpeak 使用同一数字音型表，P2 本机单音 | 多机声学、闪烁一致性与模式联动待 HIL | NOT_RUN |

## 2. 统计

| 状态 | 数量 | REQ |
|---|---:|---|
| ✅ 已满足 | 4 | 005、009、015、017 |
| 🟡 部分满足 | 11 | 001、004、006、007、008、010、014、016、018、021、022 |
| ❌ 未开始 | 1 | 013 |
| ⛔ 非固件 | 6 | 002、003、011、012、019、020 |

（001 同时涉及硬件与外置喇叭，计入 🟡。）

2026-12-11 用户决定：REQ-019 由 Nav App 激活码满足；REQ-010/022 的多声音由 ExternalSpeak 承担，P2 本机保持单一提示音。

## 3. 待补齐固件工作项（建议顺序）

| # | 工作项 | 覆盖 REQ | 依赖/阻塞 | 状态 |
|---|---|---|---|---|
| G1 | ~~SN 锁定~~：2026-12-11 用户决定改由 Nav App 激活码机制满足 REQ-019，固件不做 | 019 | — | 取消 |
| G2 | 长断网告警：阈值、`PatternId::kNetLost`、OLED 网络告警，优先级低于围栏报警 | 006 | 默认 300 s，仅 DEV 控制台可改 | ✅ 软件已合入 integ（`4353b35`），B8 实机 PASS；是否开放手机/网页/MQTT 配置入口待定 |
| G3 | NTRIP over TLS（EC600U `QSSLOPEN` + `ca/ntrip`） | 014、021 | 自建 TLS 测试 caster（已用） | ✅ 完成（门禁 49/49，HIL T0–T8 PASS，2026-12-11）；后续 `feat/ntrip-tls-errors` 已区分 579 `tls_handshake`（门禁 49/49 PASS，HIL `NOT_RUN` 暂缓）；公网 caster 待 G8 |
| G4 | 密码套件固化与文档（MQTT/HTTPS/NTRIP 的 `QSSLCFG ciphersuite`） | 014、008 | EC600U 实测支持列表 | 未开始（源码无 ciphersuite 配置） |
| G5 | `bt pair policy [status]` 查询；仅 DEV 可用 `bt pair policy set <0x44确认 0/1> <工厂旁路 0/1>`。两项默认均为 1，保存至 `link/pair_pol`。确认模式作用于下次开窗，工厂旁路即时生效，锁定或重启后解锁失效 | 016 | 手机对照与工厂旁路补测 | 软件已合入 integ（`571f176`），双板统一 SSP 拒/接/绑定重连 B1–B4 PASS |
| G6 | MQTT `cfg.*` 通用远程配置（开放键白名单，`NOT_AUTHORIZED` 落地） | 018 | 需与服务器定开放范围，先出 ADR | 未开始 |
| G7 | 面向客户的 API 正式文档 | 008、005 | G4、G6 结论；本地围栏完整测试 | 部分 |
| G8 | PointPerfect Flex 实网联调 | 021 | 账号/挂载点；可能依赖 G3 | 未开始 |
| G9 | 外置喇叭 v2 协商、四音型映射（`kLimitsSounds = 4U`）、远程报警与断链提示；连接由喇叭侧上位机扫描发起，RTK 以配对窗口确认或白名单准入 | 001、010、022 | ADR-0027 E2 | MVP 已合入 integ（`4cd8570`、`947dff7`），B1–B5 双板实机 PASS；B6/B7 及室外仅光静默待补 |
| G10 | 补测：报警时延 ≤1 s 实测（P1-pkg4 计时已实现）、40 点满长与满槽、断电恢复、充电不开机复现 | 004、007 | 台架/外场 HIL 授权 | 计时已实现，实测未开始 |
| G11 | 网络恢复时延：测量断网→PDP→NTRIP 串流→MQTT 在线各阶段耗时，链路恢复后立即重试（不沿用旧退避），给出最坏恢复时间 | 006、021 | 恢复时间目标（暂按“数秒”≤10 s）与 D1/D2 补测 | 已合入 integ（`0987d81`），D3 `net reset` 5/5 实测 11.4–12.5 s；D1/D2 待补测，≤10 s 未验收 |
| G12 | 蓝牙音频到 Peltor 耳机可行性评估 | 013 | 可选需求 | 未开始 |

## 4. 需用户/外部确认

1. G2 断网告警是否需要手机/网页/MQTT 配置入口（现仅 DEV 控制台可改，量产只能用默认 300 s、LED 慢闪、蜂鸣关）。
2. G6 MQTT 远程配置开放哪些键（授权由 App 激活码负责）。
3. G3/G8 测试用 TLS caster 与 PointPerfect 账号。
4. G9 双板 HIL 验证四种音型、远程报警、计划和异常断链，以及喇叭上位机扫描 + RTK 开窗确认/白名单的准入流程。
5. integ 上已合入但无 HIL 报告的项：G2、G5、G9、P1-pkg4（NTRIP 63 B/Rev2/chunked、围栏时延）、boot-recovery、cfg-layout-v2（ADR-0029 迁移）、web-auth 登录；B4 电量（已在 `main`）。
6. G2 长断网告警不转发外置喇叭（`main/modules/bt_link/SpeakerV2.hpp` `encode()` 只发围栏/远程/测试三种 reason），需确认是否为预期。
7. REQ-006 恢复时间目标的具体秒数（G11 暂按 ≤10 s）。
