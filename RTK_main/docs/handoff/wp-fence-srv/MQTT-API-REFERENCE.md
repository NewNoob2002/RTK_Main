# 设备 ↔ 服务器 MQTT 电子围栏通信接口文档（v1.0.1 + CA3 + v1.1）

适用基线：冻结协议 [mqtt_fence_protocol.md](../../protocol/mqtt_fence_protocol.md) v1.0.1、[CA3 扩展](../../protocol/mqtt/ca3/README.md)、[v1.1 扩展](../../protocol/mqtt/v1_1/README.md)，硬件 P2 v1.41（ESP32 + EC600U）。Schema 与校验向量见 `RTK_main/docs/protocol/mqtt/`。

---

## 1. 连接、TLS 1.2 与主题

- **协议**：标准 MQTT 3.1.1，Clean Session = `true`，Keep Alive = `60 s`（设备显式发送 `AT+QMTCFG="keepalive",2,60`）。v1.1 固件已移除 ThingsBoard 兼容路径（`mqtt.tb` / `autoTb` / `genAlarm` 及 `v1/devices/*`）。
- **传输**：**仅 TLS 1.2**（端口 `8883`，1883 仅隔离调试）。IP 直连证书须同时含 `DNS:<IP>`、`IP:<IP>` SAN 及 `keyUsage=critical,digitalSignature`（有 EKU 时含 `serverAuth`）；域名连接含 `DNS:<host>`。设备不再内置 CA，首次连接前须经网页 `/ca` 或蓝牙 `0x34` 导入，后续支持 CA3 远程轮换（见 §6）。
- **身份**：设备使用 `mqtt.client_id`、`mqtt.user` 和 `mqtt.pass` 连接。v1.1 起经网页、控制台或 NVS 配置的 `mqtt.client_id` 和 `mqtt.user` 支持 **0–63 B** 可见 ASCII（`0x21..0x7E`，排除 `"`、`\`、`;`、`,`），两项各自留空或填写本机 SN 时使用 SN（蓝牙 `0x33` 沿用 ≤15 B + NUL 或精确 16 B SN，配置超过 16 B 时 `0x33` 查询回全零）。平台保证 Client ID 在 broker 内唯一，每个 Username 只绑定一个设备 SN。服务器用独立账号与唯一 Client ID。
- **主题标识**：业务主题与 LWT 始终使用登记 SN。SN 是单一主题段，禁 `/`、`+`、`#`、NUL，预留 `me` 和服务账号名。
- **包长限制**：以整个 UTF-8 MQTT payload 字节数计，按 `dev.caps.limits` 执行（P2 实测：下行 ≤ `1500 B`，上行 ≤ `1024 B`，`max_inflight = 1`）。

| 主题 | 方向 | QoS | Retain | 说明 |
| --- | --- | ---: | --- | --- |
| `p2/<SN>/req` | 服务器 → 设备 | 1 | **否** | 下行请求，设备**唯一订阅主题**（broker 须禁止/清理 retain） |
| `p2/<SN>/resp` | 设备 → 服务器 | 1 | 否 | 上行应答 |
| `p2/<SN>/evt` | 设备 → 服务器 | 1 | 否 | 设备事件推送 |
| `p2/<SN>/online` | 设备/LWT → 服务器 | 1 | **是** | `{"online":true}` / LWT `{"online":false}` |
| `p2/<SN>/telemetry` | 设备 → 服务器 | 0 | 否 | v1.1 结构化周期遥测（见 §5.2） |

---

## 2. 公共信封、重试与错误码

- **编码**：UTF-8 JSON 无 BOM，拒绝重复键；整数为十进制（无引号/小数/指数）；空对象用 `{}`；忽略未知字段。
- **重试与幂等**：每 SN 单写入者，持久化递增 `id`；同在线会话 10 s 超时用**同 `id` + 同载荷**重发，最多 3 次；设备 RAM 缓存最近 8 条终态应答（`fence.get` 至少保最近 `max_inflight` 条完整载荷）。掉线或重试耗尽标结果未知并重对账，禁止盲目重发。

### 公共请求 / 应答信封字段

| 方向 | 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | :---: | --- |
| 请求 | `v` | int | 是 | 协议主版本，固定 `1` |
| 请求 | `id` | u32 | 是 | 每台设备单调递增的请求 ID（用于应答匹配与幂等去重） |
| 请求 | `op` | string | 是 | 操作名（见 §4） |
| 请求 | `args` | object | 是 | 操作参数对象，无参数时传 `{}` |
| 请求 | `ts` | int | 否 | 服务器当前 Unix 毫秒 UTC（NTP 校准后附带，用于设备校时；重试保持原值） |
| 应答 | `v` | int | 是 | 协议主版本，固定 `1` |
| 应答 | `id` | u32 | 是 | 对应请求的 `id` |
| 应答 | `code` | int | 是 | 结果码，`0` 成功，非零失败（程序按 `code` 分支） |
| 应答 | `msg` | string | 是 | 人类可读说明（成功固定 `"ok"`，仅供显示/日志） |
| 应答 | `data` | object | 是 | 应答数据；一般错误为 `{}`，版本冲突（`code=9`）时返回设备当前版本上下文 |

