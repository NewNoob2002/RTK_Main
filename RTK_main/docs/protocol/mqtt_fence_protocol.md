# RTK ↔ 服务器 MQTT 围栏与远程配置协议 v0.2（N3a）

状态：N3a 链路与旧版兼容部分已实施。围栏、报警档案和远程写操作为后续协议草案。
需求来源：`docs/requirements/P2-nextgen-customer.md`（REQ-004/005/006/008/009/010/014/017/018/019）。
相关：旧版 `MQTT平台指令交互.doc`（上行 GGA 遥测、下行 `warning`）、旧版蓝牙 `P2本地电子围栏专用协议指令-20260707.docx`（0x60/0x61/0x62）、
ADR-0018（设置服务：MQTT 远程配置是其调用方之一）、ADR-0015（4G：UART 32/33，GPIO26 使能）。

> 本文只定义**设备 ↔ 服务器**线路协议。主数据归属、授权模型、对客户的服务器 API 由服务器/App 同事负责（§9 待定项）。

## 1. 传输

- MQTT 3.1.1，由 **EC600 模块内置 MQTT/SSL 协议栈**承载（AT `QMT*`/`QSSLCFG`），ESP32 侧不运行 MQTT/TLS 栈（理由见 §10）。
- 默认 TLS 1.2 / 8883，验证服务器证书与有效期。CA PEM 随固件编入，并上传到模块 UFS；固件按内容哈希选择文件名，大小匹配则复用。关闭 TLS 后请仅在隔离的 1883 明文联调环境使用。
- **服务器证书要求**（2026-12-01 HIL，EC600UEUABR03A03M08_01.200.01.200）：仅含 `IP:` SAN、无 keyUsage 的证书被模块以 `bad certificate` 拒绝（`+QMTOPEN` 结果 5）；改为同时含 `DNS:<主机>` 与 `IP:<IP>` SAN 并带 `keyUsage=digitalSignature` 后通过（两项未单独隔离，推断模块只按 dNSName 匹配）。用 IP 直连时在 SAN 里同时写 `DNS:<IP 字符串>` 与 `IP:<IP>`；生产建议用域名。
- 认证：ClientID 和用户名均为设备 SN；密码经本地控制台或 Web 配置并写入 NVS，读回只返回是否已设置。
- QoS：命令与应答 **QoS 1**；周期遥测 QoS 0。不使用 retain（`p2/<SN>/online` 上线与遗嘱除外）。
- N3a 单条 JSON 有效载荷上限为**上行 1024 B，下行 200 B**，包含包装。Quectel 定长 `QMTPUBEX` 上限为 1500 B。下行用模块的 5 槽缓存和 `QMTRECV` 十六进制读回，200 B 加头部可放入 512 B AT 行。固件丢弃超长、长度不一致及无可用请求 ID 的数据并计数。围栏记录启用时需提高下行上限。
- 所有字符串 UTF-8；数值用 JSON number，坐标在二进制记录中为 IEEE-754 double 小端。

## 2. 主题

`<SN>` 为设备序列号（旧版 `client_id`）。

| 方向 | 主题 | 用途 | QoS |
|---|---|---|---|
| 设备→服务器 | `v1/devices/me/telemetry` | **旧版兼容**遥测 `{"gga","warn_status","client_id"}`，可选字段见 §6.1 | 0 |
| 服务器→设备 | `v1/devices/<SN>` | **旧版兼容** `{"params":{"warning":"1|2","warning_precision":"4.0"}}`，语义不变 | 1 |
| 服务器→设备 | `p2/<SN>/req` | 新请求（§3） | 1 |
| 设备→服务器 | `p2/<SN>/resp` | 对 `req` 的应答 | 1 |
| 设备→服务器 | `p2/<SN>/evt` | 主动事件（围栏进出、报警、网络恢复） | 1 |
| 设备→服务器 | `p2/<SN>/online` | 遗嘱/上线：`{"online":true|false}`，retain | 1 |

设备只订阅 `v1/devices/<SN>` 与 `p2/<SN>/req`。MQTT CONNECT 注册保留遗嘱 `{"online":false}`。连接成功后立即发布保留消息 `{"online":true}`。正常关闭优先发布保留的离线消息再断开。

## 3. 请求/应答包装

请求：
```json
{"v":1,"id":1234,"op":"fence.put","args":{ ... }}
```
应答：
```json
{"v":1,"id":1234,"code":0,"msg":"ok","data":{ ... }}
```

- `v`：协议主版本；设备不支持时回 `code=2`。
- `id`：u32，服务器生成，单设备内单调递增（回绕允许）。
- **幂等**：设备缓存最近 8 个 `id` 的应答；重复 `id` 直接重发缓存应答，不重复执行。服务器超时 10 s 未收到应答可用**同一 `id`** 重发，最多 3 次。N3a 使用 RAM 中的 8 条 FIFO 缓存，跨 MQTT 重连保留，设备重启时清空。
- 设备同一时刻只执行一个写请求；执行中收到另一写请求回 `code=5`，读请求照常处理。
- 未知 `op` 回 `code=2`；JSON 解析失败且取不到 `id` 时丢弃并计数，不应答。

