# 公司平台 MQTT 围栏最小实现

以 [冻结协议 v1.0.1](../../protocol/mqtt_fence_protocol.md)、[CA3 扩展](../../protocol/mqtt/ca3/README.md) 与 [v1.1 扩展](../../protocol/mqtt/v1_1/README.md) 为准。以下按平台实现顺序列出所需状态、操作和边界。

## 1. 配置 broker 和设备身份

使用标准 MQTT 3.1.1、TLS 1.2、Clean Session 和 60 s Keep Alive（设备显式配置 `AT+QMTCFG="keepalive",2,60`）。校验证书信任链、有效期及连接地址。域名连接需要匹配的 `DNS:<主机名>` SAN。IP 直连按协议同时配置 `DNS:<IP 字符串>`、`IP:<IP>` 和 `keyUsage=critical,digitalSignature`，配置 EKU 时包含 `serverAuth`。部署方管理信任锚和轮换（支持 CA3 远程轮换），测试与生产使用独立信任锚。

平台可为每台设备分配 Client ID、Username 和密码。v1.1 起经网页、控制台或 NVS 配置的 `mqtt.client_id` 和 `mqtt.user` 支持 0–63 B 可见 ASCII（`0x21..0x7E`，排除 `"`、`\`、`;`、`,`），留空或填本机 SN 时各自使用 SN（蓝牙 `0x33` 沿用 ≤15 B + NUL 或精确 16 B SN，配置超过 16 B 时 `0x33` 查询回全零）。Client ID 在同一 broker 内必须唯一，否则设备会互相挤下线。每个 Username 只绑定一个登记 SN，禁止共用设备账号。业务主题与 LWT 始终使用登记 SN。SN 为单一主题段，禁止 `/`、`+`、`#` 和 NUL，并预留 `me` 与服务账号名。平台用独立账号和唯一 Client ID。

v1.1 固件仅使用标准 MQTT（已移除 ThingsBoard `v1/devices/*` 订阅与遥测），设备**仅订阅** `p2/<SN>/req`（QoS 1）：

| 主题 | ACL 方向 | QoS | Retain |
| --- | --- | --- | --- |
| `p2/<SN>/req` | 平台写，设备只读自己的主题（唯一订阅） | 1 | 否 |
| `p2/<SN>/resp` | 设备只写自己的主题，平台读 | 1 | 否 |
| `p2/<SN>/evt` | 设备只写自己的主题，平台读 | 1 | 否 |
| `p2/<SN>/online` | 设备只写自己的主题，平台读 | 1 | 是 |
| `p2/<SN>/telemetry` | 设备只写自己的主题，平台读 | 0 | 否 |

设备注册保留遗嘱 `{"online":false}`，完成订阅后发布 `{"online":true}`，正常关闭前发布离线。平台重连后重新订阅。broker 应禁止或清理 `req` 的保留消息，旧 EC600U 接收接口无法把 RETAIN 标志传给设备应用。平台另校验操作者的设备权限，凭证经安全配置持有，业务库、流水和日志中只保留打码信息。

默认用户名为 SN 时，可使用冻结协议 §2.2 的 `p2/%u/#` 系列模板规则。签发自定义用户名时，为每个账号逐条授权登记 SN 下的主题。例如账号 `subway1` 绑定 SN `P2-001`。

```text
user subway1
topic read p2/P2-001/req
topic write p2/P2-001/resp
topic write p2/P2-001/evt
topic write p2/P2-001/online
topic write p2/P2-001/telemetry
```

Mosquitto 的全局 `pattern` 也适用于自定义账号。混合使用 SN 和自定义用户名时，可为全部设备逐账号绑定，确保每个账号只获得其登记 SN 的权限。如现场仍有未升级至 v1.1 的存量旧固件，可在过渡期内为其额外保留 `v1/devices/<SN>` 与 `v1/devices/me/telemetry` 的旧 ACL，全部升级后撤销。遇到 `conn:5` 时，核对配置用户名（空值时使用 SN）、密码和 broker 上的账号状态。

## 2. 注册 Schema，协商会话能力