### 结果码（`code`）

| code | 名称 | 触发场景与处理 |
| ---: | --- | --- |
| `0` | `OK` | 成功 |
| `1` | `BAD_REQUEST` | 信封/必填项/类型/base64/字段组合非法 |
| `2` | `UNSUPPORTED` | `v` 或 `op` 不支持 |
| `3` | `OUT_OF_RANGE` | 数值超协议或 `caps.limits`（如点数/槽号/页号/坐标/首尾重合） |
| `4` | `CRC_MISMATCH` | `rec` 的 CRC-32/IEEE 不匹配，或 `cfg.ca.set` 完整 PEM 的 SHA-256 不符 |
| `5` | `BUSY` | 在途请求、批量暂存事务或 CA 上传会话已占用 |
| `6` | `STORAGE_FAIL` | 设备存储失败；标记结果未知并重读对账 |
| `7` | `NOT_AUTHORIZED` | 设备策略拒绝（如非 TLS 会话调用 `cfg.ca.set/reset`） |
| `8` | `TXN_INVALID` | 批量事务或 CA 分片会话不存在/错序/参数变化/超时(60 s)/已结束 |
| `9` | `VERSION_CONFLICT` | 前提版本冲突；`data` 返回设备当前版本，**禁止自动换前提覆盖** |
| `10` | `PAYLOAD_TOO_LARGE` | 超过 `max_down_bytes` 或 `max_up_bytes` |
| `32` | `NOT_FOUND` | 目标围栏槽或 CA 槽为空 |
| `33` | `DUPLICATE_NAME` | 围栏名（原始 UTF-8 字节）与另一槽重复 |
| `34` | `REVISION_EXHAUSTED` | `ver`/`set_ver`/`profile_rev` 达 `UINT32_MAX` |
| `35` | `TXN_COUNT_MISMATCH` | 暂存唯一槽数与 `begin.count` 不符 |
| `64` | `CA_PARSE_FAIL` | `cfg.ca.set`：不是有效 PEM 证书或 X.509 解析失败 |
| `65` | `CA_NOT_CA` | `cfg.ca.set`：证书不是 CA（缺少 `basicConstraints CA:TRUE`） |
| `66` | `CA_EXPIRED` | `cfg.ca.set`：证书链中任一证书已过期或尚未生效 |

---

## 3. 围栏二进制记录格式（`rec` / `crc`）

总长 `24 + 16×N` 字节（`N` 为顶点数，P2 限 `3–40` 点，40 点 = `664 B`，base64 = `888 B`），标准 base64（带 `=`、无空白），`crc` 为全记录 `CRC-32/IEEE`（u32 十进制，同 `zlib.crc32`）：

| 偏移 | 字节 | 含义 |
| --- | ---: | --- |
| `0..15` | 16 | `name`：非空 UTF-8，1–16 字节，剩余填 `0x00` |
| `16..19` | 4 | `enable`, `led_warn`, `beep_warn`, `motor_warn`（各 `0/1`） |
| `20` | 1 | `warn_type`：`1`=区域内报警，`2`=区域外报警 |
| `21` | 1 | `N`：顶点数（`3..limits.max_points`） |
| `22` | 1 | `type`：报警档案编号（`0..limits.types-1`，P2 为 `0–15`） |
| `23` | 1 | 保留，固定 `0` |
| `24+16n` | 16 | 第 `n` 点：`lat`（float64 LE，`[-90,90]`）+ `lon`（float64 LE，`[-180,180]`），WGS-84 十进制度 |

