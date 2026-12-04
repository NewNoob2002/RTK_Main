# P2 RTK 设备软件对接手册

固件 V3.1.0 · 2026-12-04 · 适用硬件 P2 v1.41（ESP32 4 MB Flash + EC600U 4G）

本手册分三部分：第一部分是 Nav App 需要修改或确认的事项，第二部分是设备与服务器之间的 MQTT 接口，附录是随附测试固件的升级与验证方法。

## 0. 随附测试固件

| 项 | 值 |
| --- | --- |
| 版本 | `V3.1.0`（源码 `main@224f94d`，ESP-IDF v6.1） |
| 内置 MQTT CA | 测试 VPS 自签 CA，`CN=RTK MQTT Test CA`，有效期至 2036-11-22。只能连接测试 VPS `34.150.68.236:8883`，连生产 broker 需换 CA 重新编译 |
| 镜像大小 | 1,809,302 B |

| 文件 | 用途 | SHA-256 |
| --- | --- | --- |
| `rtk_main-V3.1.0-224f94d-ota.bin` | 网页 OTA 上传，也是串口烧录的应用镜像 | `65ce4225…1fc5a77b`（完整值见 `SHA256SUMS`） |
| `serial/bootloader.bin` 等 3 个文件 | 串口烧录新板或补 bootloader | 见 `SHA256SUMS` |
| `builtin-mqtt-ca.pem` | 固件内置的 CA，用于 broker 侧核对证书链 | 见 `SHA256SUMS` |

本版相对上一交付的变化：

| 变化 | 影响谁 |
| --- | --- |
| 蓝牙 0x33（Nav“物联网平台”页）接入设备真实 MQTT 配置，增加 CA 扩展字节 | App |
| MQTT 请求响应加快，中位数 `fence.list` 327→251 ms、`fence.get` 309→239 ms、`fence.patch` 516→452 ms，协议不变 | 平台 |
| 控制台 `mqtt status` 可区分建链/TLS 失败（`open:5`）与认证失败（`conn:5`） | 平台联调排错 |

---

# 第一部分 Nav App 修改需求

面向 Nav App（`com.singularxyz.singularnav` 2.0.0）。帧格式、`sender`/`type`、CRC 沿用现有手机 SPP 帧协议，不变。

## 1.1 修改需求清单

| 编号 | 级别 | 需求 | 设备侧现状 |
| --- | --- | --- | --- |
| APP-01 | 必须 | 围栏名称限制 16 个 UTF-8 字节（中文约 5 字），输入时提示 | 超长截断或拒绝 |
| APP-02 | 必须 | 导出 JSON 去掉末项后的多余逗号（当前标准解析器报 `Illegal trailing comma`） | — |
| APP-06 | 必须 | 物联网平台页 Client_ID / Username 可编辑，各 ≤15 B；留空或填 SN 表示使用 SN | N3d 起两项可读写，平台保证一机一号 |
| APP-11 | 必须 | 密码输入限制 15 B；超长时提示“请在网页配置中设置” | 超长回 `02 02` |
| APP-12 | 建议 | 0x33 查询改发 `01`，取 89 B 应答，按 `ca_state` 显示 CA 状态 | 本版 `ca_state` 恒为 0 |
| APP-03 | 建议 | 删除围栏可直接发码 5，不必先发码 4 | 码 4、码 5 都支持 |
| APP-04 | 建议 | 导入围栏统一发十进制度 | 已兼容度分，但存在误判 |
| APP-05 | 建议 | 按失败原因码显示文案 | 原因码随后续协议扩展给出 |
| APP-07 | 建议 | TLS 开关（默认开，端口 8883/1883 联动） | 网页/控制台已支持，需扩展 0x33 |
| APP-08 | 建议 | 上报间隔 1–3600 s，默认 5 s | 同上 |
| APP-09 | 建议 | 显示 MQTT 失败原因（无 4G、建链/TLS 失败、认证失败） | 设备已能区分，传输方式待定 |
| APP-10 | 建议 | 进入围栏页、从后台回到前台时重新查询围栏 | 服务器可经 MQTT 远程改围栏，App 缓存可能过期；每次查询都返回最新数据 |

## 1.2 物联网平台页：0x33

0x33 已接入设备真实的 MQTT 配置，与网页、控制台共用一份。旧 86 B 布局不变，新增 3 个扩展字节。

