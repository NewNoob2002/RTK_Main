# P2 客户需求缺口梳理与状态（REQ-001～REQ-022）

- 分支：`main`（PR #4～PR #46 及 `0dcd596` 均已合入，固件 `V3.1.5`），ESP-IDF v6.1.1。 VPS 测试服务记录同步至 PR #51（`main@9ba150c8`）。
- 需求来源：[P2 下一代设备客户需求](P2-nextgen-customer.md)（客户文档 2026-10-22）。本表在其 §2 基础上逐项复核，2026-12-25 同步至 PR #46（PR #46 加入网页首次配置与 `hw_rev`，P2 改为按 PN 核对，不改变各 REQ 状态；PR #43 修复配置热点的 DHCP 与信道选择，不改变各 REQ 状态；PR #41 加入独立组件开关与三产品族，P2 既有需求状态延续；PR #36～#38 增加测试用设备账户、PN 上报与启动故障隔离，不改变各 REQ 状态；此前 PR #34 按产品拆分引脚表，不改变各 REQ 状态；此前 PR #31 升版本号至 V3.1.5，PR #32 缩减镜像约 30 KB，均不改变各 REQ 状态；此前 PR #27、#29 修正电量显示与低电报警，PR #28 扩大栈与缓冲余量，均不改变各 REQ 状态；此前 PR #24 合入 SPK1–SPK3 外置喇叭状态查询 `0x45`、本地提示音与 8 MB 产测身份，不改变各 REQ 状态）。
- 状态图例：✅ 已满足（固件侧）｜🟡 部分满足｜❌ 未开始｜⛔ 非固件（硬件/App），固件仅配合。
- HIL 列：`PASS` / `部分` / `NOT_RUN`，依据为 `docs/reports/` 中的报告；没有报告的项写 `NOT_RUN`。
- 固件基线补记 PR #53（ADR-0032 第 7 项）：本地引脚覆盖和启动回退与 REQ-007 共用启动守卫。HIL 见 `docs/reports/HIL-ADR-0032-pin-override.md`，现有 REQ 状态沿用。

## 1. 总表

