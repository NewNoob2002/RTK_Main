# 网页配置 WebSocket 协议 v1

依据：ADR-0017 §2.5、§2.6。W3（设备端解析，`components/web_proto`）、W4（网页与 `tools/web_mock`）、W5（集成）共用本文；
改动须由 Architect 更新本文并同步三方。

## 1 通道

- HTTP 入口见 ADR-0017 §2.3。门户探测与未知 GET 重定向至 `http://192.168.10.12/login`，`/favicon.ico` 返回 204。
- 主页面与 WS 都需要有效的 `rtk_sid` Cookie。WS 升级后未通过校验或会话失效时，以 4401 关闭。
- `ws://192.168.10.12/ws`，文本帧，UTF-8，每帧一个 JSON 对象，单帧 ≤ 1024 B（超长：设备关闭连接，码 1009）。
- JSON 子集：根对象内最多两层嵌套对象。值支持字符串、整数（通常为 int32，`status.corr`、`status.mqtt` 与 `fence.*`/`alarm.profile.*` 版本号与日志时间为 uint32，`time.sync` 的 `epoch_ms` 为 uint64）、`true/false` 和协议列出的数组。
  不用浮点、`null`、转义以外的 Unicode（设备端只需支持 `\"` `\\`）。
- 协议键名固定为小写 ASCII + `.` `_`；未知键：设备忽略（向前兼容），网页忽略。诊断表的动态键是 BootArena 标签或 FreeRTOS 任务名。

## 2 设备 → 浏览器

| `t` | 时机 | 字段 |
|---|---|---|
| `hello` | 连接后第一帧 | `proto`(=1)、`board`、`fw`、`bt_name`、`console`（dev/production/none）、`factory`（是否已解锁，bool）、`caps`（当前取值域） |
| `caps` | 能力或有效周期变化后 | `caps`（完整替换上一份能力对象） |
| `config` | `hello` 之后、任一 `set` 成功之后 | 见 §4 全部可改键的当前值（扁平：`"gnss.rate":10`）；例外：Q1 门控为嵌套对象 `"gga_gate":{"enabled":false,"min_sats":8}` |
| `status` | 每 1 s；只带有变化的组 | `dev:{uptime_s,heap_free,heap_min,heap_largest,heap_int_free,heap_int_min,reset}`、`gnss:{state,model,fw,fix,sats,hacc_mm,hz}`、`bt:{whitelist:[...]}`、`cellular`、`corr`（见 §7）、`mqtt`（见 §9）、`fence`（见 §10）；`spk`（见 §11）单独成帧 |
| `diag` | 请求 `cmd diag` 成功 | `id`（回显）、`heap_8bit`、`heap_internal`、`arena`、`truncated`（有省略时为 `true`） |
| `diag.tasks` | 请求 `cmd diag.tasks` 成功 | `id`（回显）、`task_count`、`tasks` |
| `fence.list` | 请求 `cmd fence.list` 成功 | `id`（回显）、`set_ver`、`page`、`pages`、`items`（见 §10.3） |
| `fence.get` | 请求 `cmd fence.get` 成功 | `id`（回显）、`slot`、`ver`、`page`、`pages`、`pts`（见 §10.3） |
| `fence.log` | 请求 `cmd fence.log` 成功 | `id`（回显）、`items`（见 §10.3） |
| `alarm.profile` | 请求 `cmd alarm.profile.get` 成功 | `id`（回显）、`rev`、`items`（见 §10.4） |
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
| `cmd` | `id`、`name`、`args?` | `time.sync`、`fence.list`、`fence.get`、`fence.put`、`fence.patch`、`fence.del`、`fence.log`、`alarm.profile.get`、`alarm.profile.set`（见 §10；无需解锁；`args` 为可选单层 JSON 对象） |
| `unlock` | `id`、`token` | 工厂解锁，口令与控制台 `factory unlock` 相同，采用恒时比较；连续失败 5 次进入 30 s 冷却（冷却期返回 `ack` / `busy`）；连接断开即失效 |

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

`bad_json` `too_long` `unknown_key` `bad_value` `locked` `busy` `unsupported` `failed` `timeout` `not_found` `dup_name`
（`busy`/`unsupported`/`failed`/`timeout` 对应模块返回的 `fw::Result`；`not_found`/`dup_name` 对应围栏空槽与重名错误，见 §10；映射表在 W3 的 `web_proto` 中）。

