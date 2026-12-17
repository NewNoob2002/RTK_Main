# 任务卡 G8 — PointPerfect Flex 实网联调（REQ-021）

分支：`feat/g8-pointperfect`。账户：用户 2026-12-15 注册的测试账户（每月 40 h 免费额度，按连接时长计费，每次测试控制时长）。

## 0. 已知服务参数（2026-12-17 实测 + 公开资料）

| 项 | 值 |
| --- | --- |
| 主机 | `ppntrip.services.u-blox.com`（27 字符，设备上限 63） |
| 端口 | 2101 明文；2102 TLS（TLS 1.2，`ECDHE-RSA-AES128-GCM-SHA256`） |
| TLS 证书链 | `*.services.u-blox.com` ← Amazon RSA 2048 M04 ← **Amazon Root CA 1**（RSA 2048）← Starfield Services Root G2 |
| 挂载点 | 第三方接收机用 `NEAR-RTCM`（RTCM 3.3 OSR，按 GGA 选最近数据源）；`*-SPARTN*` 只适用 u-blox 接收机 |
| GGA | 65 s 内收不到 GGA 即断开；设备默认 10 s（1–60 s 可配），无有效定位不上报 GGA 时会被断开 |
| 源表 | `GLOBAL-SPARTN-MGA`（17 字符）超过设备源表缓存 16 B 被跳过，不影响 RTCM 使用 |

凭据长度需用真实账户确认：超过 16 字符时手机 0x12 无法下发，只能经 Web/控制台/MQTT `cfg.set` 设置（与 N3c MQTT 密码同类问题）。

## G8-1 PC 端探测（无需上板）

```sh
export PP_NTRIP_USER=... PP_NTRIP_PASS=...   # 不要写进仓库或命令行参数
python3 tools/hil/ntrip_probe.py --sourcetable
python3 tools/hil/ntrip_probe.py --lat <测试地纬度> --lon <经度> --duration 90 --json-out /tmp/g8-plain.json
python3 tools/hil/ntrip_probe.py --tls --lat <纬度> --lon <经度> --duration 90 --json-out /tmp/g8-tls.json
python3 tools/hil/ntrip_probe.py --tls --rev2 --lat <纬度> --lon <经度> --duration 60
```

通过条件：200 应答、90 s 内不被断开、CRC 错误 0、出现 MSM（1071–1137）与 1005/1006；记录报文类型/周期、参考站距离（判断所在地是否在覆盖区）、平均码率。

## G8-2 上板联调（需用户授权上板与室外）

1. 把 Amazon Root CA 1 导入 `ca/ntrip`（Web CA 页或控制台），确认状态 `valid`。
2. 经 Web 设置 `ntrip.host/port/mount/user/pass/tls`；分别验证 2101 明文与 2102 TLS。
3. 室外有星：确认 NTRIP `streaming`、CM680 收到并使用 RTCM，达到 RTK Fixed，记录首次固定时间与 10 min 内固定率。
4. 断网恢复：拔天线/飞行模式后恢复，确认自动重连（G11 路径）。
5. 无定位/GGA 门控：室内无星时确认 65 s 被 caster 断开后的错误码与重连退避合理，不刷屏、不耗尽额度。
6. 手机 0x12 入口：凭据 ≤16 字符时用 SingularNav 设置一次并确认可用；>16 字符时记录为 App 限制。

## 结果

### G8-1（2026-12-17，PC 探测，`NEAR-RTCM`，Rev1）