| REQ | 需求摘要 | 状态 | 固件现状（证据） | 剩余缺口 | HIL |
|---|---|---|---|---|---|
| 001 | 报警 ≥85 dB(A)@1 m | ✅ | 板载蜂鸣器为 GPIO13 开关（`main/board/products/P2V141.hpp`）；外置喇叭 ExternalSpeak E2 v2 协议固件已合入 `integ/v2-foundation`（ADR-0027 已实施），2026-12-14 用户已完成外置喇叭 100% 音量室外声压实测，满足 ≥85 dB(A)@1 m，且 B1–B7 双板链路/四音型/远程/断链实机通过 | — | PASS |
| 002 | 扬声器不在背面 | ⛔ | — | 结构设计 | — |
| 003 | LED 10 m 迎光可见 | ⛔ | 固件支持常亮/闪烁节奏（IND1） | 硬件选型与目视测试 | NOT_RUN |
| 004 | ≥10 围栏×40 点，double ≥7 位，设备端判断，报警 ≤1 s | ✅ | F1/F1b 10×40 本地围栏、蓝牙 0x60/0x61/0x62（ADR-0026）；`FenceModule` 同时统计确认帧时延 `alarm_lat_ms` 与首帧越界时延 `crossing_lat_ms`（含 2 帧去抖），并已修复零交集槽抢占 | 2026-12-15 室外 F1–F3 20/20 PASS（`1825L0001`，1 Hz GGA `q=4`）：`crossing_lat_ms` 487/529 ms（含 2 帧去抖）、`alarm_lat_ms` 2/13 ms，满足 ≤1 s；2026-12-18 用户确认端到端声光同步效果通过；40 点 `0x61` 度分满长导入与满 10 槽堆/栈复测在 `fix/stack-headroom` 经 OTA 复测全部 PASS（400 点最大误差 `1.42e-14°`、`link=1,088 B`、`oled=1,008 B`、堆 `min=55,412 B`，见 `docs/reports/HIL-fence-40pt-10slots.md`）。2026-12-18～19 单槽物理断电恢复 HIL：6 个注入点（`pending`/槽/`meta` 前后）`put` 与 `del` 各 6/6 全 PASS（`docs/reports/HIL-fence-powerloss.md`）；MQTT 批量切组断电 NOT_RUN | PASS |
| 005 | 空中加载/更新单个或全部围栏，API 有文档 | ✅ | MQTT `fence.put/patch/del/sync.*` 原子同步（F4+S2）、v1.1 标准主题 `p2/<SN>/req` | 平台侧适配联调；对外正式文档按 2026-12-01 决定待本地围栏完整测试后发布 | 部分 |
| 006 | 网络（RTK 改正+MQTT）数秒内自动恢复；长断网与围栏报警区分显示 | ✅ | 恢复：N1 链路恢复、NW1 交接唤醒、NW2 失败诊断、G11 恢复计时与退避重置（MQTT 封顶 30 s、串流重开唤醒退避中 MQTT）。长断网告警（G2，`4353b35`）：`main/def/NetLostConfig.hpp` 默认启用、阈值 300 s（10–3600 s）、监视 PDP/NTRIP/MQTT（位掩码），持久化于 cfg；OLED 网络类告警页 + `PatternId::kNetLost`（LED 1 s/1 s，可选每 5 s 两短声 100/100/100/100+4600 ms），优先级 1，低于围栏报警（`main/modules/indicator/IndicatorModule.cpp`、`AlarmCoordinator`） | **D2 服务端阻断 3×5/5 PASS**（仅断 caster ≤5.16 s、仅断 broker ≤4.37 s 且退避 30 s 封顶 `29.8 s`、双断 ≤11.10 s 且实证 NTRIP 重开将 29.85 s 退避 MQTT 在 4.12 s 唤醒）；**D3 `net reset` 5/5 恢复 11.4–12.5 s**（EC600U 冷复位占 ~9.7 s）；B8 实机 PASS。2026-12-15 用户判定按现有实测结果合格（双断 11.10 s、模组冷复位 11.4–12.5 s 予以接受，不再按 ≤10 s 验收）；D1 射频断接作为补充测试保留，不阻塞本项。断网告警配置入口随 G6 开放（见 §5） | PASS |
| 007 | 充电时不自动开机 | 🟡 | 充电待机模式 `BootMode::kChargeStandby`，长按才开机（`main/modules/power/PowerModule.cpp:577`、B2/B3/PW1） | 2026-12-18 HIL（`docs/reports/HIL-req007-charge-standby.md`）：C1/C3–C8/C10(1 h) PASS；C9 暴露充电待机启动被计入启动守卫（30 s 内插拔 3 次进 `safeDefaults`），已在 `fix/charge-standby-boot-guard` 修复并复测 PASS；未测 C2 低/满电、其他充电源、`usb_src=i2c` 路径、跨充满；B2 硬关断、注入类项未测 | 部分 |
| 008 | 完整 API 文档（MQTT/RPC、载荷、应答） | 🟡 | `docs/protocol/mqtt_fence_protocol.md`、`docs/protocol/mqtt/v1_1/`（schema+vectors）、CA3 扩展、交接包 `docs/handoff/sw-2026-12-14/` | 面向客户的正式版 API 文档（含 TLS/证书、错误码、版本策略）未出 | — |
| 009 | 围栏类型 1 字节，可小消息修改 | ✅ | `warn_type` + 16 项报警档案，`fence.patch` / `alarm.profile.set` | — | 部分 |
| 010 | 声+光/仅声/仅光，≥2 种声音，闪烁频率可调或常亮 | ✅ | P2 板载蜂鸣器单音，档案 mode、blink_ms、motor 可配；ExternalSpeak 按档案 sound 0–3 播放快间断、慢间断、警笛、双音；已通过 `FenceAlarmSnapshot::audible` 确保仅光/禁声围栏下外置喇叭保持静默 | —（B5 四音型双板播放 PASS；2026-12-15 `1825L0001` 室外补测仅光档案 `mode=3` 进出，P2 LED 闪烁、外置喇叭静默 PASS；多台一致性见 022） | PASS |
| 011 | 抗震 | ⛔ | — | 结构 | — |
| 012 | KlickFast 支架 | ⛔ | — | 结构 | — |
| 013 | （可选）蓝牙音频到 Peltor 耳机 | ⛔ | 2026-12-15 用户决定不考虑：报警音频改由外置喇叭 ExternalSpeak（ADR-0027）承担，P2 不实现 A2DP/HFP | — | — |
| 014 | HTTP/NTRIP/MQTT 用 TLS 1.2/1.3，校验证书，文档化密码套件 | 🟡 | MQTT over TLS 1.2 ✅（N3a，SSL ctx 2，Wi‑Fi 模式与蓝牙模式共用 EC600U 同一 MQTT 客户端，F2 仅去掉模式门控）；HTTPS 证书链探测 ✅（CA4 `HttpProbe`，SSL ctx 3，合入 `95edb0c`）；NTRIP over TLS 1.2 ✅（G3，SSL ctx 1，`ntrip.tls` 开关 + `ca/ntrip`，真机见 `docs/reports/HIL-g3-ntrip-tls.md`；579 `tls_handshake` / `link` / `tls_ca_unavailable` 与导入 CA 正常拉流已在 C4 实机 PASS）；密码套件与 TLS 1.2 边界已由 G4 实机抓包并文档化（`ADR-0021` §5 Q5：模组 `EC600UEUABR03A03M08_01.200.01.200` 仅支持至 TLS 1.2，固件强制 `sslversion=3`，保留 `ciphersuite=0xFFFF` 以兼容多类证书，实测协商 `0xC02C` `ECDHE-ECDSA-AES256-GCM-SHA384`） | HTTPS 仅探测无业务通道；模组硬件不支持 TLS 1.3 | PASS |
| 015 | CA 信任库可更新 | ✅ | CA1–CA3：`ca` 存储 + 7 步 X.509 校验、网页 `/ca*`、蓝牙 0x34、MQTT `cfg.ca.*` 两段提交与回滚；CA4 接通 `ca/http`；2026-12-18～19 补测 D4/D5/C4、`production` 只读与真实 Nav App `0x34` 均 PASS | CA3 平台联调 | PASS（CA3 16/16） |
| 016 | 仅用户显式操作后允许蓝牙配对（工厂例外） | ✅ | G5（`571f176`）：手机 0x44 默认要求设备端确认，OLED 支持按键开窗及 6 位数字比较确认，网页预约重启开窗始终要求确认，策略存 `link/pair_pol`。窗外仅白名单可配对，工厂解锁且允许旁路时免开窗、免确认。外置喇叭（`ExternalSpeak/main/Link.c` `947dff7`）采用 `ESP_BT_IO_CAP_IO` + `ESP_SPP_SEC_AUTHENTICATE`，由上位机经喇叭扫描并发起连接，在 P2 端与手机走同一 SSP 数字比较确认/拒绝路径；首次配对建绑并入白名单后，未擦除 NVS 绑定记录时开机自动重连 | — | PASS |
| 017 | 无定位时不得向 RTK 服务发送 GGA | ✅ | Q1 GGA 有效门控（`ggaGateStatus`）+ `NtripGga.hpp` 5 s 时效与内容复核 | — | PASS |
| 018 | 可编程配置 API | 🟡 | 蓝牙 0x12/0x33/0x34 等；`main` 已合入 MQTT `fence.*`/`alarm.*`/`dev.*`/`cfg.ca.*` 以及 **G6 `cfg.keys/get/set`（55 键注册表，自动附 `access::kMqtt`）、`dev.cfg` 事件与 WebUI 断网告警卡片（PR #8 `d9dfed5`，真机 G6-5 与 8/8 远端配置 HIL PASS）** | 平台侧联调；0x12 长 host(>32 B)/mount(>16 B) 回写截断与 0x33 15 B 密码限制待定 | PASS |
| 019 | 初始配置后仅授权方可改配置 | ⛔ | 按 2026-12-11 决定由 Nav App 激活码机制实现：只有已激活手机上的 App 可修改配置，未激活只能查看；固件侧另有工厂解锁（`main/modules/system/FactoryCmds.cpp:352`）与按调用方拒绝（`settings::Error::kLocked`）。原 2026-11-26 固件 SN 锁定方案 b 不再作为本需求的验收条件 | App 侧激活码实现与验收；MQTT `cfg.*`（G6）已开放，授权依赖 broker 账号/ACL，远程写只在已校验证书的 TLS 会话上接受、白名单外回 `NOT_AUTHORIZED`（§5） | — |
| 020 | SingularNav App 可靠 | ⛔ | 固件侧配合项见 `docs/reports/NAV-APP-requests.md` | App 侧 | — |
| 021 | 2.4.0.9 连不上 PointPerfect Flex；蜂鸣间隔/时长错；断网不恢复 | 🟡 | 蜂鸣节奏改由独立定时器（不再绑 GGA）✅；断网恢复与长断网告警见 006（D2/D3 PASS）；NTRIP 兼容性：63 B 凭据/64 B 拒收、NTRIP Rev2 请求头、chunked 拆帧+尾字节丢弃（C1–C3 实机 PASS）、NTRIP TLS 错误细分/正常拉流（C4 实机 PASS）与 G13 无 GGA 挂起/静默退避（PR #11 `57320b2`，室内/窗边/真实 PointPerfect 中继 HIL PASS，`docs/reports/G13-ntrip-conn.md`） | PointPerfect Flex 实网联调（G8，PR #9 `f6745e7`，`docs/tasks/G8-pointperfect-flex.md`）：账户认证、2102 TLS（导入 Amazon Root CA 1）设备直连、`NEAR-RTCM` 下发 → 4G → UM980 链路 PASS；上海不在覆盖区，经 HK 中继改写 GGA 到台北室外只达 Float；无定位反复重连计费问题已由 G13 解决。剩余：覆盖区内 RTK Fixed 验证（及降雨未测的真实 PP 复锁恢复、网页/MQTT 状态字段待定） | 部分 |
| 022 | 各台特性一致（音调、闪烁规律） | ✅ | 固件统一节奏，ExternalSpeak 使用同一数字音型表，P2 本机单音 | —（2026-12-18 用户人工多机测试 PASS） | PASS |

