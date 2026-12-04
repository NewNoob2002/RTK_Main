# 设备 ↔ 服务器 MQTT 电子围栏通信接口文档（v1.0.1）

适用基线：冻结协议 [mqtt_fence_protocol.md](../../protocol/mqtt_fence_protocol.md) v1.0.1、P2 v1.41（ESP32 + EC600U）。Schema 与校验向量见 `RTK_main/docs/protocol/mqtt/`。

---

## 1. 连接、TLS 1.2 与主题

- **协议**：MQTT 3.1.1，Clean Session = `true`，Keep Alive = `60 s`。
- **传输**：**仅 TLS 1.2**（端口 `8883`，1883 仅隔离调试）。IP 直连证书须同时含 `DNS:<IP>`、`IP:<IP>` SAN 及 `keyUsage=critical,digitalSignature`（有 EKU 时含 `serverAuth`）；域名连接含 `DNS:<host>`。
- **身份**：设备使用 `mqtt.client_id`、`mqtt.user` 和 `mqtt.pass` 连接。N3d 起平台可为设备分配 Client ID 和 Username（各 ≤15 B），两项各自留空或填写本机 SN 时使用 SN。平台保证 Client ID 在 broker 内唯一，每个 Username 只绑定一个设备 SN。服务器用独立账号与唯一 Client ID。
- **主题标识**：业务主题、LWT 和遥测 `client_id` 使用登记 SN。SN 是单一主题段，禁 `/`、`+`、`#`、NUL，预留 `me` 和服务账号名。
- **包长限制**：以整个 UTF-8 MQTT payload 字节数计，按 `dev.caps.limits` 执行（P2 实测：下行 ≤ `1500 B`，上行 ≤ `1024 B`，`max_inflight = 1`）。

| 主题 | 方向 | QoS | Retain | 说明 |
| --- | --- | ---: | --- | --- |
| `p2/<SN>/req` | 服务器 → 设备 | 1 | **否** | 下行请求（broker 须禁止/清理 retain） |
| `p2/<SN>/resp` | 设备 → 服务器 | 1 | 否 | 上行应答 |
| `p2/<SN>/evt` | 设备 → 服务器 | 1 | 否 | 设备事件推送 |
| `p2/<SN>/online` | 设备/LWT → 服务器 | 1 | **是** | `{"online":true}` / LWT `{"online":false}` |
| `v1/devices/me/telemetry` | 设备 → 服务器 | 0 | 否 | 旧版兼容遥测（仅诊断/提示，不可用于鉴权） |
| `v1/devices/<SN>` | 服务器 → 设备 | 1 | 否 | 旧版兼容 `warning` 下行（无信封） |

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
| `4` | `CRC_MISMATCH` | `rec` 的 CRC-32/IEEE 不匹配 |
| `5` | `BUSY` | 在途或批量暂存事务已占用 |
| `6` | `STORAGE_FAIL` | 设备存储失败；标记结果未知并重读对账 |
| `7` | `NOT_AUTHORIZED` | 设备策略拒绝 |
| `8` | `TXN_INVALID` | 批量事务不存在/超时(60 s)/已结束/会话不符 |
| `9` | `VERSION_CONFLICT` | 前提版本冲突；`data` 返回设备当前版本，**禁止自动换前提覆盖** |
| `10` | `PAYLOAD_TOO_LARGE` | 超过 `max_down_bytes` 或 `max_up_bytes` |
| `32` | `NOT_FOUND` | 目标槽为空 |
| `33` | `DUPLICATE_NAME` | 围栏名（原始 UTF-8 字节）与另一槽重复 |
| `34` | `REVISION_EXHAUSTED` | `ver`/`set_ver`/`profile_rev` 达 `UINT32_MAX` |
| `35` | `TXN_COUNT_MISMATCH` | 暂存唯一槽数与 `begin.count` 不符 |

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

## 4. 操作接口定义（12 项已冻结）

### 4.1 `dev.caps`（上线能力协商，必先调用）

