# N3a — 4G MQTT 链路与旧版遥测（EC600U 内置 MQTT/TLS）

状态：待实现（2026-12-01，Architect 起草）。分支 `feat/n3a-mqtt`，worktree `RTK_Main-n3a`。
上游：`docs/protocol/mqtt_fence_protocol.md` v0.1、ADR-0021 §2.8/§2.10、ADR-0018 §2.6（`Caller::kMqtt`）、
需求 `docs/requirements/P2-nextgen-customer.md` REQ-005/006/014/017。N3b（围栏 `fence.*`、`alarm.profile.*`、存储）另起任务卡。

## 1. 目标

设备在 4G 在线时，用 EC600U 内置 MQTT 栈（`AT+QMTCFG/QMTOPEN/QMTCONN/QMTSUB/QMTPUB`，TLS 经 `AT+QSSLCFG`）
连到配置的 broker，按协议 §2/§3/§6 完成：上线/遗嘱、周期遥测、旧版 `warning` 下行解码、`p2/<SN>/req` 请求应答框架（`dev.caps`、`dev.status`），
断线分级自动恢复，且不影响 NTRIP 串流。

## 2. 已定决策（用户确认 2026-12-01，实现不得改动）

| # | 决策 |
|---|---|
| D1 | 传输用 EC600U `QMT*` + `QSSLCFG`，ESP32 侧不跑 esp-mqtt/mbedTLS（协议 §10、ADR-0021 §2.8）。ADR-0025 的 `ISocketFactory` 路线已暂停，本任务不采用。 |
| D2 | 默认 TLS 1.2、端口 8883、校验服务器证书。CA 证书随固件编入（PEM），由固件通过 `AT+QFUPL` 写入模块文件系统；**不得每次开机都重写**（按大小/摘要比较，或 NVS 记录已写入摘要）。生产 CA 来源待定：用 Kconfig 选择 PEM 文件路径，仓库只放测试 CA（标注“仅测试”），PROD 构建若仍用测试 CA 须编译期警告。 |
| D3 | ClientID = 用户名 = 设备 SN；密码经 Web / 控制台写入 NVS，**任何读出路径都不回显**（同 `ntrip.pass` 的 secret 处理）。手机 0x33 Nav Thingsboard 86 B 占位块：若能从 `reference/` 或旧文档确认其字段布局，则映射到同一组设置；确认不了就保持占位，在报告中列为缺口，不得猜布局。 |
| D4 | 去掉旧版“1 分钟无下行即报警”。 |
| D5 | 遥测周期默认 5 s，范围 1–3600 s；无定位时**省略** `gga` 字段（不是发空串）。 |
| D6 | N3a 只做链路、旧版遥测/warning、上线/遗嘱、请求框架与 `dev.caps`/`dev.status`；其余 `op` 回 `code=2 UNSUPPORTED`。 |

## 3. 设置键（新增，`Registry` 为冻结头 → 本任务即 Architect 批准，需重算 `frozen.sha256` 并在报告列出）

| 键 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `mqtt.enable` | bool | false | 启用后随 4G 在线建链 |
| `mqtt.host` | text ≤ 63 | 空 | 主机名或 IP |
| `mqtt.port` | int 1–65535 | 8883 | |
| `mqtt.tls` | bool | true | false 仅供明文联调（1883），控制台/Web 应显式提示 |
| `mqtt.pass` | text ≤ 63，secret，只写 | 空 | 读回为空或掩码，遵循现有 secret 约定 |
| `mqtt.interval` | int 1–3600 s | 5 | 遥测周期 |

- 持久化、修改后重连语义参照 `ntrip.*`（配置合并去抖后断开重连）。`Caller::kMqtt` 对 `ntrip.*`、`net.*`、`mqtt.*` 一律 `locked`。
- Web 端：若配置页按 schema/caps 自动渲染则只需确认显示正确；若需前端代码，单独提交，gzip 总量 ≤ 65,536 B（当前 63,115 B）。ws-protocol 冻结：仅允许新增配置键与可选状态字段，须写进 `docs/web/ws-protocol.md` 修订说明，待 Architect 签字。

## 4. 线路行为（协议 §2/§3/§6）