## 6 示例

```
→ {"t":"set","id":7,"key":"gnss.rate","value":"10"}
← {"t":"ack","id":7,"ok":true}
← {"t":"config","gnss.rate":10,"gnss.out.gga":100,...}
→ {"t":"set","id":8,"key":"factory.sn","value":"P2A0001"}
← {"t":"ack","id":8,"ok":false,"err":"locked"}
```

## 7 蜂窝配网与 NTRIP（N2d）

主能力帧新增断网告警和喇叭设置，使用原有 `set` 写入并从 `config` 读取。布尔写入使用字符串 `"0"` 或 `"1"`。v1 的 `config` 限 1024 字节，长蜂窝字段导致超限时先整组省略 `spk.*`，仍超限再省略 `ind.netlost.*`。缺失字段表示本帧没有读回值，不能当作默认值或写入确认。
- `ind.netlost.enable`、`ind.netlost.beep` 为布尔，`ind.netlost.threshold_s` 为 10–3600 秒，`ind.netlost.mask` 为 1–7（PDP、NTRIP、MQTT 分别占低三位）。
- `spk.volume` 为 0–100，`spk.mute_s` 为 0–65535 秒，`spk.delay_s` 为 0–60 秒，`spk.lost_volume` 为 0–100 或 255（能力帧给出外界限），`spk.lost_tone` 为 0–255，`spk.led`、`spk.vibrate` 为布尔。
- `ntrip.tls` 对网页和手机均可双向写入。
- 网页系统设置页的“断网告警”卡片映射上述四个 `ind.netlost.*` 键：开关、阈值（10–3600 s）、蜂鸣开关，以及 PDP/NTRIP/MQTT 三个复选（bit0/1/2，至少选一，前端禁止全不选）。Correction 页现有 `ntrip.tls` 开关直接双向写入并由 `config` 读回确认，不新增 UI。
- 当 `config` 帧因 1024 B 上限省略 `spk.*` 或 `ind.netlost.*` 快照时，网页将缺失字段显示为“不可用 / Unavailable”，不把默认值当作设备读回值、不写入也不报错；后续 `config` 帧补齐后按读回值恢复显示。

蜂窝板的 `caps` 帧包含 `"cellular":true` 和独立的蜂窝键取值域。APN 设置使用 `net.apn`、`net.user`、`net.pass` 和 `net.auth`。鉴权值 0–3 对应 NONE、PAP、CHAP、PAP/CHAP。NTRIP 设置使用 `ntrip.enable`、`ntrip.tls`、`ntrip.rev2`、`ntrip.host`、`ntrip.port`、`ntrip.mount`、`ntrip.user`、`ntrip.pass`、`ntrip.gga_interval` 和 `rtcm.source`。文本能力域以 `maxLen` 给出最大长度。密码字段读回为空值并带 `set` 标记。`ntrip.tls` 默认关闭。启用时，差分流和源表均通过 TLS 连接，并使用 `ca/ntrip` 校验 caster 证书。`ntrip.rev2` 为布尔，开启时发送 `Ntrip-Version: Ntrip/2.0` 请求头。

N3a 修订（Architect 已签字 2026-12-01，N3a HIL 通过）：蜂窝 `caps` 与 `config` 新增 `mqtt.enable`（默认 false）、`mqtt.host`（最多 63 字节）、`mqtt.port`（1–65535，默认 8883）、`mqtt.tls`（默认 true）、`mqtt.pass`（最多 63 字节，仅返回 `{"set":true|false}`）和 `mqtt.interval`（1–3600 s，默认 5）。页面在网络设置中提示关闭 TLS 仅用于 1883 明文联调。沿用协议版本 1 和现有 set/ack/config 帧。