## 2. 统计

| 状态 | 数量 | REQ |
|---|---:|---|
| ✅ 已满足 | 10 | 001、004、005、006、009、010、015、016、017、022 |
| 🟡 部分满足 | 5 | 007、008、014、018、021 |
| ❌ 未开始 | 0 | — |
| ⛔ 非固件/不考虑 | 7 | 002、003、011、012、013、019、020 |

（2026-12-18：022 经用户人工多机一致性测试 PASS 转 ✅。2026-12-15：006 按用户判定合格转 ✅；010 仅光静默室外补测 PASS 转 ✅；013 用户决定不考虑（外置喇叭替代）转 ⛔。2026-12-14 001 经外置喇叭 100% 音量室外实测满足 ≥85 dB(A)@1 m 且双板 B1–B7 通过，转入 ✅。）

2026-12-11 用户决定：REQ-019 由 Nav App 激活码满足；REQ-010/022 的多声音由 ExternalSpeak 承担，P2 本机保持单一提示音。

## 3. 待补齐固件工作项（建议顺序）

| # | 工作项 | 覆盖 REQ | 依赖/阻塞 | 状态 |
|---|---|---|---|---|
| G1 | ~~SN 锁定~~：2026-12-11 用户决定改由 Nav App 激活码机制满足 REQ-019，固件不做 | 019 | — | 取消 |
| G2 | 长断网告警：阈值、`PatternId::kNetLost`、OLED 网络告警，优先级低于围栏报警 | 006 | 默认 300 s；控制台、网页（系统设置页断网告警卡片）与 MQTT `cfg.*`（`ind.netlost.*`）可改，手机协议无入口 | ✅ 软件已合入 integ（`4353b35`），B8 实机 PASS；网页与 MQTT 入口随 G6（PR #8 `d9dfed5`）合入；手机入口未做（§5.1 建议项，待定） |
| G3 | NTRIP over TLS（EC600U `QSSLOPEN` + `ca/ntrip`） | 014、021 | 自建 TLS 测试 caster（已用） | ✅ 完成（门禁 49/49，HIL T0–T8 PASS；`feat/ntrip-tls-errors` 579 `tls_handshake`/`link`/`tls_ca_unavailable`/有效 CA 串流已在 C4 实机 PASS，`tls_setup` 无故障夹具单列 BLOCKED）；公网 caster 待 G8 |
| G4 | 密码套件评估与文档（MQTT/HTTPS/NTRIP 的 `QSSLCFG ciphersuite`） | 014、008 | — | ✅ 完成（2026-12-17：实机 `AT+QSSLCFG=?` + 8883 `ClientHello` 抓包确认 EC600U 仅支持单套件或 `0xFFFF` 且仅至 TLS 1.2，用户决断保留 `0xFFFF` 并在 `ADR-0021` §5 Q5 文档化完整套件偏好与服务端强套件要求） |
| G5 | `bt pair policy [status]` 查询；仅 DEV 可用 `bt pair policy set <0x44确认 0/1> <工厂旁路 0/1>`。两项默认均为 1，保存至 `link/pair_pol`。确认模式作用于下次开窗，工厂旁路即时生效，锁定或重启后解锁失效 | 016 | — | ✅ 软件已合入 integ（`571f176`），双板 B1–B4 及真实手机 App（关窗拒绝/开窗 OLED 6 位码确认/工厂解锁免确认旁路）实机全 PASS |
| G6 | MQTT `cfg.*` 通用远程配置（开放键白名单、`NOT_AUTHORIZED` 与承载组两段提交）；同时补网页断网告警入口，配对策略不新增修改入口 | 018、006 | 平台侧联调 | ✅ 已合入 `main`（PR #8 `d9dfed5`，真机 G6-5 与 8/8 远端配置 HIL PASS），待平台侧联调 |
| G7 | 面向客户的 API 正式文档 | 008、005 | G4、G6 结论；本地围栏完整测试 | 部分 |
| G8 | PointPerfect Flex 实网联调 | 021 | 覆盖区内外场 | 🟡 已合入 `main`（PR #9 `f6745e7`）：2026-12-17 认证/TLS/数据链路 PASS，室外经中继达 Float；无 GGA 计费问题已由 G13 解决；剩余覆盖区内 RTK Fixed 验证 |
| G9 | 外置喇叭 v2 协商、四音型映射（`kLimitsSounds = 4U`）、远程报警与断链提示；连接由喇叭侧上位机扫描发起，RTK 以配对窗口确认或白名单准入 | 001、010、022 | ADR-0027 E2 | ✅ 台架核心闭环（`4cd8570`、`947dff7`）：B1–B7 双板实机全 PASS（含远程 MQTT `alarm.remote` 与 3 s+10 s 非计划断链），外置喇叭 100% 音量室外实测 `≥85 dB(A)@1 m` PASS；2026-12-15 室外仅光静默联调 PASS，G9 闭环 |
| G10 | 补测：报警时延 ≤1 s（✅ 2026-12-15 室外 F1–F3 20/20，`crossing_lat_ms` ≤529 ms；端到端声光同步效果 2026-12-18 用户确认通过）、40 点满长与满 10 槽（✅ 2026-12-18 `fix/stack-headroom` OTA 复测全 PASS，`link=1,088 B`/`oled=1,008 B`/堆 `min=55,412 B`，`docs/reports/HIL-fence-40pt-10slots.md`）、断电恢复（✅ 2026-12-18～12-19 单槽 6 注入点 `put` 与 `del` 各 6/6 物理断电 PASS，`docs/reports/HIL-fence-powerloss.md`）、充电不开机（2026-12-18 主体矩阵 PASS、启动守卫缺陷已随 PR #15 修复，`docs/reports/HIL-req007-charge-standby.md`；剩 C2 低/满电、其他充电源、`usb_src=i2c` 路径、跨充满） | 004、007 | 台架/外场 HIL 授权 | 时延、声光同步、40 点满 10 槽与单槽 `put`/`del` 断电恢复全 PASS；余充电不开机边界项 |
| G11 | 网络恢复时延：测量断网→PDP→NTRIP 串流→MQTT 在线各阶段耗时，链路恢复后立即重试（不沿用旧退避），给出最坏恢复时间 | 006、021 | 2026-12-15 用户判定现有恢复时间合格，D1 射频断接为补充测试 | 已合入 integ（`0987d81`），**D2 服务端阻断 3×5/5 PASS**（仅断 caster ≤5.16 s、仅断 broker ≤4.37 s + 30 s 退避封顶、双断 ≤11.10 s + NTRIP 立即唤醒退避 MQTT）、**D3 `net reset` 5/5 实测 11.4–12.5 s**；REQ-006 已验收；D1 射频断接作为补充项 |
| G12 | ~~蓝牙音频到 Peltor 耳机可行性评估~~：2026-12-15 用户决定不考虑，报警音频由外置喇叭承担 | 013 | — | 取消 |
| G13 | NTRIP 连接管理：会话内 0 字节且无有效 GGA 时挂起至有定位立即重连；有 GGA 仍静默时 30 s→300 s 退避（原任务卡已归档：`git show efd558e:RTK_main/docs/tasks/G13-ntrip-conn-mgmt.md`） | 021、017 | 网页/MQTT 状态字段待协议确认 | ✅ 已合入 `main`（PR #11 `57320b2`）：全量门禁 69/69 PASS，室内/窗边/真实 PointPerfect 中继 HIL PASS（`docs/reports/G13-ntrip-conn.md`） |