- 凭据：用户名 12 字符、密码 10 字符，均 ≤16，手机 0x12 可下发。
- 认证：2101 明文与 2102 TLS 均返回 `ICY 200 OK`；TLS 1.2 `ECDHE-RSA-AES128-GCM-SHA256`，系统根证书校验通过。
- 覆盖（GGA 位置 → 结果）：汉诺威 PASS（参考站 ID 1599，距 15.5 km）；首尔 PASS（11.1 km）；台北 PASS（14.9 km）；**上海 FAIL**（认证成功但 0 字节，65.2 s 被 caster 断开，与 GGA 超时一致，判为不在覆盖区）；香港 FAIL（20 s 内 0 字节）；东京 20 s 内 0 字节（时长偏短，未定论）。
- 报文（汉诺威/首尔/台北一致）：`1005`、`1032`、`1033`、`1074`、`1084`、`1094`、`1124`、`1230`，均 1 Hz；码率约 0.96–1.15 KB/s；首帧在发 GGA 后约 0.3 s；CRC 错误 0。`1032`（物理参考站位置）是 VRS/OSR 网络特有的报文，接收机（本台架为 UM980）是否忽略或支持需上板确认。
- 结论：账户、协议、TLS 均正常；**上海不在 PointPerfect Flex 覆盖内**，在上海上板只能验证认证/TLS/GGA 上报/被断后的重连，验证不了 RTK 固定。

### G8-2a 室内数据链路（2026-12-17，P2 v1.41 SN 1825L0001，V3.1.4，GNSS UM980 R4.10Build12860，4G 上海出口）

中继：`tools/hil/ntrip_gga_relay.py` 部署在 HK VM `34.150.68.236:2103`（GCP 防火墙已放行 tcp:2103/18080），上游 `ppntrip.services.u-blox.com:2102` TLS，GGA 改写为台北（25.03, 121.56），认证头透传、VM 不存凭据。

- 设备经 4G 连中继：`NEAR-RTCM` 认证 `ICY 200 OK`，设备状态 `streaming`。
- 室内无定位时设备**不上报 GGA**（`main/modules/net/NtripGga.hpp`：定位无效或超过 5 s 不发），PointPerfect 无 GGA 不下发；中继 `--inject-gga 5` 代发后开始下发（每秒 8 帧，中继侧 CRC 错误 0）。
- 设备侧 30 s 采样：NTRIP 收 25,278 B（约 0.84 KB/s），`pipe_uart` 写入 UM980 同量增长，`pending=0`、`write_err=0`、`discarded` 不变；`rtcm.source` 自动切到 `ntrip`。
- 结论：PointPerfect → 4G → 设备 → UM980 串口链路 PASS。
- 观察：无定位时设备反复连上→约 30 s 无数据断开→重连，PointPerfect 按连接时长计费，室内长期开机会持续消耗额度（待评估是否需在无有效 GGA 时暂停连接）。
- 测后已恢复设备原配置（`34.150.68.236:2101` / `Office` / 无凭据），中继保持运行但关闭 GGA 代发。

未测：室外有定位时设备自发 GGA 经改写、UM980 对 `1032`/`1033` 与 685 km 远参考站数据的处理（预期拿不到 RTK 固定，只看是否报错/拒收）；覆盖区内 RTK 固定率；设备直连 2102 TLS（需导入 Amazon Root CA 1）。

### G8-2b 设备直连 2102 TLS（2026-12-17，同一台架，室内）

- CA：Amazon Root CA 1（`/etc/ssl/certs/Amazon_Root_CA_1.pem`，1188 B，sha256 `2c43952e…54f05bd1`，到期 2038-01-17）经 fence-test CA3（MQTT `cfg.ca.set` 分片）写入 `ca/ntrip`，控制台 `ca info ntrip` 为 `valid`。
- 配置 `ppntrip.services.u-blox.com:2102`、`ntrip.tls=1`、`NEAR-RTCM` 与账户凭据后：EC600U TLS 握手 + 证书校验 + 认证通过，`requesting→streaming`。
- 室内无定位不发 GGA，caster 不下发；设备 30 s 无数据判 `timeout`，约 6 s 后重连再次 `streaming`，循环。
- 观察：连续改 6 项配置后出现一次 `link` 错误（含 `stale_qiopen_result_dropped code=567`），之后约 60 s 才重新进入 `requesting`，原因未查（疑为改配置期间连续重连触发退避或 QIOPEN 残留）。
- 结论：设备直连 PointPerfect TLS（握手、证书校验、认证）PASS；有 GGA 后的数据下发在室内无法验证。
- 测后已恢复原配置（`34.150.68.236:2101` 明文 / `Office` / 无凭据）；`ca/ntrip` 保留 Amazon Root CA 1（原为空槽，明文连接不使用它）。