- 按 `$id` 装入五份 Draft-07 Schema（基础 3 份：`common.json`、`operations.json`、`messages.json`，加扩展 `ca3/ca3.json` 与 `v1_1/v1_1.json`）。请求 `{v:1,id,op,args,ts?}`，应答 `{v:1,id,code,msg,data}`。空对象用 `{}`。按主题 SN 和 `id` 匹配在途请求，按请求 `op` 校验成功应答，按错误 Schema 校验非零码。以 `code` 驱动状态，`msg` 供显示。忽略未知扩展字段，拒绝重复键，UTF-8 JSON 无 BOM，整数按协议十进制词法解析。
- `online=true` 触发 `dev.caps` 探测。仅使用已协商的信封主版本和 `ops` 修订版（v1.1 + CA3 共宣告 17 项操作：12 项基础 + `alarm.profile.list` + `alarm.remote` + 3 项 `cfg.ca.*`）。逐方向按实际序列化 UTF-8 payload 字节数检查 `max_down_bytes`、`max_up_bytes`，包含信封和 base64。按能力检查 `slots`、`max_points`、`types`、`sounds` 和 `max_inflight`。P2 宣告 10 槽、40 点、16 种类型（`type` 0–15 对应 Alarm Profile 0–15）、1 个在途请求，实际运行时读取 caps。
- 每个 SN 维持一个写入所有者，持久化递增分配 `u32 id`（回绕规则见 §3）。同会话 10 s 无应答时，保持原 ID 和原负载，最多重发 3 次，并确保设备的最近 8 条终态缓存仍能覆盖该 ID。写入、错误和小读应答在该窗口内精确重放。大载荷 `fence.get` 保证最近至少 `max_inflight` 条完整结果。成功以应用应答或回读为准。已发布写入遇掉线、重试耗尽、缓存可能失效或 `code=6` 时，标记结果未知并重新对账。

## 3. 上线对账与版本前提

每个 SN 保存已验证的 caps、围栏镜像和更新时间。镜像记录 `set_ver`、每槽 `ver` 和占用槽的 `crc`、原记录或 JSON 视图，另存 `profile_rev` 和同一修订版的档案表。

1. 订阅 `resp/evt/online` 后探测设备。按 caps 查询 `dev.status` 与 `fence.list`，未宣告的操作不下发。`fence.list` 包含全部槽，`crc` 存在即占用（值可为 0），空槽保留 tombstone `ver`。
2. 按 `set_ver` 与每槽 `ver/crc` 比较，首次或有差异时读取受影响占用槽，并删除镜像中已空的记录。核对每个 `fence.get` 的版本、CRC 和整套版本。跨包读取后以新 ID 重查 `fence.list`，快照发生变化时重算差异，通过后再原子发布平台镜像。
3. 从 `dev.status` 获取 `set_ver`、`profile_rev` 与可选运维字段（`soc`、`charging`、`csq`、`uptime_s`、`net_rtk`、`remote_alarm`，未知时省略）。发现档案更新时，若设备在 `dev.caps.ops` 宣告了 `alarm.profile.list`，优先单次调用 `alarm.profile.list` 拉取全表 16 项档案及 `profile_rev`；对未宣告的旧设备回退为逐项 `alarm.profile.get` 并核对都属于同一修订版。确认因重新配网、换板或清库而复用 SN 时，清除原基线及离线队列，重建全量镜像。

| 写入 | 前提 | 设备推进 |
| --- | --- | --- |
| `fence.put`、`fence.patch`、`fence.del` | `if_ver` 取当前槽版本，向空槽写入时也使用其 tombstone 版本 | 槽 `ver` 和 `set_ver` 各加 1 |
| `fence.sync.begin` | `if_set_ver` 取一致套版本，暂存 `put` 仍带各槽的 `if_ver` | commit 按实际写入槽数推进 `set_ver`，各写入槽 `ver` 加 1 |
| `alarm.profile.set` | `if_profile_rev` 取当前全表修订版 | `profile_rev` 加 1 |

三个版本均由设备持久化生成，溢出时回 `34`。本地网页、蓝牙或控制台修改可推进设备版本。`code=9` 时保留平台草稿，按返回的槽版本、套版本或档案修订版拉取设备当前值，展示差异。以设备值为当前镜像，用户明确确认重新提交才使用最新前提和新 ID。切勿自动换成最新前提重试。

## 4. 离线排队

只排尚未发布且有可信基线的意图，持久化原版本前提、创建时间和到期时间。默认 TTL 为 **300 000 ms（5 min）**，按平台 UTC 的 `now >= expires_at` 判定。上线先重取 caps、完成对账，再按 SN 串行检查每项的 TTL、能力和原前提，通过后才分配新 ID 并发布。过期或冲突时停止下发，并在前端显示终态。每次成功写入可能让后续待发项基线过期。已发写入中途掉线走结果未知与对账流程。Clean Session 下 broker 不承担业务离线队列。

## 5. 记录、分页和批量替换