## 4. 需用户/外部确认

已决（2026-12-15～2026-12-18）：
- G2 断网告警不转发外置喇叭（`main/modules/bt_link/SpeakerV2.hpp` `encode()` 只发围栏/远程/测试三种 reason）：用户确认符合预期。
- REQ-006 恢复时间：用户判定现有实测合格，不再设 ≤10 s 验收线。
- G8 PointPerfect：用户已注册测试账户（每月 40 h 免费额度）；无有效 GGA 计费问题已于 2026-12-17 采纳方案并由 G13（PR #11 `57320b2`）落地。
- G12 / REQ-013：不考虑。
- REQ-004 端到端声光同步采集：2026-12-18 用户确认现有效果通过，不再作为阻塞项。

待确认：
1. G6：开放范围已按 §5 采纳（配对策略不新增修改，断网告警开放），已写 [ADR-0030](../adr/ADR-0030-mqtt-remote-config.md)；`cfg.keys/get/set` 协议细节待服务器同事评审。
2. G13：网页 WS / MQTT 遥测是否新增 NTRIP `wait`/`remaining_ms`/`silent_count` 状态字段待定。
3. 剩余 HIL 项：D1（需射频屏蔽箱/衰减器，室内单拔 4G 天线 67 s 仍 `csq=16–17` 未掉线）、C4 `tls_setup`（需 UFS 故障注入夹具）、充电不开机剩余项（C2 低/满电、其他充电源、`usb_src=i2c` 路径，见 `docs/reports/HIL-req007-charge-standby.md`；写槽后/`meta` 前物理断电恢复与 022 多机一致性已于 2026-12-18 PASS）、覆盖区内 PointPerfect RTK Fixed。（注：40 点满长与满 10 槽堆/栈复测已随 `fix/stack-headroom` OTA 复测 PASS；B4 低电瞬态压降误锁与误断 MQTT 已由 `d02acef` 随 PR #4 合入，无充电器板型软件复位电量倒跌已由 `fix/battery-reboot-soc` PR #6 `35ec98a` 合入；F1–F3 与 B5 仅光、C5、A5–A7 与 B3/G5 对照均已实机 PASS。）