```json
// req
{"v":1,"id":1001,"op":"dev.caps","args":{},"ts":1796282400000}
// resp
{"v":1,"id":1001,"code":0,"msg":"ok","data":{
  "fw":"3.1.0","proto":[1],
  "ops":[{"op":"dev.caps","ver":1},{"op":"dev.status","ver":1},{"op":"fence.list","ver":1},{"op":"fence.get","ver":1},{"op":"fence.put","ver":1},{"op":"fence.patch","ver":1},{"op":"fence.del","ver":1},{"op":"fence.sync.begin","ver":1},{"op":"fence.sync.commit","ver":1},{"op":"fence.sync.abort","ver":1},{"op":"alarm.profile.get","ver":1},{"op":"alarm.profile.set","ver":1}],
  "limits":{"max_down_bytes":1500,"max_up_bytes":1024,"slots":10,"max_points":40,"types":16,"sounds":1,"max_inflight":1}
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
| `resp.data.limits` | `sounds` | int | 支持的蜂鸣音型数（P2 为 `1`，仅 `sound=0`） |
| `resp.data.limits` | `max_inflight` | int | 允许的最大并发未结请求数（P2 为 `1`） |

注：若收到缺 `ops/limits/fw` 的旧设备（N3a）回复，关闭围栏与档案写入。

### 4.2 `dev.status`（设备状态快照）

```json
// req
{"v":1,"id":1002,"op":"dev.status","args":{}}
// resp
{"v":1,"id":1002,"code":0,"msg":"ok","data":{"net":"online","fix":"fixed","set_ver":12,"alarm":0,"profile_rev":2}}
```

| 位置 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- |
| `resp.data` | `net` | string | 网络状态，应答时固定 `"online"` |
| `resp.data` | `fix` | string | GNSS 定位状态：`none` / `single` / `dgps` / `float` / `fixed` |
| `resp.data` | `set_ver` | u32 | 设备当前整套围栏修订号（单调递增，用于判断是否需对账） |
| `resp.data` | `alarm` | int | 当前综合围栏报警状态：`0` 正常、`1` 报警、`2` 无定位 |
| `resp.data` | `profile_rev` | u32 | （可选，支持档案时返回）报警档案全表修订号 |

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
| `sound` | int | 音型索引（`0..limits.sounds-1`，P2 固定 `0`） |
| `blink_ms` | int\|null | LED 闪烁周期：`null` 设备默认节奏、`0` 常亮、`100..2000` 毫秒周期 |
| `motor` | int | 振动开关：`0` 关 / `1` 开（实际输出与围栏记录开关取交集） |

---

## 5. 设备事件与兼容消息

### 5.1 事件（`p2/<SN>/evt`，QoS 1，无 retain）

公共字段：`v`（固定 `1`）、`evt`（事件名）、可选成对时间戳 `ts`（Unix ms UTC）+ `ts_src`（`gnss` / `server` / `browser`，无可靠设备时间时同时省略，平台记接收时间）。

```json
// 1) fence.changed：单槽变更 / 整套事务变更
{"v":1,"evt":"fence.changed","scope":"slot","slot":0,"ver":4,"set_ver":8,"src":"web","ts":1796282431387,"ts_src":"server"}
{"v":1,"evt":"fence.changed","scope":"set","set_ver":9,"src":"mqtt"}
// 2) fence.alarm：围栏进出报警（仅有效定位触发）
{"v":1,"evt":"fence.alarm","slot":0,"ver":4,"type":0,"state":"enter","alarm":1,"position":{"lat":31.23,"lon":121.47},"ts":1796282435000,"ts_src":"gnss"}
// 3) dev.boot：开机首次订阅完成
{"v":1,"evt":"dev.boot","fw":"3.1.0","set_ver":8,"profile_rev":2}
// 4) net：断线 >=60s 恢复后
{"v":1,"evt":"net","since_ms":65000}
```

| `evt` | 关键字段说明 |
| --- | --- |
| `fence.changed` | `scope`: `"slot"`（附 `slot`/`ver`）或 `"set"`；`set_ver`: 变更后整套版本；`src`: 写入来源（`web`/`bt`/`mqtt`/`console`）。平台据此幂等触发对账。 |
| `fence.alarm` | `slot`/`ver`/`type`: 触发槽与档案；`state`: `"enter"`/`"exit"`；`alarm`: 该槽当前报警态 `0/1`；`position`: WGS-84 `{lat, lon}`。 |
| `dev.boot` | `fw`: 固件版本；`set_ver`/`profile_rev`: 当前版本，提示平台核对快照。 |
| `net` | `since_ms`: 本次断线持续时长（ms，≥60000）。 |

### 5.2 在线态与旧版兼容通道

- **`p2/<SN>/online`**（retain）：`{"online":true}`（上线）/ `{"online":false}`（正常下线或 LWT 遗嘱）。
- **`v1/devices/me/telemetry`**（设备→平台，QoS 0）：
  `{"gga":"$GPGGA,...","warn_status":"0","client_id":"1826M0056","fence_set_ver":7,"profile_rev":2,"net_rtk":1}`
  - `gga`（可选）：最新有效 NMEA GGA 句；`warn_status`：字符串 `"0"`正常 / `"1"`报警 / `"2"`无定位；`client_id`：自报 SN（不可用于鉴权）；`fence_set_ver` / `profile_rev`（可选）：版本刷新提示；`net_rtk`（可选）：4G RTK 差分状态 `0/1`。
- **`v1/devices/<SN>`**（平台→设备，QoS 1）：
  `{"params":{"warning":"1","warning_precision":"4.0"}}`
  - `warning`：`"1"` 触发服务端报警 / `"2"` 解除；`warning_precision`：无符号十进制精度阈值字符串。

---

## 6. 预留接口：CA 证书管理（规划中，暂未启用）

当前设备 CA 由编译期 `CONFIG_RTK_MQTT_CA_PEM` 嵌入固件，拨号成功后在建链状态机里按内容哈希上传至 EC600U UFS（已有则复用）。为满足客户私有 broker / 证书轮换需求，在已预留的 `cfg.*` 域占位以下接口（**未在 v1.0.1 冻结，后续固件实现并在 `dev.caps.ops` 宣告后启用**）：

```json
// 1) 查询当前 CA 元信息
{"v":1,"id":2001,"op":"cfg.ca.get","args":{"target":"mqtt"}}
{"v":1,"id":2001,"code":0,"msg":"ok","data":{"target":"mqtt","source":"builtin","sha256":"<hex>","size":1284,"pending_sha256":null}}