N3a 实装 `dev.caps` 与 `dev.status`，其它操作返回 `code=2`。存在唯一合法 ID 的坏包装回应 `code=1`。

### 3.1 结果码

| code | 名称 | 含义 |
|---|---|---|
| 0 | OK | 成功 |
| 1 | BAD_REQUEST | JSON/字段缺失/类型错误/base64 错 |
| 2 | UNSUPPORTED | `v` 或 `op` 不支持 |
| 3 | OUT_OF_RANGE | slot、点数、类型值越界 |
| 4 | CRC_MISMATCH | 记录 CRC 不符 |
| 5 | BUSY | 有写请求或事务在执行 |
| 6 | STORAGE_FAIL | 落盘失败（已回滚，旧数据不变） |
| 7 | NOT_AUTHORIZED | 配置已锁定且调用方无权限（REQ-019，规则见 §9） |
| 8 | TXN_INVALID | 事务号不存在、已过期或已提交 |
| 9 | VERSION_CONFLICT | `if_ver` 与设备当前版本不符 |

## 4. 围栏数据模型

- 容量：**10 个槽位**（slot 0–9）× 每个 **≤ 40 点**（REQ-004）。点数上限由固件常量决定，`dev.caps` 上报。
- 每个槽位带 `ver`（u32，服务器给出）与 `crc`（CRC-32/IEEE，覆盖整条记录）。
- 整套围栏带 `set_ver`（u32），任一槽位变更后由服务器给新值；设备只保存、不自行生成。

### 4.1 围栏记录（二进制，兼容蓝牙 0x61）

头 24 B，与蓝牙 0x61 偏移 0–21 **完全相同**，原 2 B 保留位启用；后接 `point_num × 16 B`。40 点 = 664 B，base64 后 888 B。

| 偏移 | 字段 | 类型 | 说明 |
|---|---|---|---|
| 0 | name | char[16] | 名称，不足补 0 |
| 16 | enable | u8 | 0 关 / 1 开 |
| 17 | led_warn | u8 | 0/1 |
| 18 | beep_warn | u8 | 0/1 |
| 19 | motor_warn | u8 | 0/1 |
| 20 | warn_type | u8 | 1 区域内报警 / 2 区域外报警 |
| 21 | point_num | u8 | 3 – 40 |
| 22 | fence_type | u8 | **新**：围栏类型 0–15（REQ-009），0 = 默认；旧 App 写 0 |
| 23 | reserved | u8 | 置 0 |
| 24+16n | lat | double | 度，WGS-84 |
| 32+16n | lon | double | 度，WGS-84 |

> 注：新固件 `phone_protocol.md` 帧 payload 现为 ≤ 256 B，40 点记录超限。2026-11-25 用户已批准随 WP-FENCE 将上限提高到约 1 KB（见 `docs/requirements/P2-nextgen-customer.md` §7），蓝牙侧不分片。

### 4.2 报警档案（按围栏类型，REQ-009/010）

每个 `fence_type` 对应一条报警档案；`warn_type` 满足且该类型档案 `mode≠0` 才报警。

| 字段 | 取值 |
|---|---|
| `mode` | 0 不报警 / 1 声+光 / 2 仅声 / 3 仅光 |
| `sound` | 0–N（≥ 2 种音型，N 由 `dev.caps` 上报） |
| `blink_ms` | 0 = 常亮；100–2000 闪烁周期 |
| `motor` | 0/1 |

记录内的 led/beep/motor 位与档案取**与**：记录关闭的输出不因档案打开。

## 5. 操作（`op`）

| op | args | data | 说明 |
|---|---|---|---|
| `dev.caps` | — | `{"slots":0,"max_points":0,"types":0,"sounds":0,"proto":[1]}` | 能力查询 |
| `fence.list` | — | `{"set_ver":7,"items":[{"slot":0,"name":"A","ver":3,"crc":…,"enable":1,"type":0,"points":12}]}` | 只列已用槽位 |
| `fence.get` | `{"slot":0}` | `{"slot":0,"ver":3,"crc":…,"rec":"<base64>"}` | |
| `fence.put` | `{"slot":0,"ver":4,"crc":…,"rec":"<base64>","if_ver":3?,"txn":…?,"set_ver":8?}` | `{"slot":0,"ver":4}` | 无 `txn`：单槽原子替换并立即生效；有 `txn`：暂存 |
| `fence.del` | `{"slot":0,"if_ver":4?,"set_ver":9?}` | — | |
| `fence.patch` | `{"slot":0,"enable":1?,"type":2?,"warn_type":1?,"set_ver":10?}` | `{"slot":0,"ver":…}` | 小消息改属性（REQ-009），不重传坐标；`ver` 由设备 +1 |
| `fence.sync.begin` | `{"txn":55,"count":10}` | — | 开始整套替换，60 s 无进展自动放弃 |
| `fence.sync.commit` | `{"txn":55,"set_ver":11}` | `{"set_ver":11}` | 暂存区校验通过后**一次性**替换全部槽位；未在事务中下发的槽位清空 |
| `fence.sync.abort` | `{"txn":55}` | — | |
| `alarm.profile.get` | `{"type":0}` | 档案 | |
| `alarm.profile.set` | `{"type":0,"mode":1,"sound":0,"blink_ms":500,"motor":0}` | — | |
| `dev.status` | — | `{"net":…,"fix":…,"set_ver":…,"alarm":…}` | |