## 5. G6 远程配置开放范围（REQ-018，2026-12-15 用户采纳，正式定义见 [ADR-0030](../adr/ADR-0030-mqtt-remote-config.md)）

依据：`components/settings/src/Registry.cpp` 在 `main`（G6 前）含 44 个注册键（均未带 `access::kMqtt`）；在 `main`（G6 PR #8 合入后）已扩展至 **55 个注册键**（新增 4 个 `ind.netlost.*` + 7 个 `spk.*`）并按 `CfgKeys.hpp` 自动为 `kRw`/`kStaged` 键附加 `access::kMqtt`。REQ-019 授权由 Nav App 激活码负责，MQTT 侧授权依赖 broker 账号/ACL（设备身份），固件只按白名单放行，白名单外回 `NOT_AUTHORIZED`。

原则：(1) 只开放客户现场运维确有需求、且改错不会让设备永久失联的键；(2) 改错会切断 MQTT 自身的键必须走与 `cfg.ca.*` 相同的两段提交 + 超时回滚（CA3 模式）；(3) 不允许任何远程操作降低 REQ-014/016/017 的安全或合规基线。

| 分类 | 键 | 对应 REQ | 说明 |
|---|---|---|---|
| 开放（直接写） | `ntrip.enable`、`ntrip.host`、`ntrip.port`、`ntrip.mount`、`ntrip.user`、`ntrip.pass`（只写，读回掩码）、`ntrip.rev2`、`ntrip.gga_interval`、`rtcm.source` | 018、021 | 远程切换 caster/挂载点（PointPerfect Flex 等）。NTRIP 断开不影响 MQTT，改错可远程改回 |
| 开放（直接写） | `gnss.rate`、`gnss.gga_gate.min_sats`、`mqtt.interval` | 004、017、018 | 定位频率影响报警时延；最小卫星数可调但门控本身不可关 |
| 开放（直接写） | 断网告警 `ind.netlost.*`（4 项，见下）、外置喇叭参数（`spk_params_t`：`volume`、`mute_s`、`delay_s`、`lost_volume`、`lost_tone`、`led`、`vibrate`） | 006、010、001 | 现场按环境调整告警与音量 |
| 开放（两段提交+回滚） | `net.apn`、`net.user`、`net.pass`、`net.auth`、`mqtt.host`、`mqtt.port`、`mqtt.user`、`mqtt.pass`、`mqtt.client_id` | 018 | 换 SIM / 迁移平台需要；新值在规定时间内连不上 broker 时自动回滚旧值 |
| 开放（双向，随服务器切换） | `ntrip.tls`（直接写）、`mqtt.tls`（两段提交） | 014、018 | 客户可能同时用 TLS 与明文服务器；切换须同单带 host/port；TLS 开启时证书校验不可关 |
| 只读（`cfg.get`） | `gnss.const.*`、`gnss.out.*`、`gnss.ppp`、`gnss.sat_track`、`gnss.gga_gate.enabled`、配对策略、`net.enable`、`mqtt.enable` | — | 远程诊断用 |
| 不开放 | `bt.wl.add/del`、`bt.pair_next`、`factory.sn`、`phone.*`、配对策略写入（任何入口都不新增）、`gnss.gga_gate.enabled` 写入、`net.enable`/`mqtt.enable` 写 0 | 016、017、019 | 远程开放配对违反 REQ-016"须本机显式操作"；关闭 GGA 门控违反 REQ-017；关 4G/MQTT 等于远程把设备踢下线 |