- 围栏 UI 用 WGS-84 十进制度 JSON 视图，写 `fence.put` 时按协议附录编码 `24 + 16×N` 字节的记录、标准 base64 和全记录 CRC-32/IEEE。按设备允许的点数、类型和长度校验，隐式闭合。首尾按 `1e−7` 度量化，编码前去除重复闭合点。P2 避免下发跨日界线（经度跨度超过 180°）的围栏。
- `fence.get` 从第 0 页读起，后续页带首页的非零 `ver` 作 `if_ver`。逐页核对连续 `page` 及相同的 `slot/ver/set_ver/crc/pages`。各页分别 base64 解码，按顺序拼原始字节，校验完整长度、CRC 和字段后再使用。页容量为 `3 * floor((max_up_bytes - 152) / 4)` B。版本冲突或跨页元数据不一致时，丢弃部分记录并重新对账，从第 0 页重读。
- 批量替换从一致的整套版本与各槽前提出发，先按 caps 检查所有拟发报文。用本会话未用过的非零 u32 `txn` 调用 `fence.sync.begin`，`count` 为最终应保留的槽数（0 清空整套）。对每个应保留槽，包括内容未改的槽，以 `fence.put` 带 `txn`、`slot`、`if_ver`、`rec`、`crc` 各暂存一次。暂存不变更可见镜像，再用 `fence.sync.commit` 原子替换整套，未暂存的原占用槽会清空。按 commit 返回的 `set_ver/items` 对账。只有设备宣告完整事务能力才启用批量操作。
- `fence.sync.abort` 可撤销暂存。设备侧断开 MQTT、重启或 60 s 无有效暂存进展会释放事务。平台重连或重启后先对账，再决定是否使用新 `txn`。`5 BUSY` 时可中止已知旧事务或等待超时，`8` 表示事务无效，`9` 表示前提冲突，`35` 为数量不符（少暂存可在事务有效期内补全后用新 ID 提交）。提交结果丢失时重读整套，禁止在未知快照上续写。

## 6. 事件、校时、遥测与远程报警

- `evt` 为 QoS 1 非保留业务通知。`fence.changed` 用 `scope`、`set_ver` 与 `src` 触发幂等对账，单槽事件还带 `slot/ver`。`dev.boot` 重新核对设备快照，`net` 用于诊断恢复，`dev.ca` 报告 CA3 MQTT 候选试连结果（`applied` 与失败 `reason`）。事件可能重复或丢失，上线及周期性对账仍需运行。`fence.alarm` 记录 `slot/ver/type/state/alarm/position`，仅在有效定位触发边界变化时产生；v1.1 在设备 RAM 中以 8 槽环形缓冲跨断线/重连暂存（离线超过 8 条覆盖最旧项），仅在收到 QoS 1 PUBACK 后出队，降低短时 4G 抖动导致的丢事件风险。
- `ts` 是 Unix 毫秒 UTC。平台经 NTP 校准后可在新请求附 `ts`，同 ID 重发保留原值。设备对有效新请求采样，授时优先级为 GNSS、服务器、浏览器。事件的 `ts` 和 `ts_src` 成对出现，无可靠设备时间时用平台接收时间记录。此字段不作为鉴权或防重放窗口，也不调整证书、事务计时或报警判定。
- **结构化遥测（`p2/<SN>/telemetry`，QoS 0，非保留）**：必填 `v`（1）、`fix`、`alarm`（0|1|2）、`set_ver`、`profile_rev`；可选（无效或未知时省略）`net_rtk`（0|1）、`lat`、`lon`、`alt_m`、`sats`、`soc`（0..100）、`charging`（0|1）、`csq`（0..31）、`gga`（有效且通过门控的原始 NMEA GGA）。`set_ver`/`profile_rev` 可提示对账，但不替代 `fence.list` 核对。
- **远程报警（`alarm.remote`）**：设备在 `dev.caps.ops` 宣告 `alarm.remote` 后，平台通过标准请求 `args:{"active":0|1}`（严格整数）触发或解除服务端报警指示。同 ID 重试受 8 条 RAM 缓存幂等保护；每次新的 `active:1` 刷新 10 分钟安全超时，`active:0` 立即停止。
- **历史兼容说明**：v1.1 固件已移除旧版 ThingsBoard `v1/devices/me/telemetry` 与 `v1/devices/<SN>`。仅在过渡期需兼容未升级的旧设备（或缺少 `ops/limits/fw` 的 N3a 旧 `dev.caps`）时保留旧通道与 ACL；确认全量迁移后撤销旧 ACL。
