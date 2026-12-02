# 网页配置 WebSocket 协议 v1

依据：ADR-0017 §2.5、§2.6。W3（设备端解析，`components/web_proto`）、W4（网页与 `tools/web_mock`）、W5（集成）共用本文；
改动须由 Architect 更新本文并同步三方。

## 1 通道

- HTTP 路由：`GET /` 单页、`GET /ws` 升级；门户开启（ADR-0017 §2.3，W7）时系统探测路径与未知 GET 302 到
  `http://192.168.10.12/`，`GET /` 的 Host 非本机时 302 规范化，`/favicon.ico` 204，其余方法 404。`/ws` 协议不变。
- `ws://192.168.10.12/ws`，文本帧，UTF-8，每帧一个 JSON 对象，单帧 ≤ 1024 B（超长：设备关闭连接，码 1009）。
- JSON 子集：根对象内最多两层嵌套对象。值支持字符串、整数（通常为 int32，`status.corr` 与 `status.mqtt` 的计数为 uint32）、`true/false` 和协议列出的数组。
  不用浮点、`null`、转义以外的 Unicode（设备端只需支持 `\"` `\\`）。
- 协议键名固定为小写 ASCII + `.` `_`；未知键：设备忽略（向前兼容），网页忽略。诊断表的动态键是 BootArena 标签或 FreeRTOS 任务名。

## 2 设备 → 浏览器

| `t` | 时机 | 字段 |
|---|---|---|
| `hello` | 连接后第一帧 | `proto`(=1)、`board`、`fw`、`bt_name`、`console`（dev/production/none）、`factory`（是否已解锁，bool）、`caps`（当前取值域） |
| `caps` | 能力或有效周期变化后 | `caps`（完整替换上一份能力对象） |
| `config` | `hello` 之后、任一 `set` 成功之后 | 见 §4 全部可改键的当前值（扁平：`"gnss.rate":10`）；例外：Q1 门控为嵌套对象 `"gga_gate":{"enabled":false,"min_sats":8}` |
| `status` | 每 1 s；只带有变化的组 | `dev:{uptime_s,heap_free,heap_min,heap_largest,heap_int_free,heap_int_min,reset}`、`gnss:{state,model,fw,fix,sats,hacc_mm,hz}`、`bt:{whitelist:[...]}`、`cellular`、`corr`（见 §7）和 `mqtt`（见 §9） |
| `diag` | 请求 `cmd diag` 成功 | `id`（回显）、`heap_8bit`、`heap_internal`、`arena`、`truncated`（有省略时为 `true`） |
| `diag.tasks` | 请求 `cmd diag.tasks` 成功 | `id`（回显）、`task_count`、`tasks` |
| `ack` | 普通命令应答或诊断失败 | `id`（回显）、`ok`、失败时 `err`（§5） |
| `bye` | 设备即将重启 | `reason`（`exit`/`idle`/`freset`） |

`caps` 以 §4 的点分键名索引允许值。例如 `"gnss.out.gsv":[0,1000,5000]` 表示关闭、1 Hz、0.2 Hz。
布尔键用 `[0,1]`，整数范围用 `{"min":0,"max":40}`，文本键的 `min` 和 `max` 为字符数范围。
设备省略暂不可配置的键，网页据此隐藏控件。定位频率改变后，设备重新发布受当前定位频率限制的输出周期集合。
能力对象允许嵌套范围和整数数组。协议版本仍为 1，旧网页可忽略新增字段和帧。

首次 `status` 包含全部可用组。之后省略的组沿用前值，随帧出现的组整体替换，组内省略的字段表示当前不可用。

`gnss.state` 取值：`off probing configuring running failed maintenance`；`gnss.fix`：`none single dgps float fixed`。
数值不可得时省略该字段。

`dev.heap_largest` 为 8-bit 堆当前最大连续空闲块，`heap_int_free` 和 `heap_int_min` 为内部能力堆当前空闲及启动以来最低空闲字节数。

