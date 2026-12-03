# RTK ↔ 服务器 MQTT 围栏协议 v1.0

状态 **已冻结（S0 v1.0，2026-12-03）**。已经 Codex（`gpt-6.2-sol`）与 Architect 交叉审批并经用户批准冻结。本文定义设备、测试服务器和公司平台共用的线路协议。当前 `main` 上的 N3a/N3b/F2 固件提供 `dev.caps`、`dev.status` 和旧版 `warning`；F1/F1b 提供本地围栏存储与蓝牙入口。围栏、档案、新版事件和完整能力协商的 MQTT 侧由 F4 实现。上游为 [WP-FENCE-SRV](../tasks/WP-FENCE-SRV.md) 和 [ADR-0026](../adr/ADR-0026-fence-store-multi-writer.md)。

## 1. 兼容与扩展

1. `v` 是信封主版本，v1.0 发送整数 `1`。同一主版本只能增加可选字段，接收端须忽略未知字段，包括嵌套对象中的未知字段。删改必填字段、改变既有语义、改变二进制记录布局等破坏性变更须升主版本。
2. `dev.caps.data.proto` 列出设备支持的信封主版本。`ops` 列出操作名及其修订版 `ver`，每个名字只出现一次，v1.0 注册的操作修订版均为 `1`。同一信封主版本内的操作修订须向后兼容。服务器每次建立设备会话先查 caps，仅在双方支持的主版本、操作及修订版范围内工作，容量、包大小和在途数一律按 caps 判定。
3. 操作以点分域名注册，段内用小写字母、数字或下划线，以字母起始。已注册域为 `dev.*`、`fence.*`（含 `fence.sync.*`）、`alarm.*`。预留 `cfg.*`、`ota.*`、`log.*`。未知操作回 `2 UNSUPPORTED`。
4. 结果码按 0–31 通用、32–63 围栏、64–95 报警／配置、96 起预留。程序按 `code` 分支，`msg` 仅供人读。未知非零码按失败处理，不自动重试。
5. MQTT 主题保持稳定，版本位于信封内。旧主题的方向、能力和退役条件见 §2.3。
6. 单包上限按 caps 双向执行。分页用从零开始的 `page` 和页数 `pages`，v1 仅 `fence.get` 可分页。具体字节布局和跨页一致性见 §6。
7. 服务器为每个 SN 持久化递增分配请求 ID，重试使用原 ID，设备缓存最近 8 个终态应答。超时 10 秒，最多重发 3 次。超时和重连处理见 §3。
8. 绝对时间用 Unix 毫秒 UTC。请求可带 `ts`，来源和信任规则见 §8。持续时长另用带 `_ms` 后缀的字段。

## 2. 传输

### 2.1 MQTT 与 TLS

- 设备经 EC600U 的 MQTT 3.1.1/TLS 栈建链。测试 broker 为 `34.150.68.236:8883`（WP-FENCE-SRV VPS，mosquitto 2.0.18），直接用 IP 和自签信任链。生产 broker 地址、信任链和凭证由部署方配置。
- TLS 1.2，验证信任链、连接地址和证书有效期。IP 直连的服务器证书必须同时提供 `DNS:<IP 字符串>`、`IP:<IP>` 两种 SAN，且 `keyUsage=critical,digitalSignature`。若用域名，则提供匹配的 `DNS:<主机名>` SAN。配置 `extendedKeyUsage` 时应包含 `serverAuth`。
- [N3a HIL](../reports/N3a-HIL.md) 在 EC600UEUABR03A03M08_01.200.01.200 上观察到仅有 IP SAN、无 keyUsage 的证书被拒绝（`+QMTOPEN` 结果 5）。同时补 DNS SAN 和 digitalSignature 后通过。两项未隔离验证，dNSName 匹配行为仍是推断。
- CA PEM 随设备固件或经受信的设备配置流程下发，由固件上传到模块 UFS。已有相同 CA 按内容标识复用。测试和生产信任锚独立，私钥留在部署侧。1883 明文只用于隔离调试。
- 设备 ClientID 和 MQTT 用户名均等于已登记 SN。SN 必须是非空单一主题段，不能含 `/`、`+`、`#`、NUL。设备口令由本地配置写入 NVS，查询仅报告是否设置。服务器账号采用单独用户名和唯一 ClientID。
- v1 设备和服务器均用 Clean Session，CONNECT Keep Alive 为 60 秒。设备注册保留遗嘱 `{"online":false}`。设备完成订阅后发布保留的 `{"online":true}`，正常关闭时先发保留的离线状态再断开。服务器重连后重订阅。保留在线态是探测提示，业务可用性以同会话 `dev.caps` 可达为准。

### 2.2 主题与 ACL

| 主题 | 发布 → 订阅 | QoS | retain |
| --- | --- | ---: | --- |
| `p2/<SN>/req` | 服务器 → 设备 | 1 | 否 |
| `p2/<SN>/resp` | 设备 → 服务器 | 1 | 否 |
| `p2/<SN>/evt` | 设备 → 服务器 | 1 | 否 |
| `p2/<SN>/online` | 设备／遗嘱 → 服务器 | 1 | 是 |
| `v1/devices/me/telemetry` | 设备 → 服务器 | 0 | 否 |
| `v1/devices/<SN>` | 服务器 → 设备 | 1 | 否 |

Mosquitto ACL 模板，`%u` 是已认证用户名。示例给设备只读自己的请求主题、只写自己的上行主题。服务器账号在 `p2/+/#` 可读写，应用按表中的方向访问。

```text
pattern read p2/%u/req
pattern write p2/%u/resp
pattern write p2/%u/evt
pattern write p2/%u/online
pattern read v1/devices/%u
pattern write v1/devices/me/telemetry

user fence-server
topic readwrite p2/+/#
topic read v1/devices/me/telemetry
topic write v1/devices/+
```