| 偏移 | 字节数 | 字段 | 查询应答 | 设置 |
| --- | ---: | --- | --- | --- |
| 0 | 1 | enable | 当前开关 | 0 或 1 |
| 1 | 1 | status | MQTT 在线为 1，其余为 0 | 忽略 |
| 2 | 16 | Client_ID | 有效 CONNECT Client ID，留空回 SN，补零 | N3d 起写 `mqtt.client_id`（≤15 B），全零保留，写 SN 恢复默认 |
| 18 | 16 | Username | 有效 CONNECT Username，留空回 SN，补零 | N3d 起写 `mqtt.user`（≤15 B），全零保留，写 SN 恢复默认 |
| 34 | 16 | Pwd | 全零（不回读密码） | 最多 15 B，NUL 结尾；全零表示不修改 |
| 50 | 32 | ip | broker 地址，补零；超过 31 B 时回全零 | 最多 31 B，NUL 结尾；全零表示不修改 |
| 82 | 4 | port | 小端 u32，如 8883 = `B3 22 00 00` | 小端 u32，1–65535 |
| 86 | 1 | ext_ver | 1 | 扩展设置时必须为 1 |
| 87 | 1 | ca_flags | bit0 = `ca_custom` | bit0 选自定义 CA，其余位须为 0 |
| 88 | 1 | ca_state | 0 未导入，1 有效，2 过期或无效；本版恒为 0 | 忽略 |

- **查询**：空载荷回 86 B（兼容 2.0.0）；载荷首字节为 `01` 时回 89 B。
- **设置**：接受 86、88、89 B。86 B 设置不改动 `ca_custom`。写入 Flash 成功后回 `01 01`；任一字段非法回 `02 02`，整组不生效。
- Client ID、Username、地址和密码字段可整栏填零以保留原值，或填以 NUL 结尾的有效字符串。首字节为 0 而后面还有非零字节时，整帧拒绝。Client ID 或 Username 的 16 B 字段逐字节等于本机 SN 时视为使用 SN，其余满 16 B 无 NUL 的身份值使整帧拒绝。
- `ca_custom=1` 要求设备已导入有效 CA。本版还没有 CA 上传通道，所以一律回 `02 02`。
- TLS 开关和上报间隔目前只能在网页或控制台设置。
- N3c 已用 Nav 2.0.0 真机确认物联网平台页显示及配置断电保持，N3d 身份字段待 HIL。

## 1.3 进入网页配置：0x28

SET 负载 8 B，`[0]=1` 时设备回 `01 01`，约 250 ms 后重启进入 Wi-Fi 网页配置模式，热点 `P2-<SN>`，地址 `192.168.10.12`。查询回 `[0]=0`（蓝牙模式下恒为 0），`[1..4]` 为 SoftAP IP。App 可据此提示用户连接热点，进行网页 OTA 升级。

## 1.4 待确认：分包上传 CA（草案，未实现）

为支持客户私有 broker，计划新增蓝牙消息分包上传 CA（PEM 最大 4,096 B，单帧载荷上限 1,024 B）。暂定消息号 0x34。

| 子命令 | 负载 | 说明 |
| --- | --- | --- |
| `0x00` INFO | 查询 | 回 `ca_state`、SHA-256、到期时间、CN |
| `0x01` BEGIN | 总长 u16（≤4096）+ CRC32 | 开始会话 |
| `0x02` DATA | 偏移 u16 + 长度 u16（≤512）+ 数据 | 顺序写入 |
| `0x03` END | — | 校验 CRC 与 PEM 后写入 Flash |
| `0x04` DELETE | — | 删除自定义 CA，回到内置 CA |

会话 30 s 无数据或蓝牙断开即作废。上传成功后，App 再用 0x33 设置 `ca_custom=1`。

## 1.5 请 App 回复

1. 0x34 是否可用作分包上传 CA 的消息号，是否与 App 现有消息冲突。
2. MQTT 失败原因（APP-09）是否需要经 0x33 扩展返回，App 打算怎样展示。
3. APP-01、APP-02、APP-06、APP-11 四项必须修改的排期。

---

# 第二部分 MQTT 平台接口（v1.0.1）

## 2.1 连接、TLS 与主题