- 写操作全部**先写暂存、校验 CRC/范围、再原子提交**；失败回 `code=6` 且旧数据保持（掉电安全）。
- 整套同步：`begin` → 逐槽 `put(txn)` → `commit`。中途断网：事务过期，设备保持旧围栏。
- `set_ver` 由服务器给出；设备上线后在 `evt` 中报告当前 `set_ver`，服务器发现不一致再触发同步。

## 6. 上行

### 6.1 遥测（旧版主题，新增可选字段）

```json
{"gga":"$GPGGA,...","warn_status":"0","client_id":"1823P0001","fence_set_ver":11,"net_rtk":1}
```

- N3a 默认每 5 s 发送，可配置为 1–3600 s。有定位且通过 Q1 门控时使用最新 GGA，去掉末尾 CR/LF 并做 JSON 转义；其余情况省略 `gga`。
- `warn_status` 为报警快照的字符串值，`"0"` 正常（包括尚无报警快照）、`"1"` 报警、`"2"` 无定位。N3a 省略 `fence_set_ver` 与 `net_rtk`。
- N3a 的 `dev.status.data` 包含 `net:"online"`、`fix:"none|single|dgps|float|fixed"`、`set_ver:0` 和 `alarm:0|1|2`（与 `warn_status` 同源，数值型）。

### 6.2 事件 `p2/<SN>/evt`

```json
{"v":1,"ev":"fence","slot":0,"state":"enter|exit","alarm":1,"t":"2026-11-25T08:00:00Z"}
{"v":1,"ev":"alarm","src":"fence|warning|precision","on":1}
{"v":1,"ev":"boot","set_ver":0,"fw":"x.y.z"}
{"v":1,"ev":"net","since_s":120}
```

- N3a 每次开机首次完成订阅后发送一次 `boot`。MQTT 中断至少 60 s 且恢复订阅后发送一次 `net`，`since_s` 为中断时长的整秒数。
- 后续围栏事件在状态变化时发 1 次（QoS 1）。
- 设备端判定频率跟随 GNSS 定位输出，目标从越界定位到报警输出 ≤ 1 s（REQ-004）。

## 7. 兼容

- 旧版遥测与 `warning` 命令**线路格式不变**，旧服务器可继续工作。
- 取消旧版 1 分钟无下行报警。N3a 将旧版 `warning`、`warning_precision` 和接收时间发布到只读快照，供诊断使用。
- 围栏记录与蓝牙 0x61 共用格式，App 与服务器可共用编解码。

## 8. 资源预估（设备侧）

- 围栏存储：10 × 664 B + 元数据 ≈ 6.8 KB，NVS blob 或专用分区（ADR 决定），另需同等大小暂存区用于整套同步。
- N3a 消息缓冲为 200 B 收、1024 B 发，另有固定 JSON 编码暂存与 8 条应答缓存。

## 9. 待服务器/App 确认

1. 确认生产 broker 限额与 ACL（测试 broker 上的证书校验、缓存读回与重连已在 N3a HIL 验证，见 `docs/reports/N3a-HIL.md`）。围栏操作启用时重新评估接收上限。
2. 生产 CA、凭据交付及将来的 CA 更新通道。
3. 授权模型与 `code=7` 判定依据（REQ-019）。N3a 的 `net.*`、`ntrip.*` 和 `mqtt.*` 对 MQTT 调用方均锁定。
4. 围栏主数据归属、冲突处理、`fence_type` 的业务含义。
5. 手机 0x33 ThingsBoard 86 B 占位块的字段布局，确认后再决定迁移。

## 10. 实现边界（设计说明）

- **不在 ESP32 上跑 esp-mqtt/esp-tls**：目标为 ESP32（无 PSRAM），同时运行经典蓝牙 + Wi-Fi SoftAP + httpd；
  关 Wi-Fi 构建实测最小空闲堆仅 80,776 B（HB 报告）。mbedTLS 每条 TLS 会话约需数十 KB（`CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN=16384`），
  MQTTS + NTRIPS 两条会话放不下；PPP + lwIP 还要额外开销。
- 因此 MQTT/HTTP/NTRIP 的 TCP/TLS 均用 EC600 内置栈，固件维护：EC600 AT 驱动、链路状态机（上电 → 注网 → PDP → 各连接分级重连，REQ-006）、
  本协议的编解码与围栏存储、经 ADR-0018 设置服务的远程配置调用。
- 风险：TLS 版本与密码套件取决于 EC600 模块固件版本，需实测确认 TLS 1.2/1.3 支持与证书校验行为。