Mosquitto 的 `pattern` 也匹配服务器账号，生产配置须让设备和服务器身份空间互斥，预留 `me` 和服务账号名。兼容主题的授权只在启用兼容时设置，并核查服务器的旧版下行权限。平台发布请求时必须设置 `retain=false`，且部署侧／broker 须禁止或清理 `p2/+/req` 上的保留消息（EC600U `+QMTRECV` 接口不向固件透传 MQTT `RETAIN` 标志；若未来传输层提供该标志，设备亦应丢弃 retained 请求）。

### 2.3 兼容阶段

- 旧版遥测对平台只读，旧版 `warning` 对平台只写。它们没有 v1 信封和应答。旧版格式见 §7，N3b 的在线报警语义维持原约定。
- N3a 旧 `dev.caps` 回复形如 `{"slots":0,"max_points":0,"types":0,"sounds":0,"proto":[1]}`，缺少 `ops`、`limits`、`fw`。服务器据此识别仅提供 N3a 基础查询的设备，继续收兼容遥测，关闭围栏和档案远程操作。旧 `ev:"boot"` 和 `ev:"net"` 可作为诊断提示。新设备发 `evt` 格式。
- v1.0 保留旧主题以完成存量迁移。部署方确认旧平台和设备都完成迁移后，才能对该部署撤销旧主题权限。全局退役日期待双方另行确定，变更须在版本历史中公布。

### 2.4 包长

包长是**整个 MQTT payload 的 UTF-8 字节数**，含 JSON 信封和 base64，边界不计 MQTT 报头和主题。服务器按 `limits.max_down_bytes` 验证实际序列化后的请求，超过时本地拒绝。设备按 `limits.max_up_bytes` 发送，服务器按该值接收。设备若有完整、唯一且可信的请求 ID，可对超包回 `10`，否则丢弃计数。禁止截断后处理。

**`limits.max_down_bytes` 按设备 caps 下发，1500 B 为已获模组实测支持的 F4 候选值。** 当前 `main` 固件基线仍为 200 B 下行、1024 B 上行（受 `AtEngine::kLineBytes=512` 与 `MqttProto::kRxBytes=200` 约束）。[F1F2-HIL §2.4](../reports/F1F2-HIL.md) 已在 VPS 上验证 EC600U 模组端可稳定接收 512／1024／1500 B 下行并触发 `+QMTRECV`（全程零断链，当前固件将超长 3 条计入 `rx_dropped`）。F4 须在实现流式 HEX 解析绕开 512 B 行上限后，完成 512／1024／1500 B 完整字节往返与峰值 RAM 验收，再据此宣告实际 `max_down_bytes`。40 点记录本身 664 B，base64 为 888 字节，发送 `fence.put` 还要计入信封。空间不足时返回平台本地错误。v1 没有分段写入。

## 3. 信封、重试与结果码

```json
{"v":1,"id":1000,"op":"dev.caps","args":{},"ts":1796173200000}
{"v":1,"id":1000,"code":0,"msg":"ok","data":{"fw":"1.2.3","proto":[1],"ops":[{"op":"dev.caps","ver":1},{"op":"dev.status","ver":1}],"limits":{"max_down_bytes":200,"max_up_bytes":1024,"slots":0,"max_points":0,"types":0,"max_inflight":1}}}
```

- 请求必含 `v/id/op/args`，应答必含 `v/id/code/msg/data`。空 `args` 或 `data` 用 `{}`。服务器按主题 SN 和 `id` 找到请求操作，再按对应的成功应答 Schema 解释 `data`。
- 线路采用 UTF-8 JSON，无 BOM。对象重复键拒绝（包含转义后等价的键）。所有整数用十进制 JSON 整数，禁止引号包装、指数和小数写法，`id` 和 CRC 为无符号 32 位。绝对时间为 0 至 `2^53−1` 的整数。Schema 检查解析后的值，词法和状态约束由实现检查。
- 不支持的 `v` 或 `op` 在信封可解析时回 `2`，应答使用设备支持的信封版本（v1 设备用 `1`）。坏请求若能可靠提取唯一合法 `id`，回 `1`，否则丢弃并计数。缺失或类型错误回 `1`，已识别数值字段越界回 `3`；下文已指定的业务码优先用于相应业务条件。
- 一个 SN 同时只有一个服务器写入所有者。每设备未结请求数不得超过其 `limits.max_inflight`。P2 的 caps 示例为 `max_inflight:1`。服务器含跨进程恢复都须保持每设备的 ID 序列。达到 `4294967295` 后可回到 0，回绕前要确保无旧请求在途且新发送 ID 不与设备最近 8 个缓存项重叠。
- 设备在 RAM 中按完成顺序保留最近 8 个 ID 的终态应答（成功和错误），跨 MQTT 重连保留，重启或 SN 变更清空。所有写操作（`fence.put`/`patch`/`del`/`fence.sync.*`/`alarm.profile.set`）、错误/冲突应答与小载荷只读操作（`dev.caps`/`dev.status`/`fence.list`/`alarm.profile.get`）均在 8 项窗口内精确重放原应答；大载荷只读操作 `fence.get` 在 RAM 中保证为最近至少 `max_inflight`（≥ 1）条已完成的 `fence.get` 精确重放原应答（满足在途重试）；若 8 项窗口内更早的 `fence.get` ID 因新 `fence.get` 淘汰了其载荷缓存，则目标槽版本未变时按存储重建同页应答，目标槽已变更时按当前状态重新求值（如 `if_ver` 不符回 `9`，或返回当前快照）。同一 ID 仍在执行时只执行一次，重复到达无需单独回复。被缓存的失败也是终态，重新发起业务操作需用新 ID。写入由存储任务串行执行，本地写入可使服务器前提失效。
- 在同一在线会话内，应答超时每 10 秒用**同 ID、同负载**重发，最多 3 次（原发送加重发共 4 次，最迟 40 秒判定未确认）。并发时，只有能保证该请求之后至多有 7 个其他 ID 的应答进入缓存，才可按原 ID 重试。收到有匹配 ID 的终态应答即停止。掉线、缓存可能已淘汰或重试用尽时，已发出的写入标为结果未知，先重新对账，禁止盲目重放。设备可能已提交但应答丢失。尚未发布的离线草稿走 §6.3 的排队流程。读取可在对账时以新 ID 重发。
- MQTT PUBACK 只确认传输，应用提交以 `resp` 为准，或在应答缺失后读取状态确认。跨重启的抗重复依靠持久化版本前提和事务生命周期。