`diag` 提供 `MALLOC_CAP_8BIT` 和 `MALLOC_CAP_INTERNAL` 两种能力堆视图，两者可能重叠。各视图的 `free`、`allocated`、`min`、`largest` 以字节计，另有 `free_blocks`、`allocated_blocks`、`total_blocks`。
`arena` 提供总量 `req`、`actual`，并按分区标签给出相同两项，单位为字节。实际块大小包含分配器对齐取整。
超过 1024 B 时，响应保留两个堆组和完整台账的 `req`、`actual` 总量，按登记顺序保留尽可能多的完整分区条目，并在根对象标记 `"truncated":true`。完整回包省略该字段。

`diag.tasks` 以任务名为键，每条含 `stack`（IDF 对齐后的有效栈字节数）和 `hwm`（启动以来最小余栈字节数）。
`tasks` 仅列当前存在的 Wi-Fi 常驻任务，`task_count` 为 FreeRTOS 任务总数，含可能尚未回收的退出任务。两个请求各回一帧，均受 1024 B 上限约束。

## 3 浏览器 → 设备

| `t` | 字段 | 说明 |
|---|---|---|
| `set` | `id`、`key`、`value`（字符串） | 改一个键；一次只处理一条，`ack` 之后再发下一条 |
| `cmd` | `id`、`name` | `save`（GNSS 配置写模块 flash）、`exit`（回蓝牙模式重启）、`freset`（需解锁） |
| `cmd` | `id`、`name` | `diag`（堆和 BootArena）、`diag.tasks`（任务栈）。只读，无需解锁，逐条等待同 ID 应答。发送背压时收到 `ack` / `busy` |
| `unlock` | `id`、`token` | 工厂解锁，口令与控制台 `factory unlock` 相同；连接断开即失效 |

`id`：1..65535 的整数，浏览器自增。

## 4 可改键（v1）

| 键 | 值 | 对应现有路径 | 备注 |
|---|---|---|---|
| `gnss.rate` | `1` `2` `5` `10` `20` | `GnssVerb::kSetRate` | |
| `gnss.out.gga` `gnss.out.gsa` `gnss.out.gsv` `gnss.out.gst` `gnss.out.rmc` | 周期毫秒：`0`(关) `50` `100` `200` `500` `1000` | `GnssSubVerb::kSetOut` | 接收机不支持的组合由模块拒绝 |
| `gnss.const.gps` `gnss.const.bds` `gnss.const.glo` `gnss.const.gal` | `0` `1` | `kVerbGnssSetSatTrack` 2 B 补丁 | U1 接通 UM98x/CM680/ZED-F9P，保存到 NVS；ZED-F9P 必须开 GPS，`caps`/`config` 省略 `gnss.const.gps`，`set` 回 `unsupported` |
| `gnss.cutoff` | `0`–`90` 十进制整数（度） | `kVerbGnssSetSatTrack` 1 B 补丁（U1） | 截止仰角，默认 `15`，`caps` 形如 `{"min":0,"max":90}`，保存到 NVS；越界回 `bad_value` |
| `bt.wl.add` `bt.wl.del` | MAC `AA:BB:CC:DD:EE:FF` | `LinkVerb::kWhitelistAdd/Del` | 只写不读，结果见 `status.bt.whitelist` |
| `bt.pair_next` | `0` `1` | 新：下次蓝牙启动时开配对窗口 | W5 定实现 |
| `factory.sn` | 1–16 个 `[0-9A-Za-z-]` | 同控制台 `factory sn` | 需解锁 |
| `gnss.gga_gate.enabled` | `0` `1` | `GnssSubVerb::kSetGgaGate`（Q1） | GGA 质量门控开关，默认 `0`，保存到 NVS |
| `gnss.gga_gate.min_sats` | `0`–`40` 十进制整数 | `GnssSubVerb::kSetGgaGate`（Q1） | 默认 `8`；越界或带前导零返回 `bad_value` |

## 5 错误码 `err`

`bad_json` `too_long` `unknown_key` `bad_value` `locked` `busy` `unsupported` `failed` `timeout`
（`busy`/`unsupported`/`failed`/`timeout` 对应模块返回的 `fw::Result`；映射表在 W3 的 `web_proto` 中）。