### 附带发现：MQTT `cfg.*` 无应答（2026-12-17，SN 1825L0001，V3.1.4，HK broker 明文 1883）

- 现象：fence-test 经 `p2/1825L0001/req` 下发 `cfg.get`（`{"keys":["ntrip.host",…]}` 与最小 `{"keys":["ntrip.port"]}`）、`cfg.keys`，QoS 1，各重发 3 次（如 id 2045），40 s 内均无 `resp`；同一时段 `dev.status`、`dev.caps`、`cfg.ca.get`/`cfg.ca.set` 正常应答，telemetry 每 5 s 正常上报。
- `dev.caps` 宣告了 `cfg.keys`/`cfg.get`/`cfg.set` ver 1。
- 设备串口在下发期间无任何 MQTT/cfg 相关日志（仅 NTRIP 重连日志）。
- 按 ADR-0030，明文会话下读操作应允许、写操作应回 `7 NOT_AUTHORIZED`；即使拒绝也应回错误码，静默不回违反协议。
- 待查：`main/modules/net/MqttProto.cpp` 中 `isCfg`/`cfgPortReady`（:299/:305）与 `Requests::response` 的 cfg 缓存路径（:2134 起），以及 `cfgPort()` 是否在本构建中注入（`main/modules/net/MqttCfgPort.cpp:93`）。

### G8-2c 室外设备自发 GGA（2026-12-17 15:55–16:00，上海室外开阔处，经 HK 中继改写到台北）

- 设备有定位后自发 GGA：首条 15:55:30（`$GNGGA,…,3111.94681446,N,12115.89102057,E,1,07,2.9,…`），中继改写为台北后上送；约 1 条/秒（`ntrip.gga_interval=1`），`inj=0`（无代发）。
- 下行：约 5 min 持续收流，约 0.76 KB/s，中继侧 CRC 错误 0。
- MQTT 遥测 `fix`：`dgps` → `float`，`net_rtk=1`；未达到 `fixed`（参考站在约 685 km 外，符合预期）。UM980 接受 `1005/1032/1033/MSM4/1230` 混合流并用于差分解算，未见拒收迹象（未取 UM980 内部日志）。
- 16:00:37 上游关闭后重连（`s17`/`s18`，期间设备 4G 出口 IP 由 `61.171.202.191` 变为 `61.171.227.231`），之后 `gga=0`、`fix=none`：与用户回到室内失去定位时间吻合，判为无 GGA 被 caster 断开，非链路故障（未逐秒核对）。
- 结论：设备自发 GGA → PointPerfect 下发 → UM980 差分解算（DGPS/Float）链路 PASS；RTK 固定需在覆盖区内验证。
- 恢复：16:02 停掉 VM 中继止住室内重连耗额度；16:03 串口恢复设备原配置（`34.150.68.236:2101` / `Office` / 无凭据），已回到 `streaming`。

### 附带发现结论（2026-12-17 16:05–16:15）