| code | 名称 | 含义 |
| ---: | --- | --- |
| 0 | OK | 成功 |
| 1 | BAD_REQUEST | 信封、必填项、类型、编码或字段组合错误 |
| 2 | UNSUPPORTED | 版本、操作或未协商的功能不支持 |
| 3 | OUT_OF_RANGE | 数值超协议范围或当前 caps |
| 4 | CRC_MISMATCH | 记录 CRC32 不符 |
| 5 | BUSY | 在途或暂存资源已占用 |
| 6 | STORAGE_FAIL | 存储读写失败，按 §5 的恢复规则处理 |
| 7 | NOT_AUTHORIZED | 已认证的请求被设备操作策略拒绝 |
| 8 | TXN_INVALID | 事务缺失、已过期、已结束或所属会话不符 |
| 9 | VERSION_CONFLICT | 乐观并发前提失效 |
| 10 | PAYLOAD_TOO_LARGE | 单包超方向上限，或支持的读响应无法装入 |
| 32 | NOT_FOUND | 目标槽为空 |
| 33 | DUPLICATE_NAME | 规范化名称与另一槽重复 |
| 34 | REVISION_EXHAUSTED | 版本已达 u32 上限，继续写入会溢出 |
| 35 | TXN_COUNT_MISMATCH | 暂存唯一槽数与 `begin.count` 不符 |

未列出的码保留。一般错误 `data={}`。冲突应答携带当前版本，单槽操作（含暂存 put、分页读）用 `{slot,ver,set_ver}`，批量 begin／commit 用 `{set_ver}`，档案用 `{profile_rev}`。服务器随后拉取对应最新数据再比较。

## 4. 数据模型

### 4.1 围栏记录与 Nav 0x61

F1/F1b 参照点为 `main@95993ff` 的 `FenceStore.cpp`、`FenceWire.cpp` 和 `FenceGeo.cpp`。每条**存储记录**长 `24 + 16 × N` 字节。线格式允许 3–255 点，即 72–4104 B，base64 最长 5472 字节。当前 P2 最多 40 点，即 664 B。槽号、版本、来源和 CRC 均为外部元数据。

| 字节偏移（含两端） | 字节数 | 编码 | JSON 视图 |
| --- | ---: | --- | --- |
| 0–15 | 16 | 非空 UTF-8 名称，≤16 字节，剩余填零，可占满 16 字节。逐字节比较，不作 Unicode 规范化 | `name` |
| 16 | 1 | u8，0 关闭，1 启用 | `enable` |
| 17 | 1 | u8，LED 0/1 | `led_warn` |
| 18 | 1 | u8，蜂鸣 0/1 | `beep_warn` |
| 19 | 1 | u8，振动 0/1 | `motor_warn` |
| 20 | 1 | u8，1 区域内报警，2 区域外报警 | `warn_type` |
| 21 | 1 | u8，线格式点数 3–255，设备限额见 `caps.limits.max_points` | `points.length` |
| 22 | 1 | u8，线格式档案类型 0–255，0 为默认类型，设备限额见 `caps.limits.types` | `type` |
| 23 | 1 | u8，保留，发送和接收均要求 0 | — |
| `24+16n`–`31+16n` | 8 | 纬度，IEEE-754 binary64 小端，有限，−90 至 90 | `points[n].lat` |
| `32+16n`–`39+16n` | 8 | 经度，IEEE-754 binary64 小端，有限，−180 至 180 | `points[n].lon` |

`n` 从 0 到 `N−1`。坐标为 WGS-84 十进制度，保持双精度位。几何判定闭合边隐含在末点至首点之间。MQTT 发送端应规范化并去除末尾重复首点。相同的定义按 F1 的 `1e−7` 度量化比较（半值远离零取整）。接收端拒绝不规范的尾随闭合点、尾部填充及非法名称。F1b 的蓝牙度分转换、闭合点修剪和保留字节容错均在旧 Nav 入口完成；设备在宣告 `fence.get` 前须确保已持久化槽记录已循环去除全部尾随重复首点（如旧导入残留多于一个重复闭合点时在迁移阶段规范化并推进版本与 CRC），使 `fence.get` 读回恒符合本节规范。采用局部 ENU 平面判定的 v1 设备（如 P2，`FenceGeo::crossesMeridian`）不支持经度跨度超过 180°（跨 ±180° 经线）的多边形（判定返回不可判定／不触发报警），面向该类设备的平台应避免下发跨日界线围栏。

Nav `0x61` 与存储头 0–21 和各点的字节顺序一致。F1b `navImport` 按 21 处点数裁剪至存储长度，旧 Nav 导入忽略 22–23 并保存为 0，按需转换度分。F1b `navDetail` 读回应答复制记录，将 22–23 清零，并追加首点的 16 字节，点数仍为 `N`。有 40 点时 MQTT 原始记录为 664 B，Nav 读回 payload 为 680 B。Nav 帧尾 CRC 覆盖 SPP 帧头加 payload，见 [手机协议 §1](phone_protocol.md)。MQTT 的 `crc` 只覆盖存储记录。

`rec` 使用标准 base64 字母表和必要的 `=` 补位，填充位为零，不插空白。CRC-32/IEEE 使用反射多项式 `0xEDB88320`、初值及最终异或 `0xFFFFFFFF`，等价于 `zlib.crc32(raw)`，在线路上表示为 u32 十进制。接收端解码校验顺序为：标准 base64、记录头（≥24 B）和长度（`24 + 16×N`）、CRC32、元数据及坐标（`common.json#/definitions/record_b64` 的 `minLength:96` 约束合法发送记录 ≥3 点；接收端若按本节顺序先检头长与 CRC，再检点数 ≥3，则 2 点记录在 CRC 错时回 `4`、CRC 对时回 `3`）。记录格式错误回 `1`，CRC 错回 `4`，范围及非规范闭合点回 `3`。CRC 是传输完整性检查，认证由 TLS 和 broker ACL 提供。