## 6 示例

```
→ {"t":"set","id":7,"key":"gnss.rate","value":"10"}
← {"t":"ack","id":7,"ok":true}
← {"t":"config","gnss.rate":10,"gnss.out.gga":100,...}
→ {"t":"set","id":8,"key":"factory.sn","value":"P2A0001"}
← {"t":"ack","id":8,"ok":false,"err":"locked"}
```

## 7 蜂窝配网与 NTRIP（N2d）

蜂窝板的 `caps` 帧包含 `"cellular":true` 和独立的蜂窝键取值域。APN 设置使用 `net.apn`、`net.user`、`net.pass` 和 `net.auth`。鉴权值 0–3 对应 NONE、PAP、CHAP、PAP/CHAP。NTRIP 设置使用 `ntrip.enable`、`ntrip.host`、`ntrip.port`、`ntrip.mount`、`ntrip.user`、`ntrip.pass`、`ntrip.gga_interval` 和 `rtcm.source`。文本能力域以 `maxLen` 给出最大长度。密码字段读回为空值并带 `set` 标记。

N3a 修订（Architect 已签字 2026-12-01，N3a HIL 通过）：蜂窝 `caps` 与 `config` 新增 `mqtt.enable`（默认 false）、`mqtt.host`（最多 63 字节）、`mqtt.port`（1–65535，默认 8883）、`mqtt.tls`（默认 true）、`mqtt.pass`（最多 63 字节，仅返回 `{"set":true|false}`）和 `mqtt.interval`（1–3600 s，默认 5）。页面在网络设置中提示关闭 TLS 仅用于 1883 明文联调。沿用协议版本 1 和现有 set/ack/config 帧。

`set net.enable=1` 成功应答表示设备已受理运行时拨号。StorageModule 在当前请求的 PDP 就绪后才写入启用值。`set net.enable=0` 保存关闭并发起关槽、去激活和断电。APN 参数保存后按现有 1 秒合并窗口在线重拨。

`status.cellular` 为当前链路状态，含 `phase`、`sim`、`csq`、`ip`、`ntrip` 和 `enable_pending`。CSQ 为 0–31，99 表示未知。无 IPv4 时 `ip` 为 `"--"`。`enable_pending` 表示启用请求仍待落盘。非蜂窝板省略该组。

`hello.caps` 与普通 `caps` 的能力对象使用扁平键 `"corr.links"`。具有 RTCM 输入的蜂窝板（P2）发布 `["bt","cell"]`，仅有手簿输入的板发布 `["bt"]`。无 RTCM 输入时省略该键。独立的蜂窝设置能力帧继续发布蜂窝键的取值域。

`status.corr` 适用于支持 RTCM 输入的板，随现有 1 Hz `status` 进行组差分。例如 `{"corr":{"mode":"auto","active":"ntrip","link":"cell","age_ms":240,"rx":{"ntrip":4096,"phone":128},"drop":3}}`。

| 字段 | 含义 |
|---|---|
| `mode` | 当前仲裁模式 `auto`、`phone` 或 `ntrip`。`rtcm.source` 的设置和保存语义同前。 |
| `active` | 最近 5 s 内有数据通过仲裁的来源。优先显示仲裁选中的来源，其无新鲜数据时可显示另一仍新鲜的来源。两路均无新鲜数据时为 `none`。 |
| `link` | 当前来源的设备侧承载。P2 上 `ntrip` 对应 `cell`，`phone` 对应 `bt`，`none` 对应 `none`。 |
| `age_ms` | 距离 `active` 最近一次通过仲裁的毫秒数，范围 0–4999。`active=none` 时省略。 |
| `rx.ntrip`、`rx.phone` | 各来源通过仲裁的累计字节数。 |
| `drop` | 因非选中来源或基站模式而被仲裁拒绝的累计块数。 |

计数按 uint32 回绕。首次接收前的累计计数可为 0。手簿的上游承载对设备不可见，`bt` 只描述手簿到设备的一段。模型见 ADR-0024。

