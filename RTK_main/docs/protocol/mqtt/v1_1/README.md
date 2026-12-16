# MQTT v1 扩展 v1.1

支持 v1.1 的设备沿用 [MQTT v1](../../mqtt_fence_protocol.md) 的 `v:1` 信封、重放规则、错误编码与包长上限（下行 ≤ 1500 B，上行 ≤ 1024 B，按 UTF-8 字节计，`max_inflight = 1`），并在 `dev.caps.ops` 中共宣告 17 项操作（12 项基础操作 + `alarm.profile.list` + `alarm.remote` + 3 项 [CA3](../ca3/README.md) 操作，均为 `ver:1`）；叠加 [G6 `cfg.*` 扩展](../cfg/README.md) 后共宣告 **20 项**操作（新增 `cfg.keys`/`cfg.get`/`cfg.set`）。旧设备对新增操作返回 `2 UNSUPPORTED`。

## 1. 标准 MQTT 传输与身份约定

v1.1 固件全面采用标准 MQTT，移除 ThingsBoard 兼容开关与旧路径（`mqtt.tb` / `autoTb` / `genAlarm` 及 `v1/devices/*` 订阅与遥测）。

| 主题 | 方向 | QoS | Retain | 说明 |
| --- | --- | ---: | --- | --- |
| `p2/<SN>/req` | 服务器 → 设备 | 1 | 否 | 设备唯一订阅主题（broker 须禁止或清理 retain） |
| `p2/<SN>/resp` | 设备 → 服务器 | 1 | 否 | 请求应答 |
| `p2/<SN>/evt` | 设备 → 服务器 | 1 | 否 | 设备事件 |
| `p2/<SN>/online` | 设备/LWT → 服务器 | 1 | 是 | `{"online":true}` / LWT `{"online":false}` |
| `p2/<SN>/telemetry` | 设备 → 服务器 | 0 | 否 | v1.1 结构化周期遥测 |