N3d 增加下列键，v1.1 将长度上限由 15 字节扩展至 63 字节（与 `mqtt.host`、`mqtt.pass` 一致）。两项允许 `0x21–0x7E` 的可打印 ASCII，排除 `"`、`\`、`;` 和 `,`。写入本机 SN 后，`config` 返回归一化的空字符串。连接身份修改成功后触发重连，业务主题仍使用 SN。注：蓝牙 `0x33` 沿用固定 16 B 字段（≤15 B + NUL 或精确 16 B SN），网页/控制台配置超过 16 B 时 `0x33` 查询回全零（同 `mqtt.host` 超过 31 B 行为）。

| 键 | `caps` 取值域 | `config` 默认值 | 用途 |
| --- | --- | --- | --- |
| `mqtt.client_id` | `{"maxLen":63}` | `""` | CONNECT Client ID，留空使用设备 SN |
| `mqtt.user` | `{"maxLen":63}` | `""` | CONNECT Username，留空使用设备 SN |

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

保存 caster 的 host/port 后，在 4G Ready 时发送 `{"t":"cmd","id":9,"name":"ntrip.table"}`。请求异步复用 kNet 槽 1 的源表查询。成功帧例如 `{"t":"ack","id":9,"ok":true,"mounts":["Office"]}`，数组可为空，按源表顺序保留最多 32 个可用挂载点，每个名称最多 16 个 ASCII 字符。若 JSON 转义后超过 1024 B，成功帧改用 `mounts_b64`，其值为标准 Base64，解码后每项固定 16 B，短名补零，满 16 字符时无结束符。此命令同时接受一个网页等待者，额外请求回 `busy`。断网、缺少 caster 或拉表失败回 `failed`，超时回 `timeout`。kNet 查询预算为 30 秒，网页侧设备应答预算为 31 秒。拉表等待期间仍可保存设置。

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

## 10 电子围栏、报警档案与浏览器校时（F3b，Architect 签字 2026-12-03）

依据：ADR-0026 §4、§5、§7。协议版本保持 1，旧网页可忽略新增能力、状态组与帧。全部上下行单帧仍受 1,024 B 硬上限约束。

### 10.1 能力与 `status.fence`

- 支持围栏的固件在 `hello.caps` 与 `caps` 中发布：
  ```json
  "fence":{"slots":10,"max_points":40,"types":16,"sounds":4}
  ```
  字段均为小写下划线整数，数值与 MQTT `dev.caps.limits` 同源。网页仅在 `caps.fence` 存在时显示 Configure 下的围栏入口（`#/fence`）。
- 支持围栏的固件在现有 1 Hz `status` 中发布 `fence` 组（首次全量必带，后续仅任一字段变化时发送）：
  ```json
  {"t":"status","fence":{"set_ver":59,"profile_rev":2,"alarm":2,"slot":-1}}
  ```
  | 字段 | 类型 | 含义 |
  |---|---|---|
  | `set_ver` | uint32 | 当前围栏整套版本号（与 MQTT `fence_set_ver` 同源） |
  | `profile_rev` | uint32 | 当前报警档案全表修订版（与 MQTT `profile_rev` 同源） |
  | `alarm` | int32 | `0` 正常、`1` 报警中、`2` 无有效定位 |
  | `slot` | int32 | 当前主报警槽索引 `0..slots-1`，无报警为 `-1` |

  网页打开编辑表单时记录当前槽的 `ver`（或档案的 `rev`）；若编辑期间 `status.fence.set_ver` / `profile_rev` 变化并发现目标版本已变，页面弹出非阻塞提醒（如“已被外部修改，可覆盖保存或重新加载”）。按 ADR-0026 §3，本地网页写不强制前提，设备侧不因版本变化拒绝保存。

### 10.2 浏览器校时 `cmd time.sync`

- 请求（浏览器在 WS 建链收到 `hello` 后自动发送一次）：
  ```json
  {"t":"cmd","id":1,"name":"time.sync","args":{"epoch_ms":1796282500000}}
  ```
  `epoch_ms` 为 uint64 Unix 毫秒时间戳，有效范围 `[1704067200000, 3471292800000)`（2024-01-01 至 2080-01-01 前）。越界返回 `ack` / `bad_value`。
- 应答：
  ```json
  {"t":"ack","id":1,"ok":true,"ts_src":"browser"}
  ```
  `ts_src` 为当前生效时间来源（`"uptime"|"cell"|"browser"|"server"|"gnss"`）。若设备已有更高优先级来源（GNSS 或服务器时间），命令仍返回 `ok:true` 且不降级，回显当前高优先级 `ts_src`。

### 10.3 围栏读取、属性编辑、删除与改动记录

全部命令均走 `t:"cmd"`，无需工厂解锁，参数放可选对象 `args`（仅允许一层标量成员）。`cmd` 含 `args` 时，`web_proto` 保留单层标量约束于非 `cmd` 帧；未知字段仍忽略。