保存 caster 的 host/port 后，在 4G Ready 时发送 `{"t":"cmd","id":9,"name":"ntrip.table"}`。请求异步复用 kNet 槽 0 的源表查询。成功帧例如 `{"t":"ack","id":9,"ok":true,"mounts":["Office"]}`，数组可为空，最多 15 项。网页只显示可用于设置的挂载点名称。此命令同时接受一个网页等待者，额外请求回 `busy`。断网、缺少 caster 或拉表失败回 `failed`，超时回 `timeout`。kNet 查询预算为 30 秒，网页侧设备应答预算为 31 秒。拉表等待期间仍可保存设置。

## 8 卫星与定位遥测（P5，Architect 已签字 2026-12-01）

### 8.1 订阅

支持遥测的固件在 `hello.caps` 和普通 `caps` 的能力对象中发布 `"tele":["sats","pos"]`。协议版本保持 1。
浏览器发送 `{"t":"cmd","id":10,"name":"tele.on"}` 订阅两种帧，发送 `{"t":"cmd","id":11,"name":"tele.off"}` 退订。两条命令均无需工厂解锁，返回普通 `ack`，重复调用幂等。订阅绑定当前连接，断开即清除。

网页在 Satellites 或 Position 页面挂载时订阅，卸载时释放订阅。重连后由当前页面重新订阅。能力字段缺失或旧固件拒绝订阅时，页面显示 “Requires firmware support”。旧网页可忽略新增能力和帧。

### 8.2 `sats`

`{"t":"sats","age_ms":420,"n":1,"d":"822aa6016737"}`

- `age_ms` 为当前单调时钟减去卫星表发布时间（uint32 毫秒差值，饱和到 2147483647）。卫星表从未发布时为 `{"t":"sats","n":0,"d":""}`。
- `n` 为卫星条数（0–63）。`d` 按卫星表原顺序将每颗卫星编码为 6 字节的小写十六进制，共 `n × 12` 字符。63 颗卫星时最多 802 B。

| 字节 | 含义 |
|---|---|
| 0 | bit 0–3 为星座（0 GPS、1 GLONASS、2 Galileo、3 BeiDou、4 QZSS、5 NavIC、6 SBAS、7 Other），bit 7 为是否参与解算（GSA `used`）。 |
| 1 | PRN（uint8）。 |
| 2 | 仰角（int8 补码，度，−90 至 90）。 |
| 3–4 | 方位角（uint16 大端，度，0–359）。 |
| 5 | C/N₀（dB-Hz，0 表示未跟踪）。 |

NMEA GSV 缺少的仰角或方位角在快照中记为 0。网页把两者均为 0 的卫星视为位置未知，不画在天空图上，只计入数量和信号强度。

### 8.3 `pos`

```json
{"t":"pos","fix":"fixed","age_ms":180,"lat":"31.234567891","lon":"121.123456789","alt_mm":12345,"geoid_mm":-9876,"hacc_mm":14,"speed_mmps":5,"course_cdeg":12345,"sats":24,"hdop":72,"pdop":130,"vdop":110,"diff_age_ds":12,"station":1234,"utc":"08:12:33.200"}
```

- `fix` 取值同 `status.gnss.fix`。`age_ms` 为距最近 GGA 的 uint32 毫秒差值，`sats` 为 GGA 参与解算卫星数。从未收到 GGA（`updateMs == 0`）时只发 `{"t":"pos","fix":"none"}`。
- 有效定位时发布 `lat`、`lon`（十进制度字符串，固定 9 位小数，南和西为负）、`alt_mm`（MSL 海拔）、`geoid_mm`（大地水准面差距）、`speed_mmps`（对地速度，mm/s）及 `course_cdeg`（对地航向，0.01°）。网页用 `alt_mm + geoid_mm` 计算椭球高。
- `hdop`、`pdop`、`vdop` 为 ×100 整数，`diff_age_ds` 为 0.1 s，`station` 为基站 ID。各字段为 `0xFFFF` 时省略。接收机无解时输出的 DOP（如 99.99 → 9999）原样转发，网页原样显示。
- `hacc_mm` 同 `status.gnss.hacc_mm`，只在定位有效且已知时发布。当前定位快照缺少可靠的垂直精度，网页显示 Unavailable。
- `utc` 是快照中的 UTC 时间，格式 `hh:mm:ss.sss`。