规则：隐式闭合，首末点按 `1e-7°` 量化后不得重合；P2 不支持经度跨度 >180° 的多边形。完整 TS/伪代码编解码见 [mqtt_fence_protocol.md 附录 A/B](../../protocol/mqtt_fence_protocol.md#L344-L454)。

---

## 4. 操作接口定义（12 项基础 + 2 项 v1.1 + §6 的 3 项 CA3，共 17 项）

### 4.1 `dev.caps`（上线能力协商，必先调用）

```json
// req
{"v":1,"id":1001,"op":"dev.caps","args":{},"ts":1796282400000}
// resp
{"v":1,"id":1001,"code":0,"msg":"ok","data":{
  "fw":"V3.1.2","proto":[1],
  "ops":[
    {"op":"dev.caps","ver":1},{"op":"dev.status","ver":1},
    {"op":"fence.list","ver":1},{"op":"fence.get","ver":1},
    {"op":"fence.put","ver":1},{"op":"fence.patch","ver":1},
    {"op":"fence.del","ver":1},{"op":"fence.sync.begin","ver":1},
    {"op":"fence.sync.commit","ver":1},{"op":"fence.sync.abort","ver":1},
    {"op":"alarm.profile.get","ver":1},{"op":"alarm.profile.set","ver":1},
    {"op":"alarm.profile.list","ver":1},{"op":"alarm.remote","ver":1},
    {"op":"cfg.ca.get","ver":1},{"op":"cfg.ca.set","ver":1},{"op":"cfg.ca.reset","ver":1}
  ],
  "limits":{"max_down_bytes":1500,"max_up_bytes":1024,"slots":10,"max_points":40,"types":16,"sounds":4,"max_inflight":1}
}}
```

| 位置 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- |
| `resp.data` | `fw` | string | 设备固件版本号 |
| `resp.data` | `proto` | int[] | 设备支持的信封主版本列表（v1 为 `[1]`） |
| `resp.data` | `ops` | object[] | 已支持操作清单，每项含 `op`（操作名）与 `ver`（修订号）；**未宣告的操作不得下发** |
| `resp.data.limits` | `max_down_bytes` | int | 单条下行 `req` 整个 UTF-8 payload 上限（P2 为 `1500`） |
| `resp.data.limits` | `max_up_bytes` | int | 单条上行 `resp` 整个 UTF-8 payload 上限（P2 为 `1024`） |
| `resp.data.limits` | `slots` | int | 围栏总槽数（P2 为 `10`，合法槽号 `0..slots-1`） |
| `resp.data.limits` | `max_points` | int | 单围栏最大顶点数（P2 为 `40`） |
| `resp.data.limits` | `types` | int | 支持的报警档案类型数（P2 为 `16`，合法 `type` `0..types-1`） |
| `resp.data.limits` | `sounds` | int | 支持的音型数（P2 为 `4`，`sound=0..3`；板载蜂鸣器单音，外置喇叭区分四种音型）（2026-12-13 更新：随 G9 外置喇叭，`kLimitsSounds` 已提至 4，见 ADR-0027；该改动在 `integ/v2-foundation`，尚未合入 `main`） |
| `resp.data.limits` | `max_inflight` | int | 允许的最大并发未结请求数（P2 为 `1`） |

注：若收到缺 `ops/limits/fw` 的旧设备（N3a）回复，关闭围栏与档案写入。

### 4.2 `dev.status`（设备状态快照，v1.1 向后兼容扩展）

```json
// req
{"v":1,"id":1002,"op":"dev.status","args":{}}
// resp（v1.1，未知的可选字段省略）
{"v":1,"id":1002,"code":0,"msg":"ok","data":{
  "net":"online","fix":"fixed","set_ver":12,"alarm":0,"profile_rev":2,
  "soc":87,"charging":0,"csq":24,"uptime_s":3605,"net_rtk":1,"remote_alarm":0
}}
```

| 位置 | 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | :---: | --- |
| `resp.data` | `net` | string | 是 | 网络状态，应答时固定 `"online"` |
| `resp.data` | `fix` | string | 是 | GNSS 定位状态：`none` / `single` / `dgps` / `float` / `fixed` |
| `resp.data` | `set_ver` | u32 | 是 | 设备当前整套围栏修订号（单调递增，用于判断是否需对账） |
| `resp.data` | `alarm` | int | 是 | 当前综合围栏报警状态：`0` 正常、`1` 报警、`2` 无定位 |
| `resp.data` | `profile_rev` | u32 | v1.1 必发 | 报警档案全表修订号（基础协议可选，v1.1 始终返回） |
| `resp.data` | `soc` | int | 否（v1.1） | 电池电量百分比 `0..100`（未知时省略） |
| `resp.data` | `charging` | int | 否（v1.1） | 充电状态：`0` 未充电 / `1` 充电中（未知时省略） |
| `resp.data` | `csq` | int | 否（v1.1） | 蜂窝信号强度 `0..31`（未知或 99 时省略） |
| `resp.data` | `uptime_s` | u32 | 否（v1.1） | 设备开机运行时长（秒，未知时省略） |
| `resp.data` | `net_rtk` | int | 否（v1.1） | 4G NTRIP RTK 差分状态：`0` 否 / `1` 是（未知时省略） |
| `resp.data` | `remote_alarm` | int | 否（v1.1） | 服务端远程报警当前激活状态：`0` 未激活 / `1` 激活中（未知时省略） |

### 4.3 `fence.list`（全量槽目录与版本摘要）

```json
// req
{"v":1,"id":1003,"op":"fence.list","args":{}}
// resp
{"v":1,"id":1003,"code":0,"msg":"ok","data":{"set_ver":12,"items":[
  {"slot":0,"ver":4,"crc":1392259686},
  {"slot":1,"ver":2},
  {"slot":2,"ver":0}
]}}
```

| 位置 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- |
| `resp.data` | `set_ver` | u32 | 整套围栏当前修订号 |
| `resp.data` | `items` | object[] | 按 `slot` 升序返回全部 `slots` 个槽的摘要 |
| `items[]` | `slot` | int | 槽索引（`0..slots-1`） |
| `items[]` | `ver` | u32 | 该槽当前版本号（空槽保留删除后的 tombstone 版本，初始空槽为 `0`） |
| `items[]` | `crc` | u32 | **存在表示该槽已占用**（可为 `0`），为记录 CRC-32/IEEE；**省略表示该槽为空** |

### 4.4 `fence.get`（单槽读取，支持分页）

```json
// req（首页 page 可省默认为 0；第 2 页起必须带首页返回的 ver 作 if_ver）
{"v":1,"id":1004,"op":"fence.get","args":{"slot":0,"page":0}}
{"v":1,"id":1005,"op":"fence.get","args":{"slot":0,"page":1,"if_ver":4}}
// resp
{"v":1,"id":1004,"code":0,"msg":"ok","data":{"slot":0,"ver":4,"set_ver":12,"crc":1392259686,"rec":"<page0_b64>","page":0,"pages":2}}
// 空槽错误
{"v":1,"id":1006,"code":32,"msg":"not found","data":{}}
```

| 位置 | 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | :---: | --- |
| `req.args` | `slot` | int | 是 | 要读取的槽索引（`0..slots-1`） |
| `req.args` | `page` | int | 否 | 页号，从 `0` 开始，省略等同 `0` |
| `req.args` | `if_ver` | u32 | 条件 | `page >= 1` 时**必填**，填首页返回的 `ver`（防止跨页读期间被改写） |
| `resp.data` | `slot` | int | 是 | 槽索引 |
| `resp.data` | `ver` | u32 | 是 | 该槽当前版本号 |
| `resp.data` | `set_ver` | u32 | 是 | 整套围栏当前版本号 |
| `resp.data` | `crc` | u32 | 是 | **整条完整记录**的 CRC-32/IEEE（所有页值相同） |
| `resp.data` | `rec` | string | 是 | 当前页原始字节的标准 base64（页原始容量 `3 * floor((max_up_bytes - 152) / 4)` B） |
| `resp.data` | `page` / `pages` | int | 是 | 当前页号（`0..pages-1`）与总页数（单页时 `page:0, pages:1`） |

重组规则：逐页核对 `slot/ver/set_ver/crc/pages` 一致且 `page` 连续，分别 base64 解码拼接原始字节后校验总长与 `crc`；跨页读完须重查 `fence.list` 确认快照未变。

### 4.5 `fence.put`（单槽新建/替换，或批量事务暂存）

```json
// req（直接写入：向空槽写也须带其 tombstone ver；带 txn 时仅暂存不改可见镜像）
{"v":1,"id":1007,"op":"fence.put","args":{"slot":1,"if_ver":2,"crc":1392259686,"rec":"<full_b64>"}}
// resp（直接写入）
{"v":1,"id":1007,"code":0,"msg":"ok","data":{"slot":1,"ver":3,"set_ver":13}}
// resp（带 txn 暂存）
{"v":1,"id":1008,"code":0,"msg":"ok","data":{"txn":100,"slot":1}}
// 版本冲突（code=9）
{"v":1,"id":1007,"code":9,"msg":"version conflict","data":{"slot":1,"ver":5,"set_ver":15}}
```

| 位置 | 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | :---: | --- |
| `req.args` | `slot` | int | 是 | 目标槽索引（`0..slots-1`） |
| `req.args` | `if_ver` | u32 | 是 | 乐观锁前提：期望的当前槽版本（写空槽也要传其 tombstone `ver`） |
| `req.args` | `crc` | u32 | 是 | 完整二进制记录的 CRC-32/IEEE |
| `req.args` | `rec` | string | 是 | 完整二进制记录的标准 base64（v1 不支持分段写，整包 ≤ `max_down_bytes`） |
| `req.args` | `txn` | u32 | 否 | 批量事务号；省略=直接落盘，携带=暂存到已开启的事务中 |
| `resp.data` | `slot` / `ver` / `set_ver` | int/u32 | 直接写 | 写入后的槽号、新槽版本（+1）与新整套版本（+1） |
| `resp.data` | `txn` / `slot` | u32/int | 事务暂存 | 已暂存的事务号与槽号（不推进版本） |
| `conflict` | `slot` / `ver` / `set_ver` | int/u32 | `code=9` | 设备当前槽版本与整套版本，供平台拉取差异并由用户确认 |

### 4.6 `fence.patch`（单槽元数据局部修改，坐标不变）

```json
// req
{"v":1,"id":1009,"op":"fence.patch","args":{"slot":0,"if_ver":4,"enable":0,"type":2}}
// resp
{"v":1,"id":1009,"code":0,"msg":"ok","data":{"slot":0,"ver":5,"set_ver":14}}
```

| 位置 | 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | :---: | --- |
| `req.args` | `slot` / `if_ver` | int/u32 | 是 | 已占用槽索引与当前槽版本前提（空槽且前提匹配时回 `32`） |
| `req.args` | `name` | string | 可选* | 新围栏名（非空 UTF-8，≤16 字节，全套唯一） |
| `req.args` | `enable` / `led_warn` / `beep_warn` / `motor_warn` | int | 可选* | 启用与声光振开关（`0` 关 / `1` 开） |
| `req.args` | `warn_type` | int | 可选* | 报警类型：`1` 区域内报警 / `2` 区域外报警 |
| `req.args` | `type` | int | 可选* | 报警档案编号（`0..limits.types-1`） |
| `resp.data` | `slot` / `ver` / `set_ver` | int/u32 | 是 | 修改后的槽号、新槽版本与新整套版本（设备自动重算 CRC） |

*注：7 个可选元数据字段至少传 1 个。

### 4.7 `fence.del`（单槽清空）

```json
// req
{"v":1,"id":1010,"op":"fence.del","args":{"slot":0,"if_ver":5}}
// resp
{"v":1,"id":1010,"code":0,"msg":"ok","data":{"slot":0,"ver":6,"set_ver":15}}
```

| 位置 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- |
| `req.args` | `slot` / `if_ver` | int/u32 | 要清空的已占用槽索引与当前槽版本前提 |
| `resp.data` | `slot` / `ver` / `set_ver` | int/u32 | 清空后的新 tombstone `ver`（+1，**不清零**）与新 `set_ver`（+1，**不清零**） |

### 4.8 `fence.sync.begin` / `fence.sync.commit` / `fence.sync.abort`（整套原子批量替换）

```json
// 1) begin
{"v":1,"id":1011,"op":"fence.sync.begin","args":{"txn":100,"if_set_ver":15,"count":2}}
{"v":1,"id":1011,"code":0,"msg":"ok","data":{"txn":100}}
// 2) 对每个待保留槽发 fence.put（带 txn、slot、if_ver、rec、crc）
// 3) commit
{"v":1,"id":1014,"op":"fence.sync.commit","args":{"txn":100}}
{"v":1,"id":1014,"code":0,"msg":"ok","data":{"set_ver":18,"items":[{"slot":0,"ver":7},{"slot":1,"ver":4},{"slot":2,"ver":1}]}}
// 4) abort
{"v":1,"id":1015,"op":"fence.sync.abort","args":{"txn":100}}
{"v":1,"id":1015,"code":0,"msg":"ok","data":{"txn":100}}
```

| 操作 | 位置 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- | --- |
| `begin` | `req.args` | `txn` | u32 | 本会话未用过的非零事务号 |
| `begin` | `req.args` | `if_set_ver` | u32 | 整套当前版本前提（冲突回 `code=9, data:{set_ver}`） |
| `begin` | `req.args` | `count` | int | 提交后最终保留的槽数（`0..slots`，`0` 表示清空整套） |
| `commit` | `req.args` | `txn` | u32 | 要提交的事务号；未暂存的原占用槽会被原子清空 |
| `commit` | `resp.data` | `set_ver` | u32 | 提交后的新整套版本（按实际写入/清空槽数一次性递增） |
| `commit` | `resp.data` | `items` | object[] | 本次所有发生变更的槽（含被清空的槽），按 `slot` 升序给出 `{slot, ver}` |
| `abort` | `req.args` | `txn` | u32 | 撤销并释放暂存事务 |

约束：设备仅 1 个暂存事务，60 s 无有效暂存进展 / 设备断线 / 重启自动释放；平台重连后禁止续用旧 `txn`，须先对账。

### 4.9 `alarm.profile.get` / `alarm.profile.set`（报警档案 0–15）

```json
// get
{"v":1,"id":1016,"op":"alarm.profile.get","args":{"type":0}}
{"v":1,"id":1016,"code":0,"msg":"ok","data":{"type":0,"profile_rev":2,"mode":1,"sound":0,"blink_ms":null,"motor":1}}
// set
{"v":1,"id":1017,"op":"alarm.profile.set","args":{"type":0,"if_profile_rev":2,"mode":1,"sound":0,"blink_ms":500,"motor":1}}
{"v":1,"id":1017,"code":0,"msg":"ok","data":{"type":0,"profile_rev":3}}
// 冲突（code=9）
{"v":1,"id":1017,"code":9,"msg":"version conflict","data":{"profile_rev":4}}
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `type` | int | 档案类型编号（`0..limits.types-1`，对应围栏记录的 `type` 字段） |
| `profile_rev` / `if_profile_rev` | u32 | 报警档案全表修订号（`set` 必传当前值作前提，成功后 +1） |
| `mode` | int | 输出模式：`0` 全部关闭、`1` 声光、`2` 仅声、`3` 仅光 |
| `sound` | int | 音型索引（`0..limits.sounds-1`，P2 为 `0..3`） |
| `blink_ms` | int\|null | LED 闪烁周期：`null` 设备默认节奏、`0` 常亮、`100..2000` 毫秒周期 |
| `motor` | int | 振动开关：`0` 关 / `1` 开（实际输出与围栏记录开关取交集） |

### 4.10 `alarm.profile.list`（v1.1：单次读取全部报警档案）

```json
// req
{"v":1,"id":1018,"op":"alarm.profile.list","args":{}}
// resp（按 type 0..15 升序返回全部 limits.types 项，单包严格 ≤ 1024 B）
{"v":1,"id":1018,"code":0,"msg":"ok","data":{
  "profile_rev":2,
  "items":[
    {"type":0,"mode":1,"sound":0,"blink_ms":null,"motor":1},
    {"type":1,"mode":2,"sound":0,"blink_ms":0,"motor":0}
  ]
}}
```

- 仅当 `dev.caps.ops` 宣告 `alarm.profile.list`（`ver:1`）时调用；旧设备返回 `2 UNSUPPORTED`。
- `items` 按 `type` 从 `0` 严格递增返回全部 `limits.types`（P2 为 16）条档案，各字段取值域与 §4.9 `alarm.profile.get` 一致。
- 允许错误码：`1`、`2`、`6`、`7`、`10`。

### 4.11 `alarm.remote`（v1.1：服务端远程报警控制）

替代旧版无信封下行 `v1/devices/<SN>`，驱动设备服务端报警指示。

```json
// req（active 必须为严格整数 0 或 1）
{"v":1,"id":1019,"op":"alarm.remote","args":{"active":1}}
// resp
{"v":1,"id":1019,"code":0,"msg":"ok","data":{"active":1}}
```

- `args.active` 为严格整数 `0`（停止）或 `1`（激活）；缺失或非整数类型（如 `"1"`、`true`）返回 `1 BAD_REQUEST`，整数越界返回 `3 OUT_OF_RANGE`。
- 同 `id` 重试受设备 8 条 RAM 终态缓存幂等保护；每次新的 `active:1` 启动或刷新 **10 分钟安全超时**（防止平台失联长鸣），`active:0` 立即停止。
- 允许错误码：`1`、`2`、`3`、`5`、`7`、`10`。

---

## 5. 设备事件、在线态与结构化遥测

### 5.1 事件（`p2/<SN>/evt`，QoS 1，无 retain）

公共字段：`v`（固定 `1`）、`evt`（事件名）、可选成对时间戳 `ts`（Unix ms UTC）+ `ts_src`（`gnss` / `server` / `browser`，无可靠设备时间时同时省略，平台记接收时间）。

```json
// 1) fence.changed：单槽变更 / 整套事务变更
{"v":1,"evt":"fence.changed","scope":"slot","slot":0,"ver":4,"set_ver":8,"src":"web","ts":1796282431387,"ts_src":"server"}
{"v":1,"evt":"fence.changed","scope":"set","set_ver":9,"src":"mqtt"}
// 2) fence.alarm：围栏进出报警（仅有效定位触发，8 槽 RAM 环跨断线暂存，QoS 1 PUBACK 后出队）
{"v":1,"evt":"fence.alarm","slot":0,"ver":4,"type":0,"state":"enter","alarm":1,"position":{"lat":31.23,"lon":121.47},"ts":1796282435000,"ts_src":"gnss"}
// 3) dev.boot：开机首次订阅完成
{"v":1,"evt":"dev.boot","fw":"V3.1.2","set_ver":8,"profile_rev":2}
// 4) net：断线 >=60s 恢复后
{"v":1,"evt":"net","since_ms":65000}
// 5) dev.ca：CA3 MQTT 候选试连结算结果（见 §6）
{"v":1,"evt":"dev.ca","target":"mqtt","sha256":"<64位小写hex>","applied":false,"reason":"tls"}
```

| `evt` | 关键字段说明 |
| --- | --- |
| `fence.changed` | `scope`: `"slot"`（附 `slot`/`ver`）或 `"set"`；`set_ver`: 变更后整套版本；`src`: 写入来源（`web`/`bt`/`mqtt`/`console`）。平台据此幂等触发对账。 |
| `fence.alarm` | `slot`/`ver`/`type`: 触发槽与档案；`state`: `"enter"`/`"exit"`；`alarm`: 该槽当前报警态 `0/1`；`position`: WGS-84 `{lat, lon}`。v1.1 在设备 RAM 维护 8 槽环形缓冲跨断线/重连（离线超 8 条覆盖最旧项），仅在收到 QoS 1 PUBACK 后出队，防止发送失败或短暂 4G 抖动丢报警。 |
| `dev.boot` | `fw`: 固件版本；`set_ver`/`profile_rev`: 当前版本，提示平台核对快照。 |
| `net` | `since_ms`: 本次断线持续时长（ms，≥60000）。 |
| `dev.ca` | `target`: `"mqtt"`；`sha256`: 候选摘要；`applied`: `true/false`；`applied=false` 时必附 `reason`（`tls`/`mqtt`/`timeout`/`storage`/`aborted`），`applied=true` 时省略。 |

### 5.2 在线态与结构化遥测

- **`p2/<SN>/online`**（QoS 1，retain=true）：`{"online":true}`（上线）/ `{"online":false}`（正常下线或 LWT 遗嘱）。
- **`p2/<SN>/telemetry`**（v1.1，设备 → 平台，QoS 0，retain=false，按 `mqtt.interval` 上报，单包 ≤ 1024 B）：
  ```json
  {"v":1,"fix":"fixed","alarm":0,"set_ver":12,"profile_rev":2,"net_rtk":1,"lat":31.230416,"lon":121.473701,"alt_m":12.345,"sats":24,"soc":87,"charging":0,"csq":24,"gga":"$GNGGA,..."}
  ```

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | :---: | --- |
| `v` | int | 是 | 协议主版本，固定 `1` |
| `fix` | string | 是 | GNSS 定位状态：`none` / `single` / `dgps` / `float` / `fixed` |
| `alarm` | int | 是 | 综合围栏报警状态：`0` 正常、`1` 报警、`2` 无定位 |
| `set_ver` | u32 | 是 | 整套围栏修订号 |
| `profile_rev` | u32 | 是 | 报警档案全表修订号 |
| `net_rtk` | int | 否 | 4G NTRIP RTK 差分状态：`0` / `1` |
| `lat` / `lon` | number | 否 | WGS-84 纬度 `[-90,90]`、经度 `[-180,180]`（定位有效时上报） |
| `alt_m` | number | 否 | 海拔高（米，定位有效时上报） |
| `sats` | int | 否 | 参与解算卫星数 `0..255`（定位有效时上报） |
| `soc` | int | 否 | 电池电量百分比 `0..100`（未知时省略） |
| `charging` | int | 否 | 充电状态：`0` / `1`（未知时省略） |
| `csq` | int | 否 | 蜂窝信号强度 `0..31`（未知或 99 时省略） |
| `gga` | string | 否 | 原始 NMEA GGA 语句（无 `\r\n`；有效且通过 GGA 门控时上报） |

> **历史兼容说明**：v1.1 固件仅使用标准 MQTT，已完全移除旧版 ThingsBoard 通道 `v1/devices/me/telemetry` 与 `v1/devices/<SN>`（由 `p2/<SN>/telemetry` 与 `alarm.remote` 替代）。仅在现场混跑旧版 v1.0.x 固件期间按需保留旧 ACL。

---

## 6. CA 证书管理：`cfg.ca.*`（CA3 扩展，已实现）

详见完整规范 [docs/protocol/mqtt/ca3/README.md](../../protocol/mqtt/ca3/README.md) 与 Schema `ca3.json`。设备不再内置 CA，首次连接前经本地网页 `/ca` 或蓝牙 `0x34` 导入；上线后若 `dev.caps.ops` 宣告 `cfg.ca.get`、`cfg.ca.set`、`cfg.ca.reset`（各 `ver:1`），平台即可启用远程查询与轮换（旧设备返回 `2 UNSUPPORTED`）。所有 `set` 与 `reset` **仅接受于已通过服务端证书校验的活动 TLS 会话**。

```json
// 1) 查询当前 CA 摘要与元数据（不返回 PEM 原文）
{"v":1,"id":2001,"op":"cfg.ca.get","args":{"target":"mqtt"}}
{"v":1,"id":2001,"code":0,"msg":"ok","data":{"target":"mqtt","state":"valid","sha256":"<64位小写hex>","size":1284,"not_after":"2036-11-22","cn":"RTK MQTT Test CA","pending_sha256":null}}
// 空槽查询（mqtt 仍返回 pending_sha256:null，省略证书元数据）
{"v":1,"id":2001,"code":0,"msg":"ok","data":{"target":"mqtt","state":"none","pending_sha256":null}}

// 2) 分片下发新 CA（每页原文 768 B，尾页为剩余字节，pages=ceil(size/768)，1..6 页）
{"v":1,"id":2002,"op":"cfg.ca.set","args":{"target":"mqtt","sha256":"<64位小写hex>","size":1284,"page":0,"pages":2,"pem_b64":"<chunk0>"}}
{"v":1,"id":2002,"code":0,"msg":"ok","data":{"target":"mqtt","sha256":"<64位小写hex>","staged":false,"applied":false}}
{"v":1,"id":2003,"op":"cfg.ca.set","args":{"target":"mqtt","sha256":"<64位小写hex>","size":1284,"page":1,"pages":2,"pem_b64":"<chunk1>"}}
// MQTT 末页暂存成功 staged=true, applied=false；NTRIP/HTTP 末页持久化成功 staged=false, applied=true
{"v":1,"id":2003,"code":0,"msg":"ok","data":{"target":"mqtt","sha256":"<64位小写hex>","staged":true,"applied":false}}

// 3) 删除目标的自定义 CA（空槽返回 32 NOT_FOUND）
{"v":1,"id":2004,"op":"cfg.ca.reset","args":{"target":"ntrip"}}
{"v":1,"id":2004,"code":0,"msg":"ok","data":{"target":"ntrip"}}
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `target` | string | 证书目标：`mqtt`、`ntrip`、`http` |
| `state` | string | `none`（未导入）/ `valid`（有效）/ `expired`（过期或未生效）/ `time_unknown`（设备无 GNSS UTC 时间） |
| `sha256` | string | 完整原始 PEM 的 64 位小写 SHA-256 十六进制串（`set` 每页须一致，作会话标识） |
| `size` | int | 完整原始 PEM 字节数（`1–4096 B`） |
| `not_after` / `cn` | string | 证书链最早到期日（UTC `YYYY-MM-DD`）与第一张证书的 Subject CN（`state="none"` 时省略） |
| `pending_sha256` | string\|null | 仅 `mqtt` 目标返回；无候选或在线正常查询时为 `null` |
| `page` / `pages` / `pem_b64` | int/string | 页号从 `0` 起（`0..5`），固定原文页长 768 B，尾页为剩余字节，标准 base64，整包 ≤ `1500 B` |
| `staged` / `applied` | bool | 非末页为 `false/false`；MQTT 末页暂存为 `true/false`；NTRIP/HTTP 末页落盘为 `false/true` |

- **MQTT 两段提交与回滚**：末页通过摘要、PEM/X.509/CA/有效期校验后写入 `mqtt_new` 并在旧链路发 QoS 1 应答；收到末页 PUBACK 后开启 60 s 试连窗口，使用候选 CA 完成 TLS + CONNECT + 订阅确认才提交正式槽并发布 `online:true`，否则自动回滚旧 CA。恢复在线后发 `p2/<SN>/evt` 的 `dev.ca` 事件（含 `applied` 及失败 `reason`）；事件缺失时以新 ID 调用 `cfg.ca.get` 对账。
- **上传会话与重置**：须从第 0 页顺序上传；错序、会话参数变化、断线或 60 s 无有效进展自动丢弃未完成上传。删除无预装 CA 固件的 MQTT 自定义 CA 后须通过网页 `/ca` 或蓝牙 `0x34` 本地恢复，平台操作前应二次确认。
- **服务端 TLS 1.2 参考**：`server/fence-test/src/mqttTls.ts`（环境变量 `MQTT_CA_FILE`、`MQTT_CERT_FILE`、`MQTT_KEY_FILE`、`MQTT_TLS_SERVERNAME`、`MQTT_TLS_REJECT_UNAUTHORIZED`，最低版本固定 `TLSv1.2`）。

---

## 7. 后端平台待实现与完善需求清单

> `server/fence-test` 仅作联调与一致性验收参考，公司生产平台需按以下清单实现：

### 必须完成（上线前）
1. **TLS 1.2 与 broker 安全**：broker 仅开 TLS 1.2（8883），证书满足 §1 SAN 要求，禁止 `req` retain，测试与生产使用独立 CA。用户名为 SN 时可用 `p2/%u/#` 模板；自定义账号（最长 63 B）按登记 SN 逐账号绑定 `req/resp/evt/online/telemetry` ACL，参见 [平台指南 §1](PLATFORM-GUIDE.md#1-配置-broker-和设备身份)。
2. **账号、权限与审计**：多用户、RBAC（只读/编辑/管理员）、SSO、操作审计日志、登录限速、凭证进密钥管理（不落库/日志/导出）。
3. **设备注册与凭证生命周期**：SN 白名单与合法性校验、broker 账号/ACL 自动签发与吊销、SN 复用/换板时清理镜像基线与离线队列。
4. **生产持久化与多实例串行**：替换 SQLite 为生产库，分表存镜像/冲突/离线队列/事件/流水并设保留策略；多实例下保证单 SN 下发串行与 `id` 持久化单调递增。
5. **协议核心闭环**：上线 `dev.caps` → `dev.status` → `fence.list` → 按需 `fence.get` 全量对账（支持 `alarm.profile.list` 时优先单次拉取全表）；周期对账与对账异常告警；`code=9` 冲突保留草稿并由用户确认（禁止自动覆盖）；离线队列默认 300 s TTL、上线对账校验前提后再下发。
6. **坐标系转换**：线路固定 **WGS-84**；若公司前端底图为 GCJ-02/BD-09，必须在前端完成双向转换。

### 建议新增（体验与验收）
- 批量替换事务 UI（仅设备宣告 `fence.sync.*` 时开放）、前端多边形前置校验（3–40 点/首尾重合/跨日界线）、报警档案 0–15 编辑与业务类型名映射、`alarm.remote` 远程报警控制、`p2/<SN>/telemetry` 与扩展 `dev.status` 设备健康监控、`cfg.ca.*` 远程证书轮换、`fence.alarm` 地图高亮与事件时间线、多设备分组下发、CI 接入 conformance 双向验收。

### 平台无法修改（需走固件/协议流程）
- 冻结线路契约、P2 硬件上限（10 槽 / 40 点 / 16 Type / 1 音型 / 下行 1500 B / 上行 1024 B / `max_inflight=1`）、设备版本归属、EC600U 仅 TLS 1.2、双向 TLS（mTLS，未实现）。