### 4.2 JSON 视图

```json
{"name":"A","enable":1,"led_warn":1,"beep_warn":1,"motor_warn":0,"warn_type":1,"type":0,"points":[{"lat":0,"lon":0},{"lat":0,"lon":1},{"lat":1,"lon":0}]}
```

该视图用于 UI、持久化索引和转换工具，MQTT `put`、`get` 走 `rec/crc`。从 JSON 转换时按 UTF-8 长度验证名称。JSON 数字输出要保留 binary64 往返精度，负零须显式写成 `-0.0`，避免重编码时 CRC 变化。附录给出编解码。样例 `A` 的固定字节和两种 Nav 帧 CRC 与 F1 的 `FenceCheck.cpp` 中 `kTriangle`、`wireCheck` 一致。

### 4.3 版本与来源

| 字段 | 生成与持久化 |
| --- | --- |
| `ver` | 由设备按槽分配。初始空槽为 0；成功 put、patch、del 各加 1。删除后的空槽保留这个版本，重建时要用空槽当前版本。 |
| `set_ver` | 初始 0，每变更一个槽加 1。批量提交时按实际执行的槽写入数一次性推进。任何读或暂存阶段均不推进。 |
| `profile_rev` | 档案表独立版本，初始 0。成功设置一个档案后全表版本加 1，不改围栏版本。 |

三种版本均为持久化 u32，到 `UINT32_MAX` 拒绝会溢出的变更（`34`）。服务器从设备读版本，仅在请求中提供 `if_ver`、`if_set_ver` 或 `if_profile_rev` 做前提，不能指定新的版本。所有写入方共享设备存储，最后写入来源为 `web`、`bt`、`mqtt` 或 `console`。

### 4.4 报警档案

每种 `type` 一条档案。F1/F1b 存储输出位掩码，v1 的档案字段及持久化需 F4 接入。以下是线路契约，默认节奏沿用 2026-11-26 的设备报警默认表。

| 字段 | 语义 |
| --- | --- |
| `mode` | 0 关闭全部，1 声光，2 仅声，3 仅光。非零模式可另开振动。 |
| `sound` | 整数音型索引，`0 <= sound < limits.sounds`，0 为设备默认音型。音型可用节奏区分。 |
| `blink_ms` | `null` 使用设备默认进／出栏节奏；0 常亮；100–2000 为闪烁周期毫秒（高低各半，奇数周期多出的 1 ms 给熄灭段）。 |
| `motor` | 0/1，允许振动，仍受记录开关和 `mode` 限制。 |

初始档案为 `mode:1,sound:0,blink_ms:null,motor:1`。记录启用且满足 `warn_type` 时，设备将档案允许的声／光／振与记录对应开关逐项取交集。无有效定位时不生成边界进出事件。真机音型和节奏由 F4/HIL 验证。

## 5. 操作

Schema 使用 [Draft-07](mqtt/schema/common.json)。下表每行的请求和成功应答定义位于 [operations.json](mqtt/schema/operations.json) 的 `#/definitions/<op>.request` 与 `#/definitions/<op>.response`。非零结果使用 [common.json](mqtt/schema/common.json) 的 `#/definitions/error`，冲突附加 `operations.json#/definitions/conflict.slot|conflict.set|conflict.profile`。通用的信封及权限错误见 §3。所有操作在相同 ID 的重试窗口内均幂等。读操作用新 ID 会读取新快照；将写操作换成新 ID 表示新的业务尝试，重新检查前提。

| 操作 | 请求 `args` | 成功 `data` 和前提 | 写入 / 额外错误 | 正例和反例 |
| --- | --- | --- | --- | --- |
| `dev.caps` | `{}` | `{fw,proto,ops,limits}`，上线协商 | 读 | `dev.caps-ok` / `dev.caps-bad-request` |
| `dev.status` | `{}` | `{net,fix,set_ver,alarm,profile_rev?}`，在线快照 | 读 | `dev.status-ok` / `dev.status-bad-request` |
| `fence.list` | `{}` | `{set_ver,items:[{slot,ver,crc?}]}`，按槽升序列全量槽，存在 `crc` 表示槽已占用（CRC 可为 0） | 读 / 10 | `fence.list-ok` / `fence.list-bad-request` |
| `fence.get` | `{slot,page?,if_ver?}` | `{slot,ver,set_ver,crc,rec,page,pages}`。有效槽、第二页起带首页的 `if_ver` | 读 / 3、6、9、10、32 | `fence.get-ok` / `fence.get-empty` |
| `fence.put` | `{slot,if_ver,crc,rec,txn?}` | 直接写回 `{slot,ver,set_ver}`，可新建或替换；带事务回 `{txn,slot}`，仅暂存，见 §6.4 | 写 / 3、4、5、6、8、9、10、33、34、35 | `fence.put-ok` / `fence.put-bad-request`、`fence.put-crc-mismatch` |
| `fence.patch` | `{slot,if_ver}` 加至少一个 `name/enable/led_warn/beep_warn/motor_warn/warn_type/type` | `{slot,ver,set_ver}`，只改已用槽的指定字段，重新计算 CRC，坐标不变 | 写 / 3、5、6、9、32、33、34 | `fence.patch-ok` / `fence.patch-conflict` |
| `fence.del` | `{slot,if_ver}` | `{slot,ver,set_ver}`，清空已用槽，`ver` 为删除后的版本 | 写 / 3、5、6、9、32、34 | `fence.del-ok` / `fence.del-bad-request` |
| `fence.sync.begin` | `{txn,if_set_ver,count}` | `{txn}`，设备只有一个暂存事务，`count` 是最终期望保留的唯一槽数 | 暂存 / 3、5、8、9 | `fence.sync.begin-ok` / `fence.sync.begin-conflict` |
| `fence.sync.commit` | `{txn}` | `{set_ver,items:[{slot,ver}]}`，原子替换整套，列出所有本次写入的槽及版本（含被清空的槽），按槽升序 | 写 / 5、6、8、9、33、34、35 | `fence.sync.commit-ok` / `fence.sync.commit-expired` |
| `fence.sync.abort` | `{txn}` | `{txn}`，释放当前事务 | 暂存 / 8 | `fence.sync.abort-ok` / `fence.sync.abort-unknown` |
| `alarm.profile.get` | `{type}` | `{type,profile_rev,mode,sound,blink_ms,motor}`，按类型读档案 | 读 / 3、6 | `alarm.profile.get-ok` / `alarm.profile.get-bad-request` |
| `alarm.profile.set` | `{type,if_profile_rev,mode,sound,blink_ms,motor}` | `{type,profile_rev}`，替换指定类型档案，检查全表当前修订版 | 写 / 3、5、6、9、34 | `alarm.profile.set-ok` / `alarm.profile.set-conflict` |