### 8.4 发送节拍

固件在每 1 s 的 `status` 推送之后再过半个周期（`kTelemetryOffsetMs` = 500 ms），向已订阅的连接推送 `sats` 和 `pos`，每个状态周期至多一次。
错开的原因（2026-12-02 起 `kTxMailboxCap` 扩为 8 槽，错开保留以分散突发）：原 TX 邮箱共 `kTxMailboxCap` = 4 槽、保留 `kTxReservedCtrlSlots` = 2 个控制帧槽，与 `status` 同节拍入队时只剩 1 槽，两种帧只能轮流发送（真机实测各 0.5 Hz，见 `docs/reports/WV2-HIL-2-telemetry.md`）。
无订阅时不读取遥测快照或编码。每种帧每节拍至多编码一次，并复用缓冲给该节拍选中的订阅者。槽位不足时按连接和帧类型轮换，跳过本节拍余下的发送，无补发。

### 8.5 签字记录

2026-12-01 Architect 签字：帧格式、订阅语义与节拍按 §8.1–8.4 冻结为协议 v1 的扩展，不升 `proto`。
依据：主机检查普通与 ASan 236/236 PASS；真机 HIL-2 实测 `sats`/`pos` 各 1 Hz（间隔中位 1022 ms），最大帧 802 B / 321 B 低于 1024 B 上限；`tele.off` 后停止推送。
后续改动（例如新增垂直精度或频点字段）须新增可选字段并保持旧网页可忽略。

## 9 MQTT 状态组（F2，任务卡 F2 已授权，2026-12-02）

具备蜂窝/MQTT 能力（`netConfig.available == true`，即蜂窝 `caps` 声明 `mqtt.enable`）的板型在 `status` 帧中发送只读 `mqtt` 分组，非蜂窝板省略该组。协议版本仍为 1，旧网页可忽略该组。

```json
{"t":"status","mqtt":{"state":"online","err":0,"pub_ok":12,"pub_fail":0,"rx":3,"warn":0}}
```

| 字段 | 类型 | 含义 |
|---|---|---|
| `state` | string | 链路状态：`off`（`mqtt.enable=false` 且空闲）、`idle`（已启用，等待 4G 就绪/配置完整或手动断开）、`connecting`（建链/订阅中）、`online`（已在线）、`backoff`（失败退避等待重连）、`closing`（正在断开） |
| `err` | int32 | 最近一次错误码（`0` 表示无错误；非零为底层 AT/QMT/QSSL 错误码） |
| `pub_ok` | uint32 | 累计发布成功次数（uint32 回绕） |
| `pub_fail` | uint32 | 累计发布失败次数（uint32 回绕） |
| `rx` | uint32 | 累计收到下行消息条数（uint32 回绕） |
| `warn` | uint32 | 最近一次服务器旧版报警状态：`0` 无/未收到、`1` 报警中、`2` 已解除 |

### 9.1 差分与节流

`mqtt` 组完全复用现有 1 Hz `status` 节拍，不增加 WS 帧率：
- 首次全量 `status` 必带 `mqtt` 组；
- 之后任意关键字段（`state`、`err`、`warn`）变化时，在当拍 `status` 立即发送；
- 仅计数器（`pub_ok`、`pub_fail`、`rx`）变化时，按距上次向该客户端发送 `mqtt` 组至少 **5 s** 节流（`kMqttCounterThrottleMs = 5000`）；未满 5 s 且关键字段未变时省略该组并保留上次实际发送基线，到期后补发。

理由：`mqtt.interval` 最低可配为 1 s，且下行消息可能连续到达；按 ≥ 5 s 节流计数器可与默认 5 s 遥测周期匹配，避免每秒追加约 80–115 B 挤占 TX 邮箱，同时确保状态切换、错误码与服务器报警零延迟可见。