- **协议**：MQTT 3.1.1，Clean Session = `true`，Keep Alive = `60 s`。
- **传输**：仅 TLS 1.2（端口 `8883`；1883 仅限隔离调试）。IP 直连时证书须同时含 `DNS:<IP>`、`IP:<IP>` SAN 及 `keyUsage=critical,digitalSignature`（有 EKU 时含 `serverAuth`）；域名连接须含 `DNS:<host>`。
- **身份**：默认使用 SN 和配置口令。N3d 起可配置平台分配的 Client ID 和 Username（各 ≤15 B，留空或填本机 SN 时使用 SN）。每个 Client ID 在 broker 内唯一，每个 Username 只绑定一个 SN 的 ACL。服务器用独立账号与唯一 Client ID。业务主题、LWT 和遥测 `client_id` 使用登记 SN。
- **包长**：按整个 UTF-8 payload 字节数计，以 `dev.caps.limits` 为准（P2：下行 ≤ `1500 B`，上行 ≤ `1024 B`，`max_inflight = 1`）。

| 主题 | 方向 | QoS | Retain | 说明 |
| --- | --- | ---: | --- | --- |
| `p2/<SN>/req` | 服务器 → 设备 | 1 | **否** | 下行请求（broker 须禁止/清理 retain） |
| `p2/<SN>/resp` | 设备 → 服务器 | 1 | 否 | 上行应答 |
| `p2/<SN>/evt` | 设备 → 服务器 | 1 | 否 | 设备事件 |
| `p2/<SN>/online` | 设备/LWT → 服务器 | 1 | **是** | `{"online":true}` / LWT `{"online":false}` |
| `v1/devices/me/telemetry` | 设备 → 服务器 | 0 | 否 | 旧版兼容遥测（仅供诊断，不可用于鉴权） |
| `v1/devices/<SN>` | 服务器 → 设备 | 1 | 否 | 旧版兼容 `warning` 下行（无信封） |

## 2.2 公共信封、重试与错误码

- **编码**：UTF-8 JSON，无 BOM，拒绝重复键；整数为十进制（无引号、小数、指数）；空对象用 `{}`；忽略未知字段。
- **重试与幂等**：每个 SN 只允许一个写入者，`id` 持久化并单调递增；同一在线会话内 10 s 超时后，用**同 `id` + 同载荷**重发，最多 3 次。设备在 RAM 中缓存最近 8 条终态应答。掉线或重试耗尽时，把结果标为未知并重新对账，禁止盲目重发。

| 方向 | 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | :---: | --- |
| 请求 | `v` | int | 是 | 协议主版本，固定 `1` |
| 请求 | `id` | u32 | 是 | 每台设备单调递增的请求 ID（应答匹配与幂等去重） |
| 请求 | `op` | string | 是 | 操作名（见 2.4） |
| 请求 | `args` | object | 是 | 操作参数，无参数时传 `{}` |
| 请求 | `ts` | int | 否 | 服务器当前 Unix 毫秒 UTC，用于设备校时；重试保持原值 |
| 应答 | `v` | int | 是 | 固定 `1` |
| 应答 | `id` | u32 | 是 | 对应请求的 `id` |
| 应答 | `code` | int | 是 | `0` 成功，非零失败（程序按 `code` 分支） |
| 应答 | `msg` | string | 是 | 人类可读说明（成功固定 `"ok"`） |
| 应答 | `data` | object | 是 | 应答数据；一般错误为 `{}`，`code=9` 时返回设备当前版本 |

| code | 名称 | 触发场景与处理 |
| ---: | --- | --- |
| `0` | `OK` | 成功 |
| `1` | `BAD_REQUEST` | 信封、必填项、类型、base64 或字段组合非法 |
| `2` | `UNSUPPORTED` | `v` 或 `op` 不支持 |
| `3` | `OUT_OF_RANGE` | 数值超出协议或 `caps.limits`（点数、槽号、页号、坐标、首尾重合等） |
| `4` | `CRC_MISMATCH` | `rec` 的 CRC-32/IEEE 不匹配 |
| `5` | `BUSY` | 有在途请求或批量事务占用 |
| `6` | `STORAGE_FAIL` | 设备存储失败；标记结果未知并重读对账 |
| `7` | `NOT_AUTHORIZED` | 设备策略拒绝 |
| `8` | `TXN_INVALID` | 批量事务不存在、超时（60 s）、已结束或会话不符 |
| `9` | `VERSION_CONFLICT` | 前提版本冲突；`data` 返回设备当前版本，**禁止自动换前提覆盖** |
| `10` | `PAYLOAD_TOO_LARGE` | 超过 `max_down_bytes` 或 `max_up_bytes` |
| `32` | `NOT_FOUND` | 目标槽为空 |
| `33` | `DUPLICATE_NAME` | 围栏名（原始 UTF-8 字节）与另一槽重复 |
| `34` | `REVISION_EXHAUSTED` | `ver`/`set_ver`/`profile_rev` 达到 `UINT32_MAX` |
| `35` | `TXN_COUNT_MISMATCH` | 暂存的槽数与 `begin.count` 不符 |