所有报文示例（含 `id`、CRC 和业务错误上下文）见 [operations.json 向量](mqtt/vectors/operations.json)。示例中的省略号和 `?` 仅用于表格说明。

- `dev.caps.limits` 必含 `max_down_bytes`、`max_up_bytes`、`slots`（0–256）、`max_points`（0 或 3–255）、`types`（0–256）和 `max_inflight`（至少 1）。支持档案操作时还须给 `sounds`（可用音型个数，ID 自 0 起）。P2 完整围栏示例为 10 槽、最多 40 点、16 类型、1 个在途请求。槽索引和类型 ID 的线格式范围均为 0–255，实际允许范围分别由 `slot < slots` 和 `type < types` 决定。`fence.list.items` 须覆盖设备所有槽，`begin.count` 和 `commit.items` 不得超过设备槽数。服务器和设备都按 caps 验证有效点数、类型、音型、在途数及包长。设备只能宣告其能完整接收和应答的操作。收到网关或设备能力变化后重查，未确认前暂停写入。
- `dev.status.net` 为 `"online"`，因为有应答即在线。离线看 §2 的在线主题。`fix` 为 `none/single/dgps/float/fixed`。`alarm` 为 0 正常、1 报警、2 无定位，与遥测同源；支持档案时应上报 `profile_rev`。
- 槽前提匹配后，读取、修改或删除空槽回 `32`。因此过期前提优先回 `9`。有效 `put`、`patch` 的最终名称须在全套范围唯一，比较原始 UTF-8 字节。
- 单槽写入和档案写入成功后才应答成功和公开新快照。存储发生错误回 `6`；尤其在 F1 两阶段提交遇到元数据写失败时，恢复可能确认槽写入已经发生。设备应隔离不确定的快照并按持久化意图恢复，服务器标记结果未知、重读，禁止依据 `6` 认定旧数据必然仍在。在事务批量提交中，恢复后只能呈现整套旧值或整套新值，详见 §6.4。

## 6. 同步与平台实现

### 6.1 `fence.get` 分页

- 首次请求 `page` 省略等同于 0，`if_ver` 可省略（首页传入 `if_ver` 时允许任意 u32，便于空槽前提按 `32`/`9` 分支）。同一记录后续页（`page >= 1`）必带首页返回的非零 `ver` 作 `if_ver`。版本变化回 `9` 并重新从页 0 开始；`page >= pages` 越界回 `3`。应答必满足 `0 <= page < pages` 且 `msg == "ok"`。
- v1 成功回包使用紧凑序列化，`msg="ok"`，字段如 §5。线格式的最大记录为 4104 B，最小非零页原始容量为 3 B，故最多 1368 页。使用 10 位 ID、槽 255、页号 1367、页数 1368 和最宽的版本及 CRC 时，空 `rec` 的必填应答占 152 B。页原始容量固定为 `3 * floor((max_up_bytes - 152) / 4)`。非正容量回 `10`。可选扩展仅在回包仍能放下时带上。记录能装入一页时照样返回 `page:0,pages:1`。
- 把整个记录按上述原始字节容量切片，每页独立 base64 编码，末页可以更短。每页 `crc` 为整条记录的 CRC。服务器核对连续 `page` 及 `slot/ver/set_ver/crc/pages` 一致，任一不一致就丢弃不完整记录并重新对账。按页解码、依序拼原始字节，最后校验长度、CRC 和字段。CRC 校验前不使用部分记录。

### 6.2 上线全量对账与冲突

服务器先订阅 `resp/evt/online`，监听兼容遥测。设备报告在线后协商 caps，**仅在 `caps.ops` 宣告的能力范围内执行对账**：未宣告 `fence.list` 与 `fence.get`（如仅 N3a 基础查询设备）时停止在 `dev.caps`/`dev.status` 与兼容遥测；宣告 `fence.get` 的设备应同时宣告 `fence.list`（若仅宣告 `fence.get`，平台只做按已知槽读取，不发 `fence.list`）。支持 `fence.list` 时，每次上线查询 `fence.list`，比较 `set_ver` 和所有槽的 `ver/crc`（含空槽 tombstone），首次或有差异时按需拉取 `fence.get`。每次拉取过程中核对记录版本、CRC 和 `set_ver`。有跨包读取时，在发布镜像前以新 ID 再查一次 `fence.list` 确认快照未变化；变化时重算差异。`fence.changed` 或遥测的 `fence_set_ver` 只触发对账，事件可重复或丢失。档案在设备上线时比较 `dev.status.profile_rev`，在线期间若兼容遥测携带 `profile_rev` 变化、周期 `dev.status` 发现变化或 `alarm.profile.set` 返回 `9`，则按需读回所需类型并确认同一修订版。重新配网、换板或清库而复用 SN 时，平台清除对账基线和离线队列，重新读取全量。