- **Keep Alive**：固定 `60 s`（固件显式下发 `AT+QMTCFG="keepalive",2,60`）。
- **连接身份长度**：经网页、控制台或 NVS 配置的 `mqtt.client_id` 与 `mqtt.user` 支持 0–63 B 可见 ASCII（`0x21..0x7E`，排除 `"`、`\`、`;`、`,`），留空或填本机 SN 时使用 SN。蓝牙 `0x33` 沿用固定 16 B 槽位（最多 15 B 加 NUL，或精确 16 B SN）；当通过网页/控制台配置为超过 16 B 时，`0x33` 查询回全零（与 `mqtt.host` 超过 31 B 时行为一致）。
- **可靠 `fence.alarm` 投递**：围栏进出报警事件在设备 RAM 中以 8 槽环形缓冲跨断线/重连暂存（离线期间超过 8 条时覆盖最旧条目），且仅在收到该条 QoS 1 发布确认（PUBACK）后出队，避免发送失败或短暂 4G 抖动导致报警丢失。

## 2. 新增操作

### 2.1 `alarm.profile.list`（`ver: 1`）

单次读取设备全部报警档案（`limits.types` 项，P2 为 16 项），免去逐项调用 `alarm.profile.get`。

- **请求**：`{"v":1,"id":<u32>,"op":"alarm.profile.list","args":{}}`
- **成功应答（`code: 0`）**：
  ```json
  {"v":1,"id":101,"code":0,"msg":"ok","data":{"profile_rev":2,"items":[{"type":0,"mode":1,"sound":0,"blink_ms":null,"motor":1}]}}
  ```
  - `profile_rev`：报警档案全表修订号（u32）。
  - `items`：按 `type` 从 `0` 严格递增返回全部 `limits.types`（P2 为 16）条档案；每项含 `type`、`mode`（0–3）、`sound`（0–255）、`blink_ms`（`null` / `0` / `100..2000`）、`motor`（0|1），字段语义与 `alarm.profile.get` 一致。P2 全量 16 项单包严格 ≤ 1024 B。
- **允许错误码**：`1 BAD_REQUEST`、`2 UNSUPPORTED`、`6 STORAGE_FAIL`、`7 NOT_AUTHORIZED`、`10 PAYLOAD_TOO_LARGE`。

### 2.2 `alarm.remote`（`ver: 1`）

替代旧版无信封下行 `v1/devices/<SN>`，用于平台远程触发或解除设备服务端报警指示。

- **请求**：`{"v":1,"id":<u32>,"op":"alarm.remote","args":{"active":0|1}}`
  - `active` 须为严格整数 `0` 或 `1`；缺失或非整数类型（如字符串、布尔、小数）返回 `1 BAD_REQUEST`，整数越界返回 `3 OUT_OF_RANGE`。
- **成功应答（`code: 0`）**：
  ```json
  {"v":1,"id":102,"code":0,"msg":"ok","data":{"active":1}}
  ```
- **幂等与超时语义**：同 `id` 重试受设备 8 条 RAM 终态缓存保护，返回缓存结果不重复触发。每次新的 `active:1` 启动或刷新 10 分钟安全超时，避免平台失联导致长鸣；收到 `active:0` 立即停止服务端报警指示。
- **允许错误码**：`1 BAD_REQUEST`、`2 UNSUPPORTED`、`3 OUT_OF_RANGE`、`5 BUSY`、`7 NOT_AUTHORIZED`、`10 PAYLOAD_TOO_LARGE`。

## 3. 扩展 `dev.status` 应答（向后兼容）

`dev.status` 请求格式不变；`code: 0` 应答保留全部基础必填字段，并在 v1.1 中始终返回 `profile_rev`，同时新增 6 个可选运维字段（对应传感器或状态未知时省略，旧解析器可安全忽略）：

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | :---: | --- |
| `net` | string | 是 | 固定 `"online"` |
| `fix` | string | 是 | `none` / `single` / `dgps` / `float` / `fixed` |
| `set_ver` | u32 | 是 | 整套围栏修订号 |
| `alarm` | int | 是 | 综合围栏报警态：`0` 正常、`1` 报警、`2` 无定位 |
| `profile_rev` | u32 | v1.1 必发 | 报警档案全表修订号（基础协议可选，v1.1 始终返回） |
| `soc` | int | 否 | 电池电量百分比 `0..100` |
| `charging` | int | 否 | 充电状态：`0` 未充电、`1` 充电中 |
| `csq` | int | 否 | 蜂窝信号强度 `0..31`（未知或 99 时省略） |
| `uptime_s` | u32 | 否 | 设备开机运行秒数 |
| `net_rtk` | int | 否 | 4G NTRIP RTK 差分状态：`0` 否、`1` 是 |
| `remote_alarm` | int | 否 | 服务端远程报警当前激活状态：`0` 未激活、`1` 激活中 |

## 4. 结构化遥测 `p2/<SN>/telemetry`

设备按 `mqtt.interval`（1–3600 s，默认 5 s）向 `p2/<SN>/telemetry` 发布 QoS 0、非保留 JSON，单包 ≤ 1024 B。

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | :---: | --- |
| `v` | int | 是 | 协议主版本，固定 `1` |
| `fix` | string | 是 | GNSS 定位状态：`none` / `single` / `dgps` / `float` / `fixed` |
| `alarm` | int | 是 | 综合围栏报警态：`0` 正常、`1` 报警、`2` 无定位 |
| `set_ver` | u32 | 是 | 整套围栏修订号 |
| `profile_rev` | u32 | 是 | 报警档案全表修订号 |
| `net_rtk` | int | 否 | 4G NTRIP RTK 差分状态：`0` / `1` |
| `lat` | number | 否 | WGS-84 纬度 `[-90, 90]`（定位有效时上报） |
| `lon` | number | 否 | WGS-84 经度 `[-180, 180]`（定位有效时上报） |
| `alt_m` | number | 否 | 海拔高，单位米（定位有效时上报） |
| `sats` | int | 否 | 参与解算卫星数 `0..255`（定位有效时上报） |
| `soc` | int | 否 | 电池电量百分比 `0..100` |
| `charging` | int | 否 | 充电状态 `0` / `1` |
| `csq` | int | 否 | 蜂窝信号强度 `0..31`（未知或 99 时省略） |
| `gga` | string | 否 | 原始 NMEA GGA 语句（无回车换行；有效且通过 GGA 门控时上报） |

## 5. 校验

[扩展 Schema](v1_1.json) 与 [一致性向量](vectors.json) 由 `tools/mqtt_spec_check/check_spec.py` 校验，覆盖请求/应答结构、允许错误码、`alarm.profile.list` 升序与 16 项整包上限、`alarm.remote` 严格类型与范围、扩展 `dev.status` 与 `p2/<SN>/telemetry` 载荷上限（下行 ≤ 1500 B、上行 ≤ 1024 B）。