## 2.3 围栏二进制记录（`rec` / `crc`）

总长 `24 + 16×N` 字节（`N` 为顶点数，P2 为 3–40 点；40 点 = 664 B，base64 后 888 B）。`rec` 用标准 base64（带 `=`，无空白）；`crc` 是整条记录的 CRC-32/IEEE（u32 十进制，与 `zlib.crc32` 相同）。

| 偏移 | 字节 | 含义 |
| --- | ---: | --- |
| `0..15` | 16 | `name`：非空 UTF-8，1–16 字节，剩余填 `0x00` |
| `16..19` | 4 | `enable`、`led_warn`、`beep_warn`、`motor_warn`（各 `0/1`） |
| `20` | 1 | `warn_type`：`1` 区域内报警，`2` 区域外报警 |
| `21` | 1 | `N`：顶点数（`3..limits.max_points`） |
| `22` | 1 | `type`：报警档案编号（`0..limits.types-1`，P2 为 0–15） |
| `23` | 1 | 保留，固定 `0` |
| `24+16n` | 16 | 第 `n` 点：`lat`（float64 LE，`[-90,90]`）+ `lon`（float64 LE，`[-180,180]`），WGS-84 十进制度 |

多边形隐式闭合，首末点按 `1e-7°` 量化后不得重合；P2 不支持经度跨度超过 180° 的多边形。

## 2.4 操作接口（12 项）

### dev.caps：上线能力协商（必须先调用）

```json
// req
{"v":1,"id":1001,"op":"dev.caps","args":{},"ts":1796282400000}
// resp
{"v":1,"id":1001,"code":0,"msg":"ok","data":{
  "fw":"3.1.0","proto":[1],
  "ops":[{"op":"dev.caps","ver":1},{"op":"dev.status","ver":1},
         {"op":"fence.list","ver":1},{"op":"fence.get","ver":1},
         {"op":"fence.put","ver":1},{"op":"fence.patch","ver":1},
         {"op":"fence.del","ver":1},{"op":"fence.sync.begin","ver":1},
         {"op":"fence.sync.commit","ver":1},{"op":"fence.sync.abort","ver":1},
         {"op":"alarm.profile.get","ver":1},{"op":"alarm.profile.set","ver":1}],
  "limits":{"max_down_bytes":1500,"max_up_bytes":1024,"slots":10,
            "max_points":40,"types":16,"sounds":1,"max_inflight":1}
}}
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `fw` | string | 设备固件版本号 |
| `proto` | int[] | 支持的信封主版本（v1 为 `[1]`） |
| `ops` | object[] | 已支持的操作，每项含 `op` 与 `ver`；**未宣告的操作不得下发** |
| `limits.max_down_bytes` | int | 单条下行 payload 上限（P2 为 1500） |
| `limits.max_up_bytes` | int | 单条上行 payload 上限（P2 为 1024） |
| `limits.slots` | int | 围栏总槽数（P2 为 10，槽号 `0..slots-1`） |
| `limits.max_points` | int | 单围栏最大顶点数（P2 为 40） |
| `limits.types` | int | 报警档案类型数（P2 为 16） |
| `limits.sounds` | int | 蜂鸣音型数（P2 为 1，仅 `sound=0`） |
| `limits.max_inflight` | int | 最大并发未结请求数（P2 为 1） |

若应答缺少 `ops`、`limits` 或 `fw`（旧固件），平台应关闭围栏与档案写入功能。

### dev.status：设备状态快照

```json
{"v":1,"id":1002,"op":"dev.status","args":{}}
{"v":1,"id":1002,"code":0,"msg":"ok","data":{"net":"online","fix":"fixed","set_ver":12,"alarm":0,"profile_rev":2}}
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `net` | string | 应答时固定 `"online"` |
| `fix` | string | GNSS 定位状态：`none` / `single` / `dgps` / `float` / `fixed` |
| `set_ver` | u32 | 整套围栏修订号（单调递增，用于判断是否需要对账） |
| `alarm` | int | 综合围栏报警状态：`0` 正常、`1` 报警、`2` 无定位 |
| `profile_rev` | u32 | 报警档案全表修订号（支持档案时返回） |