```mermaid
sequenceDiagram
    participant D as 设备
    participant S as 平台
    D->>S: online=true
    S->>D: dev.caps
    D-->>S: proto、ops、limits
    S->>D: fence.list
    D-->>S: set_ver 和全部槽版本
    loop 初次或存在差异，逐槽逐页
        S->>D: fence.get
        D-->>S: page/pages、ver、crc、rec
    end
    S->>D: fence.list（确认跨包快照）
    D-->>S: 当前 set_ver
    S->>D: fence.patch（if_ver）
    alt 版本匹配且持久化成功
        D-->>S: code=0，新 ver / set_ver
        D-->>S: fence.changed
    else 本地已修改
        D-->>S: code=9，当前版本
        S->>D: fence.list / fence.get
        D-->>S: 设备最新状态
        Note over S: 展示差异，等待用户明确重新提交或采用设备值
    end
```

服务器写必须提供前提，缺少前提回 `1`。网页／蓝牙／控制台的写入不受服务器暂存阻塞。服务器与本地修改碰撞时以本地为准，平台保留草稿供比较，禁止自动改成最新版本重发。

### 6.3 离线排队与过期

平台在离线期间仅保存**尚未发布**的写入意图、原版本前提、创建时间和过期时间，默认 TTL **300 000 ms（5 分钟）**。无可信基线时不能入自动下发队列。TTL 用平台 UTC 时间判定，`now >= expires_at` 即过期，与请求的设备校时 `ts` 无关。broker 采用 Clean Session，平台不发布离线业务请求，禁止借 retained 请求实现排队。

```mermaid
sequenceDiagram
    participant U as 本地与平台操作者
    participant D as 设备
    participant S as 平台
    D-->>S: online=false 或探测失联
    U->>D: 离线期间本地保存，设备版本递增
    U->>S: 提交平台草稿，保存原前提和 TTL
    D-->>S: online=true
    opt 设备仍保留离线变更通知
        D-->>S: fence.changed（触发或合并当前对账）
    end
    S->>D: dev.caps → fence.list / fence.get（必要时读档案）
    D-->>S: 设备当前版本
    alt TTL 已到
        Note over S: 丢弃待发项，前端标为已过期
    else 原前提冲突
        Note over S: 丢弃待发项，前端标为冲突并展示最新值
    else 可执行且包长符合 caps
        S->>D: 分配新 id，使用原前提下发
        D-->>S: 提交应答或运行时冲突
    end
```

队列按设备串行，每条实际发出前再次检查 TTL、能力和原前提。多个草稿基于同一版本时，先前成功写入也会使后续项冲突。从待发队列丢弃时记录终态供前端显示。若已发布才掉线，标记结果未知并按 §3 对账。设备在同次开机内重连时，发送最后一次离线围栏变更的 `fence.changed` 作为合并通知。设备重启或通知丢失时仍由上线全量对账恢复。

### 6.4 批量替换事务

1. 服务器从一致的全量槽版本快照构造事务，分配本会话未使用的非零 u32 `txn`。先检查各 `put` 及事务报文的 payload 上限，再发 `begin`。设备验证 `if_set_ver`，保存基准整套版本及各槽版本。`count` 允许 0，用于清空。
2. `put` 带 `txn`，只接受已开始事务中的唯一槽号，检查 `if_ver` 与基线及当前槽版本，并校验记录。重复槽用不同 ID 回 `1`，超出约定数量回 `35`。有效暂存重置 60 秒进展计时，读、失败、缓存重放均不重置。暂存不可见，**设备侧 MQTT 断线**、重启、`abort` 或 60 秒无进展均丢弃暂存。设备新建 MQTT 会话后，未命中 ID 缓存的事务请求不能引用旧暂存，引用时回 `8`。缓存重放只返回原结果。由于设备无法感知平台单侧断线重连，平台重连或进程重启后**禁止续用未知的在途事务**，须先对账并分配全新的 `txn`；若新 `begin` 收到 `5 BUSY`，可显式 `abort` 已知旧 `txn` 或等待 60 秒无进展超时后再重试。
3. `commit` 在存储任务内重验整套 `set_ver` 和数量、名称唯一性、版本上限。所有暂存槽执行替换，未暂存且原先占用的槽清空，其他空槽保留版本。每个实际写入槽 `ver+1`，`set_ver` 一次增加本次槽写入数。替换内容即使相同也算一次写入。同一信封 ID 在缓存中时重放原结果。冲突丢弃暂存，返回当前版本；数量不足可在 TTL 内补齐并用新 ID 提交，其他终态错误释放暂存。
4. 提交在掉电恢复模型下必须是整套原子的。应答成功前新快照必须可持久恢复。失败或掉电只能恢复为整套旧或整套新，设备不能公开部分结果。F1 的单槽写入接口不足以承诺批量原子性，F4 须实现可信的批量持久化，完成前不在 caps 宣告 `fence.sync.*`。

```mermaid
sequenceDiagram
    participant S as 平台
    participant D as 设备
    S->>D: fence.sync.begin（txn, if_set_ver, count）
    D-->>S: code=0、txn
    loop 每个待保留的槽
        S->>D: fence.put（txn, slot, if_ver, rec, crc）
        D-->>S: 暂存成功、txn、slot
    end
    alt 基线有效且全部落盘
        S->>D: fence.sync.commit（txn）
        D-->>S: 新 set_ver 和写入槽版本
        D-->>S: fence.changed（scope=set，仅变更时）
    else 本地修改了围栏
        S->>D: fence.sync.commit（txn）
        D-->>S: code=9、当前 set_ver
        S->>D: fence.list / fence.get
    else 离线、中止或 60 秒无进展
        Note over D: 释放暂存（在线可显式 abort）
        Note over S: 重连先对账，再决定是否发起新事务
    end
```

## 7. 事件与兼容遥测

事件发送至 `p2/<SN>/evt`，使用 `{v:1,evt:...,ts?,ts_src?,...}`。时间可用时 `ts` 和 `ts_src` 成对给出，缺失时平台可记录接收时间。事件 QoS 1，无 retain，无请求应答。接收方忽略未知事件名。Schema 和报文示例见 [messages.json 定义](mqtt/schema/messages.json) 与 [messages.json 向量](mqtt/vectors/messages.json)。