1. **槽列表 `fence.list`**（分页以保证最坏 10 槽含转义名称仍严格 `< 1024 B`）
   - 请求：`{"t":"cmd","id":2,"name":"fence.list","args":{"page":0}}`（`args` 或 `page` 省略时等同 `page=0`；每页固定 5 槽，10 槽共 2 页）。
   - 应答（`t:"fence.list"`）：
     ```json
     {"t":"fence.list","id":2,"set_ver":59,"page":0,"pages":2,"items":[
       {"slot":0,"ver":3,"name":"ZoneA","en":1,"led":1,"beep":1,"motor":0,"warn":1,"type":0,"n":4,"src":"mqtt"},
       {"slot":1,"ver":2,"n":0,"src":"web"}
     ]}
     ```
     - 已占用槽包含：`slot`、`ver`（uint32）、`name`（UTF-8 字符串，1–16 字节）、`en`（0/1）、`led`/`beep`/`motor`（0/1）、`warn`（`1` 进栏 / `2` 出栏）、`type`（0..15）、`n`（顶点数 3..40）、`src`（`"boot"|"bt"|"mqtt"|"web"|"console"`）。
     - 空槽仅含：`slot`、`ver`、`n:0`、`src`。
     - `page >= pages` 返回 `ack` / `bad_value`；存储不可读返回 `ack` / `failed`。

2. **多边形顶点分页读取 `fence.get`**（供离线 SVG 预览）
   - 请求：`{"t":"cmd","id":3,"name":"fence.get","args":{"slot":0,"page":0}}`（`page` 省略等同 `0`；每页最多 16 点，40 点最多 3 页）。
   - 应答（`t:"fence.get"`）：
     ```json
     {"t":"fence.get","id":3,"slot":0,"ver":3,"page":0,"pages":3,"pts":[[312304000,1214737000],[312304500,1214738000]]}
     ```
     - `pts` 中每点为 `[lat_e7, lon_e7]`（int32，单位 `1e-7°` WGS-84，与 `FenceGeo::Point` 量化一致，不用浮点）；16 点单帧最坏 ~490 B。
     - 空槽返回 `ack` / `not_found`；槽号或页号越界返回 `ack` / `bad_value`。

3. **新建或整槽替换（含坐标编辑）`fence.put`**（以 `Src::kWeb` 写入，按页分片以严格保持单帧 ≤ 1,024 B）
   - 请求（每页最多 16 点，40 点最多 3 页；3–16 点单页 `page=0,pages=1` 一帧完成）：
     - 首页（`page == 0`）须带完整元数据与本页顶点：
       ```json
       {"t":"cmd","id":10,"name":"fence.put","args":{"slot":0,"page":0,"pages":3,"name":"ZoneA","en":1,"led":1,"beep":1,"motor":0,"warn":1,"type":0,"pts":"312304000,1214737000;312304500,1214738000"}}
       ```
     - 后续页（`1 <= page < pages`）仅带槽号、页序与本页顶点：
       ```json
       {"t":"cmd","id":11,"name":"fence.put","args":{"slot":0,"page":1,"pages":3,"pts":"312305000,1214739000;..."}}
       ```
     - 参数约束：
       - `slot`：`0..slots-1`（可为空槽新建，或覆盖已有槽）。
       - `pages`：`1..3`，`0 <= page < pages`；后续页必须与首页同连接、同 `slot`、同 `pages` 且 `page` 严格递增，否则回 `bad_value` 并丢弃草稿；收到新首页或连接断开时丢弃旧草稿。
       - `pts`：以 `;` 分隔的 `lat_e7,lon_e7` 顶点串（每页 1–16 点，总点数 3–40；`lat_e7` ∈ `[-900000000, 900000000]`，`lon_e7` ∈ `[-1800000000, 1800000000]`；末点不可与首点重合）。
       - `name`（UTF-8 1–16 字节非全空白无 NUL）、`en`/`led`/`beep`/`motor`（0/1）、`warn`（1 进栏 / 2 出栏）、`type`（`0..types-1`）。
   - 应答：
     - 中间页（`page < pages - 1`）成功回 `{"t":"ack","id":10,"ok":true}`；
     - 末页（`page == pages - 1`）完成校验、持久化并触发 MQTT `fence.changed` 后回 `{"t":"ack","id":12,"ok":true,"ver":4,"set_ver":60}`。
   - 错误：参数/坐标/顺序非法回 `bad_value`，重名回 `dup_name`，写门控关闭/忙回 `busy`，持久化失败回 `failed`。