- **MQTT cfg.* 无应答 → 根因在服务端，设备正常**：broker 侧 `mosquitto_sub` 抓包确认设备对每次 `cfg.get`（id 2071）约 1 s 内回 `code 0`（`{"values":{"ntrip.port":2101},"cfg_rev":92}`），`mqtt` 计数 `rx_dropped=0`。fence-test 容器日志每条都报 `处理 p2/1825L0001/resp 失败: 未知 Schema 定义 …/operations.json#/definitions/cfg.get.response`：`protocol/schemas.ts` 从未加载 `cfg/cfg.json`，`checkResponse` 抛异常，被 `manager.handleMessage` 的 catch 吞掉，请求重发 3 次后误报“无应答”。修复在分支 `fix/fence-cfg-schema`（`e4959fd`，基于 main）：加载 cfg.json、cfg.* 映射到 `keys/get/set_response`、Schema 缺失降级为 schema_errors 而非丢应答；新增 `protocol/test/cfg.test.ts`（26 例），全量 319/319 PASS、typecheck PASS。16:40 已部署到 VM（补齐缺失的 `RTK_main/docs/protocol/mqtt/cfg/`，重建 `fence-svc` 镜像；原文件备份在 `/home/gtc/rtk-fence-srv/.bak-cfgfix-20261217`），`cfg.get`/`cfg.keys` 首次即得应答（attempts 1，schema_errors 空）。上节「待查 MqttProto」作废。
- **连续改配置后 link 错误 + 约 60 s 重连：未复现**。串口连续下发 6 项 `config set`（明文 2101 → TLS 2102，以及反向恢复）各一次：每项触发一次重连（`requesting->idle->connecting`），出现一次 `stale_qiopen_result_dropped code=567`（改 tls 时上一槽迟到的 QIOPEN/QSSLOPEN 结果，FSM 标 `closeFirst` 后正常重开），最后一项下发后约 4 s / 1.5 s 进入 `streaming`，无 `error=link`、无长退避。首次出现的 60 s 当时未保存日志，无法定位；L1 连接退避为 2→4→…→60 s（`Policy.hpp:38`），推测当时连续多次 open 失败累加了 `fails`。复现时需保存完整串口日志。
- 观察：TLS 2102 室内无 GGA 时“streaming 30 s → app_retry timeout → 约 4–6 s 重连”循环稳定，每次都重新计费；与 G8-2a 记录一致，仍待决定是否在无有效 GGA 时暂停连接。
- 设备配置已于 16:15 恢复：`34.150.68.236:2101` / `Office` / 无凭据，`streaming`。

## 收尾（2026-12-17 17:00）

| 步骤 | 结果 | 依据 |
| --- | --- | --- |
| G8-1 PC 探测（明文/TLS、覆盖） | PASS（上海不在覆盖区） | 上文 G8-1 |
| G8-2 ① Amazon Root CA 1 导入 `ca/ntrip` | PASS | G8-2b |
| G8-2 ② 2101 明文 / 2102 TLS | PASS（经中继明文；设备直连 TLS 握手+证书校验+认证） | G8-2a、G8-2b |
| G8-2 ③ 室外 RTK 固定 | 部分：自发 GGA→下发→UM980 解算到 Float；Fixed 需在覆盖区（参考站 ≤ 约 50 km）验证 | G8-2c |
| G8-2 ④ 断网恢复 | NOT_RUN（本卡未单独做；G11 D2/D3 已覆盖通用路径） | — |
| G8-2 ⑤ 无 GGA 门控与重连 | PASS（不发 GGA；被断后 4–6 s 重连，无刷屏）；计费问题见下 | G8-2a、G8-2b |
| G8-2 ⑥ 手机 0x12 下发凭据 | NOT_RUN（凭据 12/10 字符均 ≤16，长度上可下发；未在 App 实操） | G8-1 |

环境现状：

- 设备 `1825L0001` 已恢复 `34.150.68.236:2101` / `Office` / 无凭据；`ca/ntrip` 保留 Amazon Root CA 1。
- HK VM：GGA 改写中继已停（脚本留在 `/home/rtk-mqtt-test/g8/`，2103/18080 无监听；GCP 防火墙对 tcp:2103/18080 的放行规则按用户 2026-12-17 决定保留，供后续其他服务使用）；fence-test 已部署 `fix/fence-cfg-schema`（`e4959fd`）并经核对与分支一致。
- `fix/fence-cfg-schema`：2026-12-17 17:01 复跑 `npm test` 319/319、`typecheck` PASS，待提 PR 合入 `main`。

遗留（不阻塞本卡收尾）：

1. **无有效 GGA 时是否暂停 NTRIP 连接**（待用户决定）：PointPerfect 按连接时长计费，当前室内无定位时“连上→30 s 无数据→重连”循环会持续计费。可选方案：无有效 GGA 时不发起连接/连上后 N 秒仍无 GGA 则断开并按退避等待定位；需同时兼顾不需要 GGA 的普通 caster（如自建 `Office` 挂载点）。
2. 覆盖区内（欧洲/韩国/台湾等）RTK Fixed 首次固定时间与 10 min 固定率。
3. 连续改配置后约 60 s 才重连的一次现象未复现；再出现时保存完整串口日志。