附带说明：REQ-014 要求具备 TLS 并校验证书，不禁止明文服务器，因此不限制 TLS 降级（2026-12-15 用户指出）。`mqtt.tls` 保持 `kStandardAll`，`ntrip.tls` 由 `kLocalOnly` 放开。安全边界改为：远程**写**只在已校验证书的 TLS 会话上接受，明文会话仅可读。

### 5.1 断网告警（`main/def/NetLostConfig.hpp` `NetLostConfig`，NVS `kNetLostKey`）

| 参数 | 类型/范围 | 默认 | 建议入口 |
|---|---|---|---|
| `enable` | bool | 1 | 网页、手机、MQTT |
| `thresholdS` | 10–3600 s | 300 | 网页、手机、MQTT |
| `beep` | bool（每 5 s 两短声） | 0 | 网页、手机、MQTT |
| `monitorMask` | 1–7，bit0 PDP / bit1 NTRIP / bit2 MQTT | 7 | 网页、手机（三个勾选框）；MQTT 可写但至少保留 1 位（`valid()` 已约束） |

LED 节奏（1 s/1 s）、蜂鸣节奏与优先级（1，低于围栏）固定不开放，保证 REQ-022 各台一致。

### 5.2 配对策略（`main/def/PairPolicy.hpp` `PairPolicy`，NVS `link/pair_pol`）

2026-12-15 用户决定：**不新增配对策略的修改入口**。`phone0x44Confirm`（默认 1）与 `factoryBypass`（默认 1）保持现状，仅 DEV 控制台 `bt pair policy set` 可改；网页、手机、MQTT 均不可写，MQTT `cfg.get` 只读返回供诊断。不新增配对窗口默认时长参数。