| evt | 字段与发送条件 |
| --- | --- |
| `fence.changed` | 单槽变更发 `{scope:"slot",slot,ver,set_ver,src}`，含删除后版本。整套事务只发一条 `{scope:"set",set_ver,src:"mqtt"}`。来源为 `web/bt/mqtt/console`。服务器按 `set_ver` 幂等地对账。 |
| `fence.alarm` | 有效定位触发槽边界变化时发 `{slot,ver,type,state,alarm,position:{lat,lon}}`。`state` 是 `enter/exit`，`alarm` 为该槽切换后的报警状态 0/1，位置为 WGS-84 十进制度。事件时间可用时取产生定位或判定的 UTC。无定位不生成虚构进出。 |
| `dev.boot` | 每次设备启动首次完成 MQTT 订阅后发一次 `{fw,set_ver,profile_rev?}`，告知平台重新核对状态。 |
| `net` | MQTT 中断至少 60 秒且恢复订阅后发一次 `{since_ms}`，字段为中断持续时间毫秒。 |

旧版 `v1/devices/me/telemetry` 示例：

```json
{"gga":"$GPGGA,...","warn_status":"0","client_id":"1826M0056","fence_set_ver":7,"profile_rev":2,"net_rtk":1}
```

- `client_id` 是设备 SN，`warn_status` 为字符串 `"0"` 正常（含无报警快照）、`"1"` 报警、`"2"` 无定位。默认每 5 秒发送，可配置 1–3600 秒。最新 GGA 通过定位门控时才附带，去 CR/LF 并做 JSON 转义。
- `fence_set_ver`（设备围栏版本）、`profile_rev`（报警档案全表修订版，用于在线本地修改档案时触发对账）和 `net_rtk`（蜂窝 RTK 差分状态，0/1）为可选扩展。共享兼容主题的 `client_id` 是自报字段，不能单独用来授权写入或决定跳过对账。平台用设备专属 ACL 主题确认状态。
- 旧版 `v1/devices/<SN>` 请求示例为 `{"params":{"warning":"1","warning_precision":"4.0"}}`。`warning` 接受字符串 `"1"` 或 `"2"`，`warning_precision` 是无符号十进制字符串，整数部分须可表示为 u32，可有小数部分。兼容通道不接收围栏或档案操作。

## 8. 安全与时间

- broker 验证设备口令及服务器身份，ACL 按设备 SN 隔离，设备检查实际收到的下行主题匹配自身 SN。服务器只给获授权的账号写入设备操作，设备锁定策略拒绝时回 `7`。凭证仅经受保护配置渠道和凭证存储管理，禁止进入业务数据库、向量、流水、日志或报表。生产凭证交付及 CA 轮换策略在部署时确定。
- v1.0 **不启用基于 `ts` 的防重放时间窗**，以兼容无可信 UTC 外部来源的设备。TLS 保护线路，非保留请求、干净会话、最近 ID 缓存、版本前提和事务有效期限制重放。8 条 RAM 缓存提供有界去重，跨重启依靠写入前提。凭证泄露、旧设备通道或重新初始化后复用 SN 不能仅靠 ID 防护。存量兼容权限按 §2.3 管理。
- 服务器在 NTP 校准后可给新请求附 `ts`，重试保留原时戳。设备仅从已认证、合法、首次处理的请求采样，用接收时刻的单调时钟计算 RAM UTC 偏移，误差包含下行延迟。时间来源优先级为 GNSS UTC、服务器、浏览器；NITZ/4G 校时预留。GNSS UTC 可在未定位时可用。低优先级时间不能覆盖当前高优先级时间。
- `ts_src` 为 `gnss/server/browser`；没有可靠 UTC 时省略线路绝对时间字段。设备内部诊断可用开机毫秒数。服务器和浏览器时间用于显示和日志，不能用于调整 GNSS、报警判定、事务计时或证书时钟。已保存事件不回填，校时偏移重启失效。证书校验依赖设备独立建立的受信时间。

## 9. Schema 与一致性检查

先将 `mqtt/schema/` 的全部 JSON 文件按 `$id` 装入 Ajv Draft-07 实例，再按操作或主题选择定义。ID 中的 `rtk.invalid` 是离线标识。请求可直接用 `operations.json` 根定义验证全部已注册操作；应答按请求关联的操作选择定义；`messages.json` 根定义适用已注册事件，在线状态和兼容主题选各自定义。未知操作先按共同信封识别再回 `2`。Schema 允许未知字段。实际包长、词法重复键、UTF-8 字节长度、CRC、跨页、动态 caps、版本与事务状态由实现额外验证。

在装有 Python 3.10+、`jsonschema>=4.18` 和 `referencing` 的环境，从仓库根目录运行以下命令。

```sh
python3 -I RTK_main/tools/mqtt_spec_check/check_spec.py
```

若系统 Python 缺少依赖，也可从仓库根目录用 `uv` 为本次运行提供依赖。

```sh
uv run --with jsonschema --with referencing python3 -I RTK_main/tools/mqtt_spec_check/check_spec.py
```

检查器验证三个 Schema 及引用，逐条匹配操作和事件向量的预期结果，并用 `zlib.crc32` 检查记录、JSON 往返、分片重组和 F1 Nav CRC。业务错误向量中的 `context` 用于设备或模拟器建立前置状态。`request_valid:true` 表示结构合法，即使业务应答失败。上线、持久化、ACL、计时和物理输出由 S1 模拟器及 S2/F4 HIL 验收。

## 10. 版本历史