### fence.list：全部槽的目录与版本

```json
{"v":1,"id":1003,"op":"fence.list","args":{}}
{"v":1,"id":1003,"code":0,"msg":"ok","data":{"set_ver":12,"items":[
  {"slot":0,"ver":4,"crc":1392259686},{"slot":1,"ver":2},{"slot":2,"ver":0}]}}
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `set_ver` | u32 | 整套围栏当前修订号 |
| `items` | object[] | 按 `slot` 升序返回全部槽 |
| `items[].slot` | int | 槽号 |
| `items[].ver` | u32 | 槽版本（空槽保留删除后的版本，初始为 0） |
| `items[].crc` | u32 | **存在即表示槽已占用**（值可为 0）；省略表示空槽 |

### fence.get：读取单槽（分页）

```json
// 首页 page 可省略；第 2 页起必须带首页返回的 ver 作 if_ver
{"v":1,"id":1004,"op":"fence.get","args":{"slot":0,"page":0}}
{"v":1,"id":1005,"op":"fence.get","args":{"slot":0,"page":1,"if_ver":4}}
{"v":1,"id":1004,"code":0,"msg":"ok","data":{"slot":0,"ver":4,"set_ver":12,
  "crc":1392259686,"rec":"<page0_b64>","page":0,"pages":2}}
// 空槽
{"v":1,"id":1006,"code":32,"msg":"not found","data":{}}
```

| 位置 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- |
| `args` | `slot` | int | 槽号 |
| `args` | `page` | int | 页号，从 0 开始，可省略 |
| `args` | `if_ver` | u32 | `page >= 1` 时必填，填首页返回的 `ver` |
| `data` | `slot` / `ver` / `set_ver` | int/u32 | 槽号、槽版本、整套版本 |
| `data` | `crc` | u32 | 整条记录的 CRC（各页相同） |
| `data` | `rec` | string | 当前页原始字节的 base64（每页原始容量 `3 × floor((max_up_bytes − 152) / 4)` B） |
| `data` | `page` / `pages` | int | 当前页号与总页数（单页为 `0` / `1`） |

重组：逐页核对 `slot/ver/set_ver/crc/pages` 一致且 `page` 连续，各页 base64 解码后拼接，校验总长与 `crc`；读完后重查 `fence.list`，确认期间没有被改写。

### fence.put：新建或替换单槽，或在批量事务中暂存

```json
// 直接写入（写空槽也须带它当前的 ver）
{"v":1,"id":1007,"op":"fence.put","args":{"slot":1,"if_ver":2,"crc":1392259686,"rec":"<full_b64>"}}
{"v":1,"id":1007,"code":0,"msg":"ok","data":{"slot":1,"ver":3,"set_ver":13}}
// 带 txn 暂存
{"v":1,"id":1008,"code":0,"msg":"ok","data":{"txn":100,"slot":1}}
// 版本冲突
{"v":1,"id":1007,"code":9,"msg":"version conflict","data":{"slot":1,"ver":5,"set_ver":15}}
```

| 位置 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- |
| `args` | `slot` | int | 目标槽号（必填） |
| `args` | `if_ver` | u32 | 期望的当前槽版本（必填，乐观锁） |
| `args` | `crc` | u32 | 完整记录的 CRC（必填） |
| `args` | `rec` | string | 完整记录的 base64（必填；不支持分段写，整包 ≤ `max_down_bytes`） |
| `args` | `txn` | u32 | 可选；省略即直接落盘，携带则暂存到已开启的事务 |
| `data` | `slot` / `ver` / `set_ver` | int/u32 | 直接写入后的槽号、新槽版本（+1）、新整套版本（+1） |
| `data` | `txn` / `slot` | u32/int | 事务暂存时返回，不推进版本 |

### fence.patch：只改元数据，坐标不变

```json
{"v":1,"id":1009,"op":"fence.patch","args":{"slot":0,"if_ver":4,"enable":0,"type":2}}
{"v":1,"id":1009,"code":0,"msg":"ok","data":{"slot":0,"ver":5,"set_ver":14}}
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `slot` / `if_ver` | int/u32 | 必填；已占用槽号与当前槽版本（空槽且前提匹配时回 `32`） |
| `name` | string | 新围栏名（非空 UTF-8，≤16 字节，全套唯一） |
| `enable` / `led_warn` / `beep_warn` / `motor_warn` | int | `0` 关 / `1` 开 |
| `warn_type` | int | `1` 区域内报警 / `2` 区域外报警 |
| `type` | int | 报警档案编号 |