// 2) 下发新 CA（支持分片，验签通过后写 NVS，重连验证成功再提交，失败回滚旧 CA）
{"v":1,"id":2002,"op":"cfg.ca.set","args":{"target":"mqtt","sha256":"<hex>","page":0,"pages":2,"pem_b64":"<chunk>"}}
{"v":1,"id":2002,"code":0,"msg":"ok","data":{"target":"mqtt","sha256":"<hex>","staged":true,"applied":false}}

// 3) 恢复内置默认 CA
{"v":1,"id":2003,"op":"cfg.ca.reset","args":{"target":"mqtt"}}
{"v":1,"id":2003,"code":0,"msg":"ok","data":{"target":"mqtt","source":"builtin","sha256":"<hex>"}}
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `target` | string | 证书用途，预留 `"mqtt"`（后续如支持 NTRIP over TLS 可扩展 `"ntrip"`） |
| `source` | string | 当前生效 CA 来源：`"builtin"`（固件内置）或 `"nvs"`（客户自定义） |
| `sha256` | string | 完整 PEM 内容的 64 位小写 SHA-256 十六进制串（用于校验与 UFS 复用标识） |
| `size` | int | 当前 CA PEM 字节数（合法范围 `1–4096 B`） |
| `pending_sha256` | string\|null | 正在暂存/待重连验证的新 CA 摘要，无则 `null` |
| `page` / `pages` / `pem_b64` | int/string | 分片页号（从 `0` 起）、总页数及当前分片 PEM 的标准 base64 |
| `staged` / `applied` | bool | `staged`：分片已收齐暂存；`applied`：重连验证通过并已切换生效 |

- 本地安全兜底通道：设备 Wi-Fi Web / 蓝牙 / 控制台同步预留 CA 导入与复位，避免远端切错 CA 后失联。
- 服务端侧 TLS 1.2 参考接口已预留于 `server/fence-test/src/mqttTls.ts`（环境变量 `MQTT_CA_FILE`、`MQTT_CERT_FILE`、`MQTT_KEY_FILE`、`MQTT_TLS_SERVERNAME`、`MQTT_TLS_REJECT_UNAUTHORIZED`，最低版本固定 `TLSv1.2`）。

---

## 7. 后端平台待实现与完善需求清单

> `server/fence-test` 仅作联调与一致性验收参考，公司生产平台需按以下清单实现：

### 必须完成（上线前）
1. **TLS 1.2 与 broker 安全**：broker 仅开 TLS 1.2（8883），证书满足 §1 SAN 要求，禁止 `req` retain，测试与生产使用独立 CA。用户名为 SN 时可用 `p2/%u/#` 模板。自定义账号按登记 SN 逐账号绑定 ACL，参见 [平台指南 §1](PLATFORM-GUIDE.md#1-配置-broker-和设备身份)。
2. **账号、权限与审计**：多用户、RBAC（只读/编辑/管理员）、SSO、操作审计日志、登录限速、凭证进密钥管理（不落库/日志/导出）。
3. **设备注册与凭证生命周期**：SN 白名单与合法性校验、broker 账号/ACL 自动签发与吊销、SN 复用/换板时清理镜像基线与离线队列。
4. **生产持久化与多实例串行**：替换 SQLite 为生产库，分表存镜像/冲突/离线队列/事件/流水并设保留策略；多实例下保证单 SN 下发串行与 `id` 持久化单调递增。
5. **协议核心闭环**：上线 `dev.caps` → `fence.list` → 按需 `fence.get` 全量对账；周期对账与对账异常告警；`code=9` 冲突保留草稿并由用户确认（禁止自动覆盖）；离线队列默认 300 s TTL、上线对账校验前提后再下发。
6. **坐标系转换**：线路固定 **WGS-84**；若公司前端底图为 GCJ-02/BD-09，必须在前端完成双向转换。

### 建议新增（体验与验收）
- 批量替换事务 UI（仅设备宣告 `fence.sync.*` 时开放）、前端多边形前置校验（3–40 点/首尾重合/跨日界线）、报警档案 0–15 编辑与业务类型名映射、`fence.alarm` 地图高亮与事件时间线、多设备分组下发、CI 接入 conformance 双向验收（测服务器 12/12、测设备 31/31）。

### 平台无法修改（需走固件/协议流程）
- 冻结线路契约、P2 硬件上限（10 槽 / 40 点 / 16 Type / 1 音型 / 下行 1500 B / 上行 1024 B / `max_inflight=1`）、设备版本归属、EC600U 仅 TLS 1.2、运行期 CA 更新与 mTLS（见 §6）。