| 文档版本 | 状态与变更 |
| --- | --- |
| v0.2 | N3a 内部草案，描述旧版兼容和基础查询，围栏服务器写入模型未实现。 |
| v1.0 | **已冻结（2026-12-03）**。设备版本与乐观并发、能力协商、批量事务（设备侧会话边界）、离线 TTL、标准事件、F1/F1b 记录与机器可读交付物；已完成 Codex（`gpt-6.2-sol`）与 Architect 交叉审批修订并纳入 `docs/frozen.sha256`。 |
| v1.0.1 | **2026-12-03 澄清（用户批准，线格式无破坏性变更）**。§3 明确 RAM 8 槽终态缓存对所有写操作、错误及小读应答精确重放，大载荷只读 `fence.get` 保证保留最近至少 `max_inflight`（≥ 1）条完整应答以适配嵌入式 BT 模式 RAM 预算（零 Flash 耗损）。 |

冻结后，新增可选字段或操作要更新 Schema、向量和历史，并遵循 §1。破坏性变更提升信封主版本并给出迁移说明。

## 附录 A. TypeScript 编解码参考

Node.js。先对外部输入做 Schema 验证。封装使用标准 base64，以下代码对完整记录（或已按 §6.1 拼接的原始记录）处理 CRC。分页单片在拼接前只做 base64 校验。

```ts
import { Buffer } from "node:buffer";
import { TextDecoder } from "node:util";

type Point = { lat: number; lon: number };
type View = {
  name: string;
  enable: number; led_warn: number; beep_warn: number; motor_warn: number;
  warn_type: number; type: number; points: Point[];
};
const flags = ["enable", "led_warn", "beep_warn", "motor_warn"] as const;
const utf8 = new TextDecoder("utf-8", { fatal: true, ignoreBOM: true });

function check(ok: unknown, code: number): asserts ok {
  if (!ok) throw new Error(`MQTT record code ${code}`);
}

function crc32(raw: Uint8Array): number {
  let crc = 0xffffffff;
  for (const b of raw) {
    crc ^= b;
    for (let i = 0; i < 8; i++)
      crc = (crc >>> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
  }
  return (crc ^ 0xffffffff) >>> 0;
}

function unbase64(rec: string): Buffer {
  const raw = Buffer.from(rec, "base64");
  check(raw.toString("base64") === rec, 1);
  return raw;
}

function decode(rec: string, crc: number): View {
  const raw = unbase64(rec);
  check(raw.length >= 24 && raw.length === 24 + 16 * raw[21], 1);
  check(crc32(raw) === crc, 4);
  const count = raw[21];
  check(count >= 3 && count <= 255, 3);
  const nameField = raw.subarray(0, 16);
  const zero = nameField.indexOf(0);
  check(zero !== 0 && (zero < 0 || nameField.subarray(zero).every(b => b === 0)), 1);
  let name: string;
  try { name = utf8.decode(zero < 0 ? nameField : nameField.subarray(0, zero)); }
  catch { throw new Error("MQTT record code 1"); }
  check(raw[23] === 0, 1);
  const [enable, led_warn, beep_warn, motor_warn, warn_type] = raw.subarray(16, 21);
  const type = raw[22];
  check(flags.every((_, i) => raw[16 + i] <= 1) && (warn_type === 1 || warn_type === 2), 3);
  const points = Array.from({ length: count }, (_, i) => ({
    lat: raw.readDoubleLE(24 + 16 * i), lon: raw.readDoubleLE(32 + 16 * i),
  }));
  check(points.every(p => Math.abs(p.lat) <= 90 && Math.abs(p.lon) <= 180), 3);
  const q = (x: number) => Math.trunc(x * 1e7 + (x < 0 ? -0.5 : 0.5));
  const first = points[0], last = points[count - 1];
  check(q(first.lat) !== q(last.lat) || q(first.lon) !== q(last.lon), 3);
  return { name, enable, led_warn, beep_warn, motor_warn, warn_type, type, points };
}

function encode(view: View): { rec: string; crc: number } {
  const name = Buffer.from(view.name, "utf8");
  check(name.length >= 1 && name.length <= 16 && !name.includes(0) &&
    utf8.decode(name) === view.name, 1);
  check(view.points.length >= 3 && view.points.length <= 255, 3);
  check(flags.every(key => view[key] === 0 || view[key] === 1) &&
    (view.warn_type === 1 || view.warn_type === 2) &&
    Number.isInteger(view.type) && view.type >= 0 && view.type <= 255, 3);
  const raw = Buffer.alloc(24 + 16 * view.points.length);
  name.copy(raw);
  raw.set([...flags.map(key => view[key]), view.warn_type, view.points.length, view.type, 0], 16);
  view.points.forEach(({ lat, lon }, i) => {
    raw.writeDoubleLE(lat, 24 + 16 * i);
    raw.writeDoubleLE(lon, 32 + 16 * i);
  });
  const result = { rec: raw.toString("base64"), crc: crc32(raw) };
  decode(result.rec, result.crc);
  return result;
}

// 输入为 decode 的结果，坐标有限，且字段已知。
function stringifyView(view: View): string {
  const { points, ...head } = view;
  const number = (x: number) => Object.is(x, -0) ? "-0.0" : JSON.stringify(x);
  const coordinates = points.map(p => `{"lat":${number(p.lat)},"lon":${number(p.lon)}}`);
  return `${JSON.stringify(head).slice(0, -1)},"points":[${coordinates.join(",")}]}`;
}
```

## 附录 B. 语言无关伪代码

```text
encode(view):
  校验视图 Schema，严格 UTF-8 编码 name，要求 1..16 字节且无 NUL
  校验点数、标记、类型、坐标及首末点量化结果
  raw = 零初始化的 24 + 16 * len(points) 字节
  拷贝 name 至 0..15，按偏移表写入 16..23
  对每个点按顺序写纬度 float64 LE 与经度 float64 LE
  返回 {rec: canonical_base64(raw), crc: CRC32_IEEE(raw)}

decode(rec, crc):
  校验并解码标准 base64，确保重新编码得到相同字符串
  校验头至少 24 字节及总长等于 24 + 16 * raw[21]
  校验 CRC32_IEEE(raw) 等于 crc
  检查标记、类型、保留字节及名称 UTF-8 和 NUL 填充
  按偏移表读取坐标，校验有限值与范围，拒绝末点重复首点
  生成 JSON 视图，序列化时保持 binary64 往返精度并显式输出负零
```