后 7 个字段至少传 1 个。应答返回新的 `slot/ver/set_ver`，CRC 由设备重算。

### fence.del：清空单槽

```json
{"v":1,"id":1010,"op":"fence.del","args":{"slot":0,"if_ver":5}}
{"v":1,"id":1010,"code":0,"msg":"ok","data":{"slot":0,"ver":6,"set_ver":15}}
```

清空后槽版本与整套版本各 +1，**不清零**。

### fence.sync.begin / commit / abort：整套原子替换

```json
{"v":1,"id":1011,"op":"fence.sync.begin","args":{"txn":100,"if_set_ver":15,"count":2}}
{"v":1,"id":1011,"code":0,"msg":"ok","data":{"txn":100}}
// 对每个要保留的槽发 fence.put（带 txn、slot、if_ver、rec、crc）
{"v":1,"id":1014,"op":"fence.sync.commit","args":{"txn":100}}
{"v":1,"id":1014,"code":0,"msg":"ok","data":{"set_ver":18,"items":[
  {"slot":0,"ver":7},{"slot":1,"ver":4},{"slot":2,"ver":1}]}}
{"v":1,"id":1015,"op":"fence.sync.abort","args":{"txn":100}}
{"v":1,"id":1015,"code":0,"msg":"ok","data":{"txn":100}}
```

| 操作 | 字段 | 说明 |
| --- | --- | --- |
| begin | `txn` | 本会话未用过的非零事务号 |
| begin | `if_set_ver` | 整套当前版本前提（冲突回 `code=9, data:{set_ver}`） |
| begin | `count` | 提交后保留的槽数（`0..slots`，0 表示清空整套） |
| commit | `txn` | 提交；未暂存的原占用槽会被原子清空 |
| commit 应答 | `set_ver` / `items` | 新整套版本；所有变更槽（含被清空的）的 `{slot, ver}` |
| abort | `txn` | 撤销并释放事务 |

设备同时只有 1 个暂存事务；60 s 无进展、设备断线或重启时自动释放。平台重连后不得续用旧 `txn`，须先对账。

### alarm.profile.get / alarm.profile.set：报警档案 0–15