4. **属性编辑 `fence.patch`**（不修改顶点坐标，以 `Src::kWeb` 写入）
   - 请求：
     ```json
     {"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"name":"ZoneA","en":1,"led":1,"beep":1,"motor":0,"warn":1,"type":0}}
     ```
     `slot` 必填，其余 7 个字段至少提供一个：
     - `name`：字符串，UTF-8 1–16 字节，不可全空或含 NUL；重名返回 `ack` / `dup_name`。
     - `en`、`led`、`beep`、`motor`：`0` 或 `1`。
     - `warn`：`1`（进栏）或 `2`（出栏）。
     - `type`：`0..types-1`。
   - 应答：`{"t":"ack","id":4,"ok":true,"ver":4,"set_ver":60}`。
   - 错误：空槽 `not_found`、重名 `dup_name`、参数非法 `bad_value`、写入关闭/忙 `busy`、持久化失败 `failed`。

5. **删除槽 `fence.del`**（以 `Src::kWeb` 写入）
   - 请求：`{"t":"cmd","id":5,"name":"fence.del","args":{"slot":0}}`。
   - 应答：`{"t":"ack","id":5,"ok":true,"ver":5,"set_ver":61}`。空槽返回 `ack` / `not_found`。

6. **改动记录 `fence.log`**（单帧返回最多 16 条，从最旧到最新）
   - 请求：`{"t":"cmd","id":6,"name":"fence.log"}`。
   - 应答（`t:"fence.log"`）：
     ```json
     {"t":"fence.log","id":6,"items":[[1796282431,"server","mqtt","put",9,14,0]]}
     ```
     每条为 7 元紧凑数组 `[t, ts_src, src, op, slot, ver, code]`（最坏 16 条 ~960 B，严格 ≤ 1,024 B）：
     - `t`：uint32；当 `ts_src == "uptime"` 时为开机毫秒，其余来源为 Unix 秒。
     - `ts_src`：`"uptime"|"cell"|"browser"|"server"|"gnss"`。
     - `src`：`"boot"|"bt"|"mqtt"|"web"|"console"`。
     - `op`：`"put"|"patch"|"del"|"profile"|"reject"`。
     - `slot`：槽号 `0..9`（档案变更或整套操作为 `255`）。
     - `ver`：变更后版本（uint32）。
     - `code`：结果码（`0` 成功、`9` 版本冲突、`32` 空槽、`33` 重名等，与 S0 一致）。

### 10.4 报警档案 `alarm.profile.get` / `alarm.profile.set`

与 F4/S0 §4.2 语义完全一致；因本协议不使用 `null`，默认闪烁节奏编码为 `blink_ms = -1`（对应固件 `kDefaultBlink`）。

1. **读取全表 `alarm.profile.get`**（16 类型一帧返回，~260 B）
   - 请求：`{"t":"cmd","id":7,"name":"alarm.profile.get"}`。
   - 应答（`t:"alarm.profile"`）：
     ```json
     {"t":"alarm.profile","id":7,"rev":2,"items":[[1,0,-1,1],[3,0,500,0]]}
     ```
     `items` 长度固定为 `caps.fence.types`（16），下标即 `type`，每项为 `[mode, sound, blink_ms, motor]`：
     - `mode`：`0` 关闭全部、`1` 声光、`2` 仅声、`3` 仅光。
     - `sound`：`0..sounds-1`（P2 宣告 4：板载蜂鸣器单音，sound 0–3 在外置喇叭上依次为快间断、慢间断、警笛、双音，见 ADR-0027）。
     - `blink_ms`：`-1` 设备默认节奏、`0` 常亮、`100..2000` 闪烁周期毫秒。
     - `motor`：`0` 或 `1`（仅在 `mode != 0` 时生效）。

2. **更新单个类型档案 `alarm.profile.set`**（以 `Src::kWeb` 写入）
   - 请求：
     ```json
     {"t":"cmd","id":8,"name":"alarm.profile.set","args":{"type":0,"mode":1,"sound":0,"blink_ms":500,"motor":1}}
     ```
     5 个字段均必填且须符合上述范围，越界返回 `ack` / `bad_value`。
   - 应答：`{"t":"ack","id":8,"ok":true,"rev":3}`。