- 主题：`<SN>` = 设备 SN。订阅 `v1/devices/<SN>`（QoS1）、`p2/<SN>/req`（QoS1）。遗嘱 `p2/<SN>/online` = `{"online":false}` retain QoS1；连上后立即发 `{"online":true}` retain。
- 遥测：`v1/devices/me/telemetry` QoS0，`{"gga":"$G?GGA,...","warn_status":"<0|1|2>","client_id":"<SN>"}`，`gga` 取 Q1 门控后的最新 GGA（与 NTRIP 同源：`data.gnssLatest` + `ggaAllowed()`），去掉行尾 CR/LF 并做 JSON 转义。`warn_status` 取当前报警状态的只读快照；若跨任务没有现成可读镜像，新增 DataCenter 镜像（不得在 kNet 访问 kLink 私有对象）。`fence_set_ver` 等可选字段 N3a 不发。
- 旧版下行 `{"params":{"warning":"1|2","warning_precision":"4.0"}}`：解码并发布到 DataCenter（值 + 接收时间），控制台可查。驱动报警输出需改冻结的 `core::AlarmSource`，**本任务不做**，留给 N3b/WP-FENCE，报告中写明。
- 请求：包装 `{"v":1,"id":u32,"op":"...","args":{}}`；应答发 `p2/<SN>/resp` QoS1。实现 `v` 校验、未知 op（code 2）、字段缺失（code 1）、8 条幂等缓存（重复 id 重发缓存应答）、同时只执行一个写请求（N3a 无写 op，但框架要有 BUSY 路径和测试）。取不到 `id` 的坏 JSON 丢弃并计数。
- `dev.caps`：`{"slots":0,"max_points":0,"types":0,"sounds":0,"proto":[1]}`（围栏未实现时如实报 0）。`dev.status`：`{"net":...,"fix":...,"set_ver":0,"alarm":...}`，字段取值文档化。
- 事件：连上后发 `p2/<SN>/evt` `{"v":1,"ev":"boot","set_ver":0,"fw":"<ver>"}`（每次开机首连一次）；`ev:"net"` 在 MQTT 断开 ≥ 阈值后恢复时发一次（阈值写入协议文档）。
- 单条消息上限：先查 EC600U MQTT 应用笔记与 AT 手册（注明文档名与版本）和本机模块固件（`AT+QGMR`）确认 `QMTPUB` 长度上限与接收模式（直接 URC 带载荷 vs `recv/mode` 缓存后 `AT+QMTRECV` 读取）。`AtEngine::kLineBytes = 512`，若下行载荷可能超出行缓冲，必须用缓存读取模式或分块，不得截断后当成功处理。收发缓冲静态分配，各 ≤ 1536 B，超长消息拒收并计数。

## 5. 链路与恢复（REQ-006）

- MQTT 在 `LinkFsm::configReady()` 后建链；PDP/注网恢复由 LinkFsm 负责，MQTT 层只处理 `+QMTSTAT`、`QMTOPEN/QMTCONN` 失败与超时，退避 1/2/4/8/16/32/60 s 封顶，成功后清零。
- EC600U 的 MQTT `client_idx` 与 `QIOPEN connectID` 是否共享资源以手册为准；不得占用 NTRIP 使用的 connectID 0/1。
- 同一时刻只有一条 AT 在途（`AtEngine` 队列深度 3）：遥测发布不得饿死 NTRIP 的 `QISEND`/`QIRD`；`QMTPUB` 失败只计数，不重排无界队列。关机（PW1 `kQuiesce`）时先 `QMTDISC`（或按手册的最短安全序列）再走现有 `QICLOSE → QPOWD`，总时长仍 ≤ 2 s。
- 低电/Wi-Fi 配网模式/`net.enable=false` 下行为与 NTRIP 一致：不建链，已建链则断开。（注：其中“Wi-Fi 配网模式下不建链”已由 ADR-0026 §8 替代，Wi-Fi 模式下 MQTT 与 NTRIP 一样经 4G 运行。）

## 6. 代码位置（建议，可按现有结构调整并说明）

- `components/cellular`：`MqttClient`（QMT/QSSL/QFUPL AT 序列、URC 解析、状态机，纯逻辑可主机测试）、`MqttProto`（包装编解码，复用 `components/web_proto` 的 JSON Writer 或同等现有设施，不引新依赖）。
- `main/modules/net`：在 `NetModule::poll` 中接入；URC 分发沿用 `AtEngine` 前缀分发。状态发布 DataCenter `mqttStatus`（state、lastError、connects、pubOk、pubFail、rxMsgs、rxDropped、lastPubMs）；控制台 `mqtt status`（DEV 另有 `mqtt connect|disconnect`），帮助文本中文。
- 不引入堆分配；kNet 任务栈需实测 HWM（参考 WV2 的 `-fstack-usage` 方法），报告列出。

## 7. 测试与验收

- 主机测试（normal + ASan 全过）：QMT 全流程 AT 转录（open/conn/sub/pub/recv/stat/disc）、TLS 配置序列、CA 已存在时跳过上传、`+QMTSTAT` 各码重连与退避、PDP 掉线后重建、与 NTRIP 并发（断言 NTRIP 发送不被饿死）、遥测有/无定位、JSON 转义（含引号、反斜杠、控制字符）、恶意/超长/截断载荷、幂等缓存命中与淘汰、未知 op、坏 JSON 无 id、`v≠1`、关机序列时长。
- 固件构建：`builds/N3a/`，报告 bin 大小与分区剩余、静态 RAM 增量、新常量。
- clang-format / clang-tidy 按仓库配置；文档：协议 v0.2（§1 上限、§2 主题、§6 字段、D2–D5 落定、待定项更新），ADR-0021 §2.8 修订段，README/PROGRESS 不动（合并时由 Architect 更新）。
- 报告：`docs/reports/N3a-mqtt.md`（实现、限制、未验证项、冻结文件清单与 sha 变更）。
- HIL 由 Architect 执行：测试 broker 34.150.68.236:8883（mosquitto，ACL 按 username=SN），验证上线/遗嘱、5 s 遥测、`dev.caps`/`dev.status`、重复 id、warning 下行、broker 重启后恢复、NTRIP 同时串流不退化、heap/栈。**实现方不得连接该 broker 或改动设备。**

## 8. 约束

- 遵守 `AGENTS.md`：注释中文、产物放 `builds/<name>/`、报告放 `docs/reports/`、`docs/**` 除本任务点名的协议/ADR/ws-protocol 修订外不改。
- 不改 GNSS 驱动、RTCM 仲裁语义、NTRIP 行为、NVS 既有格式、OTA、Factory。
- 只在本分支提交，不推送、不合并。