```json
{"v":1,"id":1016,"op":"alarm.profile.get","args":{"type":0}}
{"v":1,"id":1016,"code":0,"msg":"ok","data":{"type":0,"profile_rev":2,"mode":1,"sound":0,"blink_ms":null,"motor":1}}
{"v":1,"id":1017,"op":"alarm.profile.set","args":{"type":0,"if_profile_rev":2,"mode":1,"sound":0,"blink_ms":500,"motor":1}}
{"v":1,"id":1017,"code":0,"msg":"ok","data":{"type":0,"profile_rev":3}}
{"v":1,"id":1017,"code":9,"msg":"version conflict","data":{"profile_rev":4}}
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `type` | int | 档案编号，对应围栏记录的 `type` |
| `profile_rev` / `if_profile_rev` | u32 | 档案全表修订号；`set` 必须带当前值，成功后 +1 |
| `mode` | int | `0` 全关、`1` 声光、`2` 仅声、`3` 仅光 |
| `sound` | int | 音型（P2 固定 0） |
| `blink_ms` | int\|null | `null` 设备默认节奏、`0` 常亮、`100..2000` 闪烁周期 ms |
| `motor` | int | 振动 `0/1`（实际输出与围栏记录的开关取交集） |

## 2.5 设备事件与兼容消息

事件发到 `p2/<SN>/evt`（QoS 1，无 retain）。公共字段：`v`（固定 1）、`evt`；可选成对出现 `ts`（Unix ms UTC）与 `ts_src`（`gnss` / `server` / `browser`），设备没有可靠时间时两者都省略，平台记接收时间。

```json
{"v":1,"evt":"fence.changed","scope":"slot","slot":0,"ver":4,"set_ver":8,"src":"web","ts":1796282431387,"ts_src":"server"}
{"v":1,"evt":"fence.changed","scope":"set","set_ver":9,"src":"mqtt"}
{"v":1,"evt":"fence.alarm","slot":0,"ver":4,"type":0,"state":"enter","alarm":1,"position":{"lat":31.23,"lon":121.47},"ts":1796282435000,"ts_src":"gnss"}
{"v":1,"evt":"dev.boot","fw":"3.1.0","set_ver":8,"profile_rev":2}
{"v":1,"evt":"net","since_ms":65000}
```

| `evt` | 说明 |
| --- | --- |
| `fence.changed` | 围栏变更。`scope` 为 `slot`（附 `slot`/`ver`）或 `set`；`src` 为写入来源 `web`/`bt`/`mqtt`/`console`。平台据此幂等对账 |
| `fence.alarm` | 进出报警，仅有效定位时触发。`state` 为 `enter`/`exit`，`alarm` 为该槽当前报警态，`position` 为 WGS-84 坐标 |
| `dev.boot` | 开机首次订阅完成，附当前版本，提示平台核对 |
| `net` | 断线 ≥60 s 后恢复，`since_ms` 为断线时长 |

兼容通道：

- `p2/<SN>/online`（retain）：`{"online":true}` 上线；`{"online":false}` 正常下线或 LWT。
- `v1/devices/me/telemetry`（设备 → 平台，QoS 0）：`{"gga":"$GPGGA,...","warn_status":"0","client_id":"<SN>","fence_set_ver":7,"profile_rev":2,"net_rtk":1}`。`warn_status` 为字符串 `"0"` 正常 / `"1"` 报警 / `"2"` 无定位；`client_id` 为自报 SN，不可用于鉴权；`net_rtk` 为 4G RTK 差分状态。
- `v1/devices/<SN>`（平台 → 设备，QoS 1）：`{"params":{"warning":"1","warning_precision":"4.0"}}`。`warning` 为 `"1"` 触发 / `"2"` 解除服务端报警。

## 2.6 预留：CA 证书管理（规划中，未启用）

目前 CA 在编译时写入固件。为支持客户私有 broker 和证书轮换，预留以下接口；固件实现并在 `dev.caps.ops` 中宣告后才可使用。

```json
{"v":1,"id":2001,"op":"cfg.ca.get","args":{"target":"mqtt"}}
{"v":1,"id":2001,"code":0,"msg":"ok","data":{"target":"mqtt","source":"builtin","sha256":"<hex>","size":1284,"pending_sha256":null}}
{"v":1,"id":2002,"op":"cfg.ca.set","args":{"target":"mqtt","sha256":"<hex>","page":0,"pages":2,"pem_b64":"<chunk>"}}
{"v":1,"id":2002,"code":0,"msg":"ok","data":{"target":"mqtt","sha256":"<hex>","staged":true,"applied":false}}
{"v":1,"id":2003,"op":"cfg.ca.reset","args":{"target":"mqtt"}}
```

| 字段 | 说明 |
| --- | --- |
| `target` | 证书用途，预留 `mqtt`（以后可扩展 `ntrip`） |
| `source` | 当前 CA 来源：`builtin` 固件内置 / `nvs` 客户自定义 |
| `sha256` / `size` | PEM 内容的 SHA-256（小写十六进制）与字节数（1–4096） |
| `pending_sha256` | 暂存待验证的新 CA 摘要，无则 `null` |
| `page` / `pages` / `pem_b64` | 分片页号、总页数、当前分片 base64 |
| `staged` / `applied` | 已收齐暂存 / 重连验证通过并已生效（失败自动回滚旧 CA） |

## 2.7 平台需要实现的事项

上线前必须完成：

1. **TLS 与 broker 安全**：broker 只开 TLS 1.2（8883），证书满足 2.1 的 SAN 要求。用户名为 SN 时可用 `p2/%u/#` 模板，自定义用户名按登记 SN 绑定逐账号 ACL。禁止 `req` retain，测试与生产使用不同 CA，并把生产 CA 文件交给固件组（当前换 CA 需重新编译固件）。
2. **账号、权限与审计**：多用户、RBAC（只读/编辑/管理员）、SSO、操作审计、登录限速；凭证进密钥管理，不落库、不进日志、不可导出。
3. **设备注册与凭证**：SN 白名单与合法性校验；broker 账号与 ACL 自动签发、吊销；SN 复用或换板时清理镜像基线与离线队列。
4. **持久化与多实例**：使用生产数据库，分表存镜像、冲突、离线队列、事件、流水并设保留期；多实例下保证单 SN 串行下发、`id` 持久化单调递增。
5. **协议闭环**：上线时 `dev.caps` → `fence.list` → 按需 `fence.get` 全量对账；定期对账并告警异常；`code=9` 冲突时保留草稿由用户确认，禁止自动覆盖；离线队列默认 300 s TTL，设备上线对账、核对前提后再下发。
6. **坐标系**：线路上固定 WGS-84。前端底图若为 GCJ-02/BD-09，须在前端双向转换。