### 10.5 签字记录

2026-12-03 Architect 签字：按 §10.1–10.4 冻结为 WS 协议 v1 的 F3b 扩展，不升 `proto`；与 ADR-0026 §4/§5/§7 及 F4 S0 v1.0.1 保持同源。

## 11 外置报警器 `status.spk`（SPK1/SPK3，只读）

`spk` 分组展示外置报警器（ExternalSpeak）的链路、身份（含 SPK3 `pn`、`hw`、`provisioned`）、电量与生效参数，与手机 0x45（`phone_protocol.md`“SPK1/SPK3 外置报警器状态”）同源，网页**不提供设置**。协议版本仍为 1，旧网页忽略该组。

```json
{"t":"status","spk":{"link":"v2","mac":"AA:BB:CC:DD:EE:FF","proto":2,"caps":369,"tones":4,"fw":"ES-1.2.3","sn":"SPK0001","pn":"P2-BUZ-1.0","hw":"V1.0","provisioned":true,"batt":66,"state":"idle","chg":true,"usb":true,"amp_fault":false,"low":false,"level":0,"hb_age_s":1,"params_src":"speaker","params":{"volume":55,"level1":0,"level2":0,"level3":0,"mute_s":300,"lost_tone":0,"delay_s":20,"lost_volume":255,"led":1,"vibrate":1}}}
```

| 字段 | 类型 | 含义 |
|---|---|---|
| `link` | string | `none` 无配对、`offline` 离线、`v1` 在线未完成 v2 握手、`v2` 在线 |
| `mac` | string | 当前或最近一次连接的喇叭 MAC，从未连过为 `00:00:00:00:00:00` |
| `proto`、`caps`、`tones` | uint | HELLO 协议版本、能力位、音型数；未知为 0 |
| `fw`、`sn` | string | HELLO 固件版本与序列号；未知为空串 |
| `pn`、`hw` | string | SPK3 HELLO 扩展料号与硬件版本；未知或未配置时省略 |
| `provisioned` | bool | SPK3 产品信息是否已产测写入 `fctry`；未收到 70 B HELLO 扩展时省略 |
| `batt` | uint | 喇叭电量 %；未知时省略 |
| `state` | string | `idle`/`ringing`/`muted`/`testing`；未知时省略 |
| `chg`、`usb`、`amp_fault`、`low` | bool | 心跳 power_flags 的 bit0–bit3；离线或 v1 时整组省略 |
| `level` | uint | 最近下发给喇叭的 0x40 等级，离线为 0 |
| `sound` | uint | 最近下发的 0x40 音型；无时省略 |
| `hb_age_s` | uint | 距上次心跳秒数（≤ 65534）；未知时省略 |
| `params_src` | string | `unknown`、`speaker`（喇叭回读）、`p2_pending`、`p2_acked`（含义见 `alarm_protocol.md` §4.5） |
| `params` | object | 生效的 0xB3 参数：`volume`、`level1`–`level3`、`mute_s`、`lost_tone`、`delay_s`、`lost_volume`（255 = 同 `volume`）、`led`、`vibrate` |

### 11.1 分帧与节流

- `spk` 不放进主 `status` 帧：最大取值时与主分组合计会超过 1 KiB，因此单独发 `{"t":"status","spk":{…}}`。按 §2 规则，帧中出现的组整体替换，其余组沿用前值，兼容现有解析。
- 不进入握手序列（`hello`、`config`、`status` 不变）；连接后下一拍 1 Hz 状态推送时作为首帧下发。
- `link`、身份、`state`、供电标志、`level`、`sound`、`params_src`、`params` 任一变化，当拍即发；只有 `batt` 或 `hb_age_s` 变化时，距上次向该客户端发送 `spk` 至少 5 s（`kSpeakerThrottleMs`）才发。
- 每拍最多发送一帧 `spk`，在客户端之间轮转；TX 邮箱只剩控制帧预留和一个余量时本拍不发，避免挤占 `ack`/`config`。多客户端同时变化时，各客户端最多延迟“客户端数”拍。
- 网页“蓝牙”页的“外置报警器”卡片为只读显示。