建议：批量替换事务 UI（设备宣告 `fence.sync.*` 时开放）、多边形前置校验（3–40 点、首尾重合、跨日界线）、报警档案编辑与业务类型名映射、`fence.alarm` 地图高亮与事件时间线、多设备分组下发。

以下由设备决定，平台不能改：P2 硬件上限（10 槽 / 40 点 / 16 档案 / 1 音型 / 下行 1500 B / 上行 1024 B / `max_inflight=1`）、版本号由设备分配、EC600U 仅支持 TLS 1.2、运行期 CA 更新与双向 TLS（见 2.6）。

---

# 附录 测试固件升级与验证

升级前在 `firmware/` 目录核对摘要：`sha256sum -c SHA256SUMS`。下文命令都在该目录执行。

## A.1 网页 OTA（推荐，保留全部配置）

1. 让设备进入 Wi-Fi 网页配置模式，任选一种：Nav App 发蓝牙 0x28 SET（负载 `[0]=1`）；或在 USB 串口控制台（2 Mbaud）执行 `radio wifi`。
2. 手机或电脑连接热点 `P2-<SN>`，默认口令 `12345678`，打开 `http://192.168.10.12/`。
3. 进入“系统 → 固件”页，选择 `rtk_main-V3.1.0-224f94d-ota.bin`。页面显示“当前版本 → 新版本”，确认后上传，约 20 s 完成。
4. 设备回 `{"ok":true,"ver":"V3.1.0",...}` 后自动重启。新固件正常运行 30 s 后才确认有效；这 30 s 内若崩溃、看门狗复位或掉电，会自动回到旧版本。
5. 热点 300 s 无人连接，或在网页点“退出”，设备回到蓝牙模式。

也可以用命令行上传：

```sh
curl --data-binary @rtk_main-V3.1.0-224f94d-ota.bin \
     -H 'Content-Type: application/octet-stream' http://192.168.10.12/ota
curl http://192.168.10.12/ota/info    # 查看两个固件槽的版本
```

设备允许降级，不比较版本号。自动回滚需要新版 bootloader：从未用 A.2 串口刷过本版 bootloader 的旧板子，OTA 照常可用，但新固件启动失败时不会自动回退。

## A.2 串口烧录（新板、救砖或补 bootloader）

只写下面四个区域。**不要**整片擦除，也不要从 0x0 写合并镜像，否则会清掉设备里的 SN、MQTT/NTRIP 配置和围栏。

```sh
python -m esptool --chip esp32 -p <串口> -b 460800 \
  --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-size 4MB --flash-freq 80m \
  0x1000  serial/bootloader.bin \
  0x8000  serial/partition-table.bin \
  0xe000  serial/ota_data_initial.bin \
  0x10000 rtk_main-V3.1.0-224f94d-ota.bin
```

## A.3 升级后验证

| 检查 | 方法 | 期望 |
| --- | --- | --- |
| 版本 | 蓝牙 0x01 查询固件版本，或网页“系统 → 固件” | `V3.1.0` |
| 配置保留 | Nav“物联网平台”页 | 开关、地址、端口与升级前一致，密码栏为空（设备不回读密码） |
| MQTT 在线 | Nav 物联网平台页状态，或控制台 `mqtt status` | 在线（`state=online`） |
| 围栏 | Nav 围栏页，或平台 `fence.list` | 条数与升级前一致 |

MQTT 连不上时，看控制台 `mqtt status`：

| 输出 | 含义 | 处理 |
| --- | --- | --- |
| `last_error=open:5` | TCP/TLS 建链失败 | 核对 broker 地址、端口；服务器证书须由固件内置 CA 签发，IP 直连须含 `IP:<IP>` 与 `DNS:<IP>` SAN。本测试固件只信任测试 VPS 的 CA |
| `last_error=conn:5` | broker 拒绝认证 | 核对密码与 broker 账号。用户名为配置值，空值时使用 SN |
| `fails`、`backoff_ms` | 连续失败次数（封顶 6）、距下次重试的剩余时间 | 等待重试，或改正配置后重启 |
