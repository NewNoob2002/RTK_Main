# P2 RTK 设备软件对接手册

固件 V3.1.2（随附，含 CA 证书管理与 0x33 v2/v3）· 2026-12-08 修订 · 适用硬件 P2 v1.41（ESP32 4 MB Flash + EC600U 4G）

> **⚠️ V3.1.4+（PR #4 起）联调注意**：
> 1. **WebAuth 登录鉴权**：PR #4（`2eaedf3`）后，访问 `http://192.168.10.12/`、`/ota*` 与 `/ca*` 需先经 `/login` 或 `POST /auth/login` 取得 `rtk_sid` Cookie；未带 Cookie 直接 `curl` `/ca*` 或 `/ota*` 会返回 `401`（访问 `/` 重定向 `302 -> /login`）。
> 2. **最新 Nav 字段定义**：`0x12` v1、`0x32` 与 `0x33` 统一错误码 `0–7`（含 `6` 参数无效、`7` CA 不可用）见 [`docs/handoff/sw-2026-12-14/Nav-App-0x12-0x32-0x33-fields.md`](../sw-2026-12-14/Nav-App-0x12-0x32-0x33-fields.md)。
> 3. **G6 远程配置扩展**：MQTT `cfg.keys/get/set` 与 `dev.cfg` 见 [`docs/protocol/mqtt/cfg/README.md`](../../protocol/mqtt/cfg/README.md)。

本手册说明 Nav App 蓝牙适配要求、设备与服务器之间的 MQTT 报文接口，以及 CA 证书上传与校验协议（第三部分）。

## 0. 随附测试固件

| 项 | 值 |
| --- | --- |
| 版本 | `V3.1.2`（ESP-IDF v6.1，DEV 控制台档） |
| 内置 MQTT CA | **无**。首次连接 broker 前须经网页或蓝牙 0x34 导入 CA（见 0.1） |
| 镜像大小 | 1,723,584 B |

| 文件 | 用途 | SHA-256 |
| --- | --- | --- |
| `rtk_main-V3.1.2-ota.bin` | 整机网页 OTA 应用镜像 | `6375baca…ae3d792b`（完整值见 `SHA256SUMS`） |
| `test-vps-mqtt-ca.pem` | 测试 VPS 自签 CA（`CN=RTK MQTT Test CA`，至 2036-11-22），升级后导入设备，连接测试 VPS `34.150.68.236:8883` | `2bbe9937…6fa33a4`（完整值见 `SHA256SUMS`） |

本版相对 V3.1.1 的接口变化：

| 变化 | 影响范围 | 对应章节 |
| --- | --- | --- |
| **不再内置 CA**：网页 `/ca*`（WebUI「系统 → 证书」）、蓝牙 `0x34` 上传与管理 `mqtt`/`ntrip`/`http` 三类 CA；未导入 CA 且开 TLS 时不拨号 | App、平台 | 0.1、1.4、第三部分 |
| `0x33` v1–v3 扩展：返回真实 `ca_state`（0–3）与 `ca_custom` 校验；新增 v2 MQTT 状态与失败原因（91 B）、v3 TLS 开关与上报间隔（94 B，与基础字段同组提交） | App | 1.2 |
| **MQTT `cfg.ca.get/set/reset` 与 `dev.ca` 事件**：平台远程查询与更换 CA，`mqtt` 目标两段暂存、60 s 试连、失败回滚 | 平台 | 2.4、2.5、2.6 |
| **MQTT v1.1 扩展**：仅标准 MQTT（移除 ThingsBoard `v1/devices/*`）；新增 `alarm.profile.list`、`alarm.remote`、`dev.status` 运维字段、`p2/<SN>/telemetry` 结构化遥测；`dev.caps.ops` 共 **17 项**；显式 Keep Alive = 60 s；`fence.alarm` 8 槽 RAM 环跨断线暂存并在 QoS 1 PUBACK 后出队 | 平台 | 2.1、2.4、2.5 |
| MQTT 身份可配置：网页/控制台/NVS 支持 `mqtt.client_id`、`mqtt.user` 各 **0–63 B** 可见 ASCII（排除 `"` `\` `;` `,`），留空或填 SN 即用 SN；蓝牙 `0x33` 沿用 ≤15 B（或精确 16 B SN），配置 >16 B 时 `0x33` 查询回全零 | App、平台 | 1.2、2.1 |
| 配置记录格式升级（从 V3.1.1 升级后 MQTT/4G/NTRIP 配置回默认，须重配；SN/PN 与已存 CA 保留） | 升级操作 | 0.1 |
| `0x11` NTRIP 源表上限 15→32，支持满 16 字符挂载点名 | App | — |
| Nav 会话首帧预热 4G 探测，`0x09` 首次等待上限缩至 2.4 s | App | — |

### 0.1 升级与首次配置（必读）

1. OLED 或 Nav App（0x28）进入 Wi-Fi 配置模式，连接热点 `P2-<SN>`，浏览器打开 `http://192.168.10.12`，在 OTA 页上传 `rtk_main-V3.1.2-ota.bin`，重启后在首页核对版本为 `V3.1.2`。
2. **升级配置变化**：从 V3.1.1 升级后 MQTT 地址、端口、口令、身份及 4G/NTRIP 配置回到默认值，需重新配置；SN/PN 与已存 CA 不受影响。
3. 在「系统 → 证书」上传 `test-vps-mqtt-ca.pem`（目标 MQTT），或用 `curl --data-binary @test-vps-mqtt-ca.pem 'http://192.168.10.12/ca?target=mqtt'`（3.5），确认状态为有效、摘要与 `SHA256SUMS` 一致。
4. 重新填写 MQTT 地址、端口 `8883`、口令（及平台分配的 Client ID / Username），开启 MQTT，退出配置模式回到蓝牙/4G 工作。通过 broker 上 `p2/<SN>/online` 确认上线；平台首个 `dev.caps` 应宣告 **17 项**操作（12 基础 + `alarm.profile.list` + `alarm.remote` + 3 CA3）、`fw="V3.1.2"`。

### 0.2 接口能力范围

- **蓝牙 Nav 接口**：`0x33` 基本与 v1/v2/v3 扩展（含 APP-06 身份、APP-07 TLS 开关、APP-08 上报间隔、APP-09 MQTT 状态与失败原因、APP-12 CA 状态）、`0x34`（CA 分包上传/查询/删除）、`0x28`（切 Wi-Fi 网页配置）均已在 V3.1.2 就绪。
- **MQTT 平台接口**：纯标准 MQTT，设备仅订阅 `p2/<SN>/req`；`dev.caps` 宣告全部 **17 项**操作（围栏、报警档案含 `alarm.profile.list`、远程报警 `alarm.remote` 及 `cfg.ca.get/set/reset`）、`dev.ca` 事件、扩展 `dev.status`、`p2/<SN>/telemetry` 结构化遥测与 `fence.alarm` 8 槽可靠重传，支持 MQTT CA 远程两段提交与失败自动回滚。
- **预留槽位**：`ca/ntrip` 与 `ca/http` 提供存储、查询和删除接口。2026-12-13 更新：NTRIP over TLS 1.2 已接入 `ca/ntrip`（G3）；`ca/http` 目前只用于 HTTPS 证书链探测（CA4），无业务通道。

---

# 第一部分 Nav App 修改需求

面向 Nav App（`com.singularxyz.singularnav` 2.0.0）。帧格式、`sender`/`type`、CRC 沿用现有手机 SPP 帧协议，不变。

## 1.1 修改需求清单

| 编号 | 级别 | 需求 | 设备侧现状 |
| --- | --- | --- | --- |
| APP-01 | 必须 | 围栏名称限制 16 个 UTF-8 字节（中文约 5 字），输入时提示 | 超长截断或拒绝 |
| APP-02 | 必须 | 导出 JSON 去掉末项后的多余逗号（当前标准解析器报 `Illegal trailing comma`） | — |
| APP-06 | 必须 | 物联网平台页 Client_ID / Username 回显设备查询值，可编辑，蓝牙 `0x33` 各 ≤15 B（更长请提示用网页配置）；用户清空时发送设备 SN | V3.1.2 网页/控制台支持 0–63 B，0x33 保持 ≤15 B（超 16 B 时回全零）；默认用 SN。平台保证一机一号、Client ID 在 broker 内唯一 |
| APP-11 | 必须 | 密码输入限制 15 B；超长时提示“请在网页配置中设置” | 超长回 `02 02` |
| APP-12 | 建议 | 按 1.2 协商查询布局，读取 `ca_state` 显示 CA 状态 | V3.1.2 返回真实 `ca_state`（0–3） |
| APP-03 | 建议 | 删除围栏可直接发码 5，不必先发码 4 | 码 4、码 5 都支持 |
| APP-04 | 建议 | 导入围栏统一发十进制度 | 已兼容度分，但存在误判 |
| APP-05 | 建议 | 按失败原因码显示文案 | 原因码随后续协议扩展给出 |
| APP-07 | 建议 | TLS 开关（默认开，端口 8883/1883 联动） | V3.1.2 已实现（0x33 v3，见 1.2）；App 切换 TLS 时同帧写入端口 |
| APP-08 | 建议 | 上报间隔 1–3600 s，默认 5 s | V3.1.2 已实现（0x33 v3，见 1.2） |
| APP-09 | 建议 | 通过 0x33 v2/v3 显示 MQTT 连接状态和失败原因 | V3.1.2 已实现（见 1.2）；旧固件回 86/89 B 时 App 按应答长度兼容 |
| APP-13 | 建议 | 证书页：选择 PEM → `0x34` 分包上传 → INFO 回显 CN、到期日与状态，支持删除 | V3.1.2 已实现 `0x34`（见 1.4） |
| APP-10 | 建议 | 进入围栏页、从后台回到前台时重新查询围栏 | 服务器可经 MQTT 远程改围栏，App 缓存可能过期；每次查询都返回最新数据 |

## 1.2 物联网平台页：0x33

V3.1.2 的 0x33 与网页、控制台共用 MQTT 配置，支持 86 B 基本布局及 v1（89 B）/ v2（91 B）/ v3（94 B）扩展。

**APP-06**：Client ID 标识 Broker 上的 MQTT 会话，Username 用于 Broker 账号认证。默认二者均为设备 SN；平台为设备签发独立身份时，可经网页、控制台（0–63 B 可见 ASCII，排除 `"` `\` `;` `,`）或蓝牙 `0x33`（≤15 B + NUL）写入。平台按 SN 注册设备、设置账号密码并配置 `p2/<SN>/#` 的主题权限（业务主题、LWT 始终用 SN）。App 回显查询返回的有效值；若设备经网页/控制台配置了超过 16 B 的身份，0x33 查询回全零（同 `ip` 超过 31 B 行为）；未编辑的身份字段可按原值或全零回写；用户清空时发送 SN 恢复默认。SN 占满 16 B 时可原样发送这 16 B（无需 NUL）；其余无 NUL 的满 16 B 身份值整帧回 `02 02`。

| 偏移 | 字节数 | 字段 | 查询应答 | 设置 |
| --- | ---: | --- | --- | --- |
| 0 | 1 | enable | 当前开关 | 0 或 1 |
| 1 | 1 | status | MQTT 在线为 1，其余为 0 | 忽略 |
| 2 | 16 | Client_ID | 当前有效 Client ID（默认 SN），补零；超过 16 B 时回全零 | 最多 15 B，NUL 结尾（或精确 16 B SN）；全零表示不修改；等于 SN 表示用 SN |
| 18 | 16 | Username | 当前有效 Username（默认 SN），补零；超过 16 B 时回全零 | 同 Client_ID |
| 34 | 16 | Pwd | 全零（不回读密码） | 最多 15 B，NUL 结尾；全零表示不修改 |
| 50 | 32 | ip | broker 地址，补零；超过 31 B 时回全零 | 最多 31 B，NUL 结尾；全零表示不修改 |
| 82 | 4 | port | 小端 u32，如 8883 = `B3 22 00 00` | 小端 u32，1–65535 |
| 86 | 1 | ext_ver | 实际返回版本（1 / 2 / 3） | 必须与负载长度匹配（见下） |
| 87 | 1 | ca_flags | bit0 = `ca_custom` | bit0 选自定义 CA，其余位须为 0 |
| 88 | 1 | ca_state | 0 未导入，1 有效，2 过期或无效，3 设备时间未知 | 忽略 |
| 89 | 1 | mqtt_state | v2+：当前 MQTT 连接状态（0–5，见下表） | 忽略 |
| 90 | 1 | mqtt_error | v2+：当前失败原因码（V3.1.2 为 0–5；V3.1.4+ 扩展至 0–7，见下表） | 忽略 |
| 91 | 1 | tls | v3：0 明文，1 TLS 1.2 | 0 或 1；`0xFF` 保持当前值 |
| 92 | 2 | interval_s | v3：上报间隔秒，小端 u16（1–3600） | 小端 u16，1–3600；`0` 保持当前值 |

- **查询**：空载荷或首字节 `00` 回 86 B（兼容 2.0.0）；首字节 `01` 回 89 B（`ext_ver=1`）；`02` 回 91 B（`ext_ver=2`）；`03` 及更高版本回 94 B（`ext_ver=3`，后续版本向后追加）。App 按应答长度与 `ext_ver` 判断设备能力，对接老固件时回退到 86/89 B。
- **设置**：接受 86 B（基本）；88 B 或 89 B（`ext_ver=1`）；91 B（`ext_ver=2`）——以上扩展写均只取前 88 B；94 B（`ext_ver=3`）额外写入 `tls` 与 `interval_s`，与基础字段同组原子提交。写入 Flash 成功后回 `01 01`；长度与 `ext_ver` 不匹配或任一字段非法（如 `tls` 非 0/1/0xFF、`interval_s > 3600`）回 `02 02`，整组不生效。
- **TLS 与端口联动（APP-07）**：由 App 在界面联动，用户切换 TLS 开关时在同一次 v3 设置中同步改 `port`（常用 `8883` / `1883`）；固件不会自动修改端口。
- 身份、地址、密码栏只能整栏全零（不修改），或是以 NUL 结尾的有效字符串。首字节为 0 而后面还有非零字节，整帧拒绝。
- `ca_custom=1` 要求设备已导入可用 CA（`ca_state` 为 `1` 或 `3`）。未导入或证书无效时回 `02 02`。


### APP-09 MQTT 状态与失败原因（0x33 v2/v3）

`QUERY` 负载为单字节 `02` 返回 91 B（`ext_ver=02`），为 `03` 返回 94 B（`ext_ver=03`，在 91 B 后追加 `tls` 与 `interval_s`）。偏移 89–90 的状态与原因码含义如下；若收到旧固件的 86 B 应答，可再用 `01` 查询 CA，MQTT 仅显示原在线标志。

| 偏移 | 字段 | 含义 |
| ---: | --- | --- |
| 89 | `mqtt_state` | 当前连接状态 |
| 90 | `mqtt_error` | 当前可显示的失败原因 |

| `mqtt_state` | App 文案 | 设备判定 |
| --- | --- | --- |
| `0x00` | 已关闭 | MQTT 开关关闭 |
| `0x01` | 等待 4G 网络 | MQTT 已开启，蜂窝数据会话未就绪 |
| `0x02` | 正在连接 | 正在建立 MQTT 连接 |
| `0x03` | 在线 | MQTT 会话在线 |
| `0x04` | 连接失败，等待重试 | 最近一次连接失败，处于重试等待 |
| `0x05` | 正在断开 | 正在关闭 MQTT 会话 |

| `mqtt_error` | App 文案 | 设备判定 |
| --- | --- | --- |
| `0x00` | — | 当前无失败原因或尚未判定 |
| `0x01` | 4G 数据未就绪 | 蜂窝数据会话未就绪 |
| `0x02` | Broker 建链或 TLS 失败 | TCP/TLS 建链或 TLS 配置阶段失败 |
| `0x03` | Broker 认证失败 | CONNACK 4 或 5，用户名/密码错误或未授权 |
| `0x04` | Broker 拒绝连接 | CONNACK 1、2 或 3，协议版本、Client ID 或服务可用性问题 |
| `0x05` | MQTT 连接异常 | 其他连接、订阅或会话异常 |
| `0x06` | 参数或配置无效（V3.1.4+） | 0x33 SET 长度/版本不符、字段含空格或非法字符、端口/标志/间隔越界 |
| `0x07` | 未导入有效 CA 或证书已过期（V3.1.4+） | `ca_custom=1` 但 MQTT CA 未导入或已过期 |

开关关闭或恢复在线后，错误码为 `0x00`。App 在物联网平台页同时显示状态和非零失败原因，未知码显示「状态未知」或「连接异常」。0x33 返回的是设备状态，不是配置写入结果，也不透传模组原始错误码。

## 1.3 进入网页配置：0x28

SET 负载 8 B，`[0]=1` 时设备回 `01 01`，约 250 ms 后重启进入 Wi-Fi 网页配置模式，热点 `P2-<SN>`，地址 `192.168.10.12`。查询回 `[0]=0`（蓝牙模式下恒为 0），`[1..4]` 为 SoftAP IP。App 可据此提示用户连接热点，进行网页 OTA 升级。

## 1.4 分包上传 CA：0x34

为支持客户私有服务器，新增蓝牙消息分包上传 CA（PEM 最大 4,096 B，单帧载荷上限 1,024 B），消息号 `0x34`，V3.1.2 已实现。

相对 V3.1.1 手册的修订：每条子命令首个参数增加 `target`，一套消息管理三类服务器的 CA；结果码与网页、MQTT 通道统一（见 3.4）。

| 子命令（载荷首字节） | 负载（小端） | 应答 |
| --- | --- | --- |
| `0x00` INFO（查询） | `target u8` | `result u8` + `ca_state u8` + `size u16` + `sha256[32]` + `not_after`（`year u16`、`month u8`、`day u8`）+ `cn_len u8` + Subject CN（≤64 B，UTF-8） |
| `0x01` BEGIN（设置） | `target u8` + `total_len u16`（1–4096）+ `crc32 u32`（整份 PEM，IEEE 802.3） | `result u8` |
| `0x02` DATA（设置） | `offset u16` + `len u16`（1–512）+ 数据 | `result u8` |
| `0x03` END（设置） | — | `result u8` + `sha256[32]`（成功时） |
| `0x04` DELETE（设置） | `target u8` | `result u8` |

- `target`：`0x01` MQTT、`0x02` NTRIP、`0x03` HTTP。
- `ca_state`：`0` 未导入，`1` 有效，`2` 已过期或尚未生效，`3` 设备时间未知、无法判断有效期。
- 同一时刻只允许一个上传会话。BEGIN 后 30 s 无 DATA、蓝牙断开或收到非法 DATA（偏移/长度不符），当前未封存会话立即作废，已存证书不变，可重新发起 BEGIN。
- END 依次校验长度、CRC32、PEM 解析、CA 属性与有效期（3.3），全部通过后原子写入 Flash 并替换旧证书，失败时旧证书保持不变。
- 设备不内置 CA 后，0x33 的 `ca_custom` 只保留兼容含义：MQTT 目标已导入可用 CA（`ca_state` 为 `1` 或 `3`）时为 1。App 以 INFO 的 `ca_state` 为准显示证书状态。

---

# 第二部分 MQTT 平台接口（v1.0.1 + CA3 + v1.1）

## 2.1 连接、TLS 与主题

- **协议**：标准 MQTT 3.1.1，Clean Session = `true`，Keep Alive = `60 s`（固件显式下发 `AT+QMTCFG="keepalive",2,60`）。v1.1 固件已移除 ThingsBoard 兼容路径（`mqtt.tb` / `autoTb` / `genAlarm` 及 `v1/devices/*`）。
- **传输**：仅 TLS 1.2（端口 `8883`；1883 仅限隔离调试）。IP 直连时证书须同时含 `DNS:<IP>`、`IP:<IP>` SAN 及 `keyUsage=critical,digitalSignature`（有 EKU 时含 `serverAuth`）；域名连接须含 `DNS:<host>`。
- **身份**：默认 `username = clientId = <SN>`（单主题段，禁 `/` `+` `#` NUL，预留 `me` 与服务账号名）+ 口令。经网页、控制台或 NVS 配置的 `mqtt.client_id` 与 `mqtt.user` 支持 **0–63 B** 可见 ASCII（`0x21..0x7E`，排除 `"` `\` `;` `,`），留空或填 SN 时用 SN（蓝牙 `0x33` 沿用 ≤15 B + NUL 或精确 16 B SN，配置 >16 B 时查询回全零）。平台须保证 Client ID 在 broker 内唯一、一个 Username 只授权一个登记 SN。业务主题与 LWT 始终用 SN。服务器用独立账号与唯一 `clientId`。
- **CA**：服务器证书链须能被设备已导入的 CA 验证。V3.1.2 不内置 CA，首次导入见 0.1 与第三部分，远程轮换见 2.6。
- **包长**：按整个 UTF-8 payload 字节数计，以 `dev.caps.limits` 为准（P2：下行 ≤ `1500 B`，上行 ≤ `1024 B`，`max_inflight = 1`）。

| 主题 | 方向 | QoS | Retain | 说明 |
| --- | --- | ---: | --- | --- |
| `p2/<SN>/req` | 服务器 → 设备 | 1 | **否** | 下行请求，设备**唯一订阅主题**（broker 须禁止/清理 retain） |
| `p2/<SN>/resp` | 设备 → 服务器 | 1 | 否 | 上行应答 |
| `p2/<SN>/evt` | 设备 → 服务器 | 1 | 否 | 设备事件 |
| `p2/<SN>/online` | 设备/LWT → 服务器 | 1 | **是** | `{"online":true}` / LWT `{"online":false}` |
| `p2/<SN>/telemetry` | 设备 → 服务器 | 0 | 否 | v1.1 结构化周期遥测（见 2.5） |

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
| `64` | `CA_PARSE_FAIL` | `cfg.ca.set`：不是有效 PEM 证书或 X.509 解析失败（见 3.4） |
| `65` | `CA_NOT_CA` | `cfg.ca.set`：证书不是 CA（缺少 `basicConstraints CA:TRUE`） |
| `66` | `CA_EXPIRED` | `cfg.ca.set`：证书已过期或尚未生效 |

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

## 2.4 操作接口（12 项基础 + 2 项 v1.1 + 2.6 的 `cfg.ca.*` 3 项，共 17 项）

### dev.caps：上线能力协商（必须先调用）

```json
// req
{"v":1,"id":1001,"op":"dev.caps","args":{},"ts":1796282400000}
// resp
{"v":1,"id":1001,"code":0,"msg":"ok","data":{
  "fw":"V3.1.2","proto":[1],
  "ops":[{"op":"dev.caps","ver":1},{"op":"dev.status","ver":1},
         {"op":"fence.list","ver":1},{"op":"fence.get","ver":1},
         {"op":"fence.put","ver":1},{"op":"fence.patch","ver":1},
         {"op":"fence.del","ver":1},{"op":"fence.sync.begin","ver":1},
         {"op":"fence.sync.commit","ver":1},{"op":"fence.sync.abort","ver":1},
         {"op":"alarm.profile.get","ver":1},{"op":"alarm.profile.set","ver":1},
         {"op":"alarm.profile.list","ver":1},{"op":"alarm.remote","ver":1},
         {"op":"cfg.ca.get","ver":1},{"op":"cfg.ca.set","ver":1},
         {"op":"cfg.ca.reset","ver":1}],
  "limits":{"max_down_bytes":1500,"max_up_bytes":1024,"slots":10,
            "max_points":40,"types":16,"sounds":4,"max_inflight":1}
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
| `limits.sounds` | int | 音型数（V3.1.2 为 1；V3.1.4+ PR #4 G9 外置喇叭已提至 `4`，`sound=0..3`；板载蜂鸣器单音，外置喇叭区分四种音型） |
| `limits.max_inflight` | int | 最大并发未结请求数（P2 为 1） |

若应答缺少 `ops`、`limits` 或 `fw`（旧固件），平台应关闭围栏与档案写入功能。

### dev.status：设备状态快照（v1.1 向后兼容扩展）

```json
{"v":1,"id":1002,"op":"dev.status","args":{}}
{"v":1,"id":1002,"code":0,"msg":"ok","data":{
  "net":"online","fix":"fixed","set_ver":12,"alarm":0,"profile_rev":2,
  "soc":87,"charging":0,"csq":24,"uptime_s":3605,"net_rtk":1,"remote_alarm":0}}
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `net` | string | 应答时固定 `"online"` |
| `fix` | string | GNSS 定位状态：`none` / `single` / `dgps` / `float` / `fixed` |
| `set_ver` | u32 | 整套围栏修订号（单调递增，用于判断是否需要对账） |
| `alarm` | int | 综合围栏报警状态：`0` 正常、`1` 报警、`2` 无定位 |
| `profile_rev` | u32 | 报警档案全表修订号（v1.1 始终返回） |
| `soc` | int | （v1.1 可选）电池电量 `0..100`（未知时省略） |
| `charging` | int | （v1.1 可选）充电状态 `0` / `1`（未知时省略） |
| `csq` | int | （v1.1 可选）蜂窝信号强度 `0..31`（未知或 99 时省略） |
| `uptime_s` | u32 | （v1.1 可选）设备开机运行秒数（未知时省略） |
| `net_rtk` | int | （v1.1 可选）4G NTRIP RTK 差分状态 `0` / `1`（未知时省略） |
| `remote_alarm` | int | （v1.1 可选）服务端远程报警激活状态 `0` / `1`（未知时省略） |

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
| `sound` | int | 音型索引（`0..limits.sounds-1`；V3.1.2 为 0，V3.1.4+ 为 `0..3`，板载蜂鸣器单音、外置喇叭区分四音型） |
| `blink_ms` | int\|null | `null` 设备默认节奏、`0` 常亮、`100..2000` 闪烁周期 ms |
| `motor` | int | 振动 `0/1`（实际输出与围栏记录的开关取交集） |

### alarm.profile.list（v1.1）：一次读取全部报警档案

```json
{"v":1,"id":1018,"op":"alarm.profile.list","args":{}}
{"v":1,"id":1018,"code":0,"msg":"ok","data":{"profile_rev":2,"items":[
  {"type":0,"mode":1,"sound":0,"blink_ms":null,"motor":1},
  {"type":1,"mode":2,"sound":0,"blink_ms":0,"motor":0}]}}
```

按 `type` 从 `0` 升序单包返回全部 `limits.types`（P2 为 16）条报警档案及 `profile_rev`，单包严格 ≤ 1024 B。允许错误码：`1`、`2`、`6`、`7`、`10`。

### alarm.remote（v1.1）：服务端远程报警控制

```json
{"v":1,"id":1019,"op":"alarm.remote","args":{"active":1}}
{"v":1,"id":1019,"code":0,"msg":"ok","data":{"active":1}}
```

- `active` 为严格整数 `0`（停止）或 `1`（激活）；缺失或非整数类型回 `1 BAD_REQUEST`，越界回 `3 OUT_OF_RANGE`。
- 同 `id` 重试受设备 8 条 RAM 缓存幂等保护；每次新的 `active:1` 启动或刷新 10 分钟安全超时，收到 `active:0` 立即停止。允许错误码：`1`、`2`、`3`、`5`、`7`、`10`。

## 2.5 设备事件、在线态与结构化遥测

事件发到 `p2/<SN>/evt`（QoS 1，无 retain）。公共字段：`v`（固定 1）、`evt`；可选成对出现 `ts`（Unix ms UTC）与 `ts_src`（`gnss` / `server` / `browser`），设备没有可靠时间时两者都省略，平台记接收时间。

```json
{"v":1,"evt":"fence.changed","scope":"slot","slot":0,"ver":4,"set_ver":8,"src":"web","ts":1796282431387,"ts_src":"server"}
{"v":1,"evt":"fence.changed","scope":"set","set_ver":9,"src":"mqtt"}
{"v":1,"evt":"fence.alarm","slot":0,"ver":4,"type":0,"state":"enter","alarm":1,"position":{"lat":31.23,"lon":121.47},"ts":1796282435000,"ts_src":"gnss"}
{"v":1,"evt":"dev.boot","fw":"V3.1.2","set_ver":8,"profile_rev":2}
{"v":1,"evt":"dev.ca","target":"mqtt","sha256":"<hex>","applied":false,"reason":"timeout"}
{"v":1,"evt":"net","since_ms":65000}
```

| `evt` | 说明 |
| --- | --- |
| `fence.changed` | 围栏变更。`scope` 为 `slot`（附 `slot`/`ver`）或 `set`；`src` 为写入来源 `web`/`bt`/`mqtt`/`console`。平台据此幂等对账 |
| `fence.alarm` | 进出报警，仅有效定位时触发。`state` 为 `enter`/`exit`，`alarm` 为该槽当前报警态，`position` 为 WGS-84 坐标。设备在 RAM 维护 8 槽环形缓冲跨断线/重连（离线超 8 条覆盖最旧项），收到 QoS 1 PUBACK 后才出队 |
| `dev.boot` | 开机首次订阅完成，附当前版本，提示平台核对 |
| `net` | 断线 ≥60 s 后恢复，`since_ms` 为断线时长 |
| `dev.ca` | MQTT CA 候选试连结束，`applied` 为是否生效；失败附 `reason`（`tls`/`mqtt`/`timeout`/`storage`/`aborted`），见 2.6 |

在线态与结构化遥测：

- `p2/<SN>/online`（QoS 1，retain）：`{"online":true}` 上线；`{"online":false}` 正常下线或 LWT。
- `p2/<SN>/telemetry`（v1.1，设备 → 平台，QoS 0，非保留，按 `mqtt.interval` 上报，单包 ≤ 1024 B）：
  ```json
  {"v":1,"fix":"fixed","alarm":0,"set_ver":12,"profile_rev":2,"net_rtk":1,"lat":31.230416,"lon":121.473701,"alt_m":12.345,"sats":24,"soc":87,"charging":0,"csq":24,"gga":"$GNGGA,..."}
  ```
  - 必填：`v`（`1`）、`fix`（`none|single|dgps|float|fixed`）、`alarm`（`0` 正常 / `1` 报警 / `2` 无定位）、`set_ver`（u32）、`profile_rev`（u32）。
  - 可选（无效或未知时省略）：`net_rtk`（`0|1`）、`lat`（`[-90,90]`）、`lon`（`[-180,180]`）、`alt_m`（海拔米）、`sats`（`0..255`）、`soc`（`0..100`）、`charging`（`0|1`）、`csq`（`0..31`）、`gga`（原始 NMEA GGA，有效且通过门控时上报）。
- 旧版 ThingsBoard 通道 `v1/devices/me/telemetry` 与 `v1/devices/<SN>` 已在 v1.1 固件中移除，由 `p2/<SN>/telemetry` 与 `alarm.remote` 替代。

## 2.6 CA 证书管理：`cfg.ca.*`

设备在 `dev.caps.ops` 宣告 `cfg.ca.get`、`cfg.ca.set`、`cfg.ca.reset` 后，平台启用远程查询和更换；旧设备返回 `2 UNSUPPORTED`。写入与删除仅接受于已通过服务端证书验证的活动 TLS 会话。

```json
{"v":1,"id":2001,"op":"cfg.ca.get","args":{"target":"mqtt"}}
{"v":1,"id":2001,"code":0,"msg":"ok","data":{"target":"mqtt","state":"valid","sha256":"<hex>","size":1284,"not_after":"2036-11-22","cn":"RTK MQTT Test CA","pending_sha256":null}}
{"v":1,"id":2002,"op":"cfg.ca.set","args":{"target":"mqtt","sha256":"<hex>","size":1284,"page":0,"pages":2,"pem_b64":"<chunk>"}}
{"v":1,"id":2002,"code":0,"msg":"ok","data":{"target":"mqtt","sha256":"<hex>","staged":false,"applied":false}}
{"v":1,"id":2003,"op":"cfg.ca.set","args":{"target":"mqtt","sha256":"<hex>","size":1284,"page":1,"pages":2,"pem_b64":"<chunk>"}}
{"v":1,"id":2003,"code":0,"msg":"ok","data":{"target":"mqtt","sha256":"<hex>","staged":true,"applied":false}}
{"v":1,"id":2004,"op":"cfg.ca.reset","args":{"target":"ntrip"}}
```

| 字段 | 说明 |
| --- | --- |
| `target` | `mqtt`、`ntrip`、`http` |
| `state` | `none` 未导入 / `valid` 有效 / `expired` 过期或未生效 / `time_unknown` 设备时间未知 |
| `sha256` / `size` | 整份 PEM 的 SHA-256（小写十六进制）与字节数（1–4096）。`set` 每页都带同一组值，作为会话标识 |
| `not_after` / `cn` | 证书链最早到期日（UTC）与第一张证书的 Subject CN |
| `page` / `pages` / `pem_b64` | 页号从 0 起，固定原文页长 768 B，末页为剩余字节，整条请求须 ≤1500 B |
| `pending_sha256` | 仅 `mqtt`。有候选期间暂停业务应答，在线查询返回 `null`，平台以末页的 `staged` 判断是否已暂存 |
| `staged` / `applied` | MQTT 末页暂存成功为 `true/false`；NTRIP、HTTP 末页写入成功为 `false/true`。MQTT 最终结果由 `dev.ca` 事件或重连后的摘要查询确认 |

- **`mqtt` 目标两段提交**：旧链路确认末页 QoS 1 应答后，设备开始 60 s 试连。候选通过 TLS、CONNECT 与订阅确认后写入正式槽，写入成功才公告上线。失败回滚到旧 CA，恢复在线后发 `dev.ca`。事件可能缺失，平台用新 ID 查询正式摘要对账。
- **`ntrip` / `http` 目标**：收齐校验后直接替换，`applied=true`。
- 页必须按序发送；错序、会话参数变化、断线或 60 s 无有效进展会丢弃未完成上传。`cfg.ca.reset` 删除该目标的自定义 CA；如果固件未预装 MQTT CA，删除后需通过本地通道恢复，平台界面须二次确认。
- 平台只能读取摘要和元数据，设备不回传 PEM 内容。

## 2.7 平台需要实现的事项

上线前必须完成：

1. **TLS 与 broker 安全**：broker 只开 TLS 1.2（8883），证书满足 2.1 的 SAN 要求；按登记 SN 做严格 ACL 隔离（设备只读 `p2/<SN>/req`，只写 `resp`/`evt`/`online`/`telemetry`）；禁止 `req` retain；测试与生产使用不同 CA。设备初始 CA 通过第三部分接口导入，后续远程轮换按 2.6 执行。
2. **账号、权限与审计**：多用户、RBAC（只读/编辑/管理员）、SSO、操作审计、登录限速；凭证进密钥管理，不落库、不进日志、不可导出。
3. **设备注册与凭证**：SN 白名单与合法性校验；broker 账号与 ACL 自动签发、吊销；SN 复用或换板时清理镜像基线与离线队列。
4. **持久化与多实例**：使用生产数据库，分表存镜像、冲突、离线队列、事件、流水并设保留期；多实例下保证单 SN 串行下发、`id` 持久化单调递增。
5. **协议闭环**：上线时 `dev.caps` → `dev.status` → `fence.list` → 按需 `fence.get` 全量对账（支持 `alarm.profile.list` 时优先单次拉取全表）；定期对账并告警异常；`code=9` 冲突时保留草稿由用户确认，禁止自动覆盖；离线队列默认 300 s TTL，设备上线对账、核对前提后再下发。
6. **坐标系**：线路上固定 WGS-84。前端底图若为 GCJ-02/BD-09，须在前端双向转换。

建议：批量替换事务 UI（设备宣告 `fence.sync.*` 时开放）、多边形前置校验（3–40 点、首尾重合、跨日界线）、报警档案编辑与业务类型名映射、`alarm.remote` 远程报警与 `p2/<SN>/telemetry` / 扩展 `dev.status` 监控、`fence.alarm` 地图高亮与事件时间线、多设备分组下发。

以下由设备决定，平台不能改：P2 硬件上限（10 槽 / 40 点 / 16 档案 / 音型数按 `dev.caps.limits.sounds`：V3.1.2 为 1、V3.1.4+ 为 4 / 下行 1500 B / 上行 1024 B / `max_inflight=1`）、版本号由设备分配、EC600U 仅支持 TLS 1.2、双向 TLS（未实现）。运行期 CA 更新见 2.6 与第三部分。

---

# 第三部分 CA 证书上传与校验

本部分是固件、App 与平台三方共用的约定。第一部分 1.4（蓝牙 0x34）和第二部分 2.6（MQTT `cfg.ca.*`）只描述各自的报文格式，存储、校验和结果码以本部分为准。

## 3.1 目标与原则

- 客户固件和后续测试固件**不预编译任何 CA**。设备出厂没有 CA，按部署的服务器导入。
- 一台设备最多保存三份 CA，分别对应 MQTT、NTRIP、HTTP 三类服务器，互不覆盖。
- 三个上传入口（蓝牙 0x34、网页、MQTT `cfg.ca.*`）共用一套校验和存储，任一入口写入的证书其余入口都能读到摘要。
- 证书只是信任锚，不是机密，但设备不回传 PEM 原文，日志只打印 SHA-256 前 8 字节。

## 3.2 存储位置

上传的 CA 存在 **cfg 配置分区**（分区表中标签为 `spiffs`、偏移 `0x3D0000`、128 KB，实际按 NVS 格式使用）的独立命名空间 `ca` 中。不覆盖编译进固件的 CA，也不新增分区。

| 键 | 内容 |
| --- | --- |
| `ca/mqtt` | 单条 blob：`ver u8`、`rsv u8`、`size u16`、`sha256[32]`、`not_after u32`（Unix 秒）、PEM 原文（≤4096 B）。整条 ≤4136 B |
| `ca/ntrip` | 同上 |
| `ca/http` | 同上 |
| `ca/mqtt_new` | 仅 MQTT 远程两段提交期间的暂存证书，生效或回滚后删除 |

选择理由：

| 方案 | 结论 | 原因 |
| --- | --- | --- |
| 覆盖固件内置 CA | 否 | 内置 CA 位于 OTA 应用分区的镜像内，改写会破坏镜像校验，下次 OTA 也会被覆盖；客户固件不再内置 CA |
| 新建证书专用分区 | 否 | 4 MB Flash 已分配到 `0x400000`，布局与旧 P2 固件共用（ADR-0022）。分区表不能经 OTA 更新，整机设备只能 OTA，新分区无法下发 |
| cfg 分区独立命名空间 | **采用** | 分区已存在，与系统 NVS 隔离，OTA 不影响。NVS 单键写入是原子的，写新值成功后才失效旧值，掉电不会留下半份证书。cfg 共 4,032 个条目，三份 4 KB 证书约占 400 个（约 10%） |

各类证书的生效方式：

- **恢复出厂行为**：恢复出厂设置不清除 `ca` 命名空间，以免清除信任锚导致设备无法重连服务器；需要删除证书时须调用蓝牙 `0x34 DELETE`、网页 `/ca/delete` 或 MQTT `cfg.ca.reset`。
- **MQTT**：从 `ca/mqtt` 读取自定义证书，通过 `AT+QFUPL` 导入模组 UFS，再用 `AT+QSSLCFG="cacert"` 绑定。正常连接按 `UFS:n3a_<SHA-256 前 16 位>.pem` 复用模组文件，远程试连使用独立的 `UFS:n3a_trial.pem`。V3.1.2 不预装 CA，未导入 MQTT CA 且开启 TLS 时设备拒绝拨号。
- **NTRIP / HTTP**：`ca/ntrip` 供 NTRIP over TLS（G3，`ntrip.tls` 开关）校验 caster；`ca/http` 供 HTTPS 证书链探测（CA4）。

## 3.3 校验流程

三个入口在写 Flash 前按以下顺序校验，任一步失败即返回对应结果码（3.4），已存证书保持不变。

1. `target` 是 `mqtt`、`ntrip`、`http` 之一。
2. 总长 1–4,096 B。
3. 传输完整性：蓝牙比对 BEGIN 声明的 CRC32；MQTT 比对请求声明的 SHA-256；网页若带 `X-Ca-Sha256` 头则比对 SHA-256。
4. PEM 解析：内容只含 `-----BEGIN CERTIFICATE-----` 块，用 mbedTLS 逐张解析 X.509，1–4 张。
5. CA 属性：每张证书须含 `basicConstraints CA:TRUE`。误传服务器自身的叶子证书在这一步拒绝。
6. 有效期：有 GNSS UTC 时检查链中每张证书的 `notBefore ≤ 当前时间 ≤ notAfter`，否则记录 `time_unknown`。MQTT 试连仍由模组检查服务端证书和主机名。
7. 原子写入 `ca/<target>`，更新运行态摘要，MQTT 目标触发重连（远程通道见 2.6 两段提交）。

支持 1–4 张证书组成的 PEM 链。

## 3.4 结果码（三个通道统一）

| 含义 | 0x34 `result` | 网页 `err`（HTTP 状态） | MQTT `code` |
| --- | ---: | --- | --- |
| 成功 | 0 | —（200） | `0` OK |
| 另一上传会话进行中 | 1 | `busy`（409） | `5` BUSY |
| 长度为 0 或超过 4,096 B | 2 | `size`（413） | `3` OUT_OF_RANGE |
| 偏移或页号不连续、会话不存在或超时 | 3 | `timeout`（408，`POST /ca` 超时） | `8` TXN_INVALID |
| CRC32 或 SHA-256 不符 | 4 | `digest`（400） | `4` CRC_MISMATCH |
| 不是 PEM 证书或 X.509 解析失败 | 5 | `not_pem`（400） | `64` CA_PARSE_FAIL |
| 证书不是 CA | 6 | `not_ca`（400） | `65` CA_NOT_CA |
| 已过期或尚未生效 | 7 | `expired`（400） | `66` CA_EXPIRED |
| 写 Flash 失败 | 8 | `storage`（500） | `6` STORAGE_FAIL |
| `target` 非法 | 9 | `target`（400） | `1` BAD_REQUEST |
| 查询或删除的目标未导入 | 10 | `not_found`（404） | 查询 `0`（`state=none`），删除 `32` NOT_FOUND |

## 3.5 网页接口（Wi-Fi 配置模式）

设备进入 Wi-Fi 网页配置模式（0x28 或控制台 `radio wifi`）后，在 `http://192.168.10.12/` 提供以下接口，网页“系统 → 证书”页调用同一组接口。

> **注（V3.1.4+）**：PR #4 起所有 `/ca*` 接口要求 `rtk_sid` 登录 Cookie，使用 `curl` 前需先登录保存 Cookie（例如 `curl -c /tmp/rtk.cookie -H 'Content-Type: application/json' -d '{"username":"admin","password":"<口令>"}' http://192.168.10.12/auth/login`），并在下方命令附加 `-b /tmp/rtk.cookie`。

```sh
# 查询
curl 'http://192.168.10.12/ca/info?target=mqtt'
# {"ok":true,"target":"mqtt","state":"valid","size":1284,"sha256":"<hex>","not_after":"2036-11-22","cn":"RTK MQTT Test CA"}

# 上传：请求体为 PEM 原文，X-Ca-Sha256 可选
curl --data-binary @ca.pem -H 'Content-Type: application/x-pem-file' \
     -H "X-Ca-Sha256: $(sha256sum ca.pem | cut -d' ' -f1)" \
     'http://192.168.10.12/ca?target=mqtt'
# 失败示例 {"ok":false,"err":"not_ca","code":6}

# 删除
curl -X POST 'http://192.168.10.12/ca/delete?target=mqtt'
```

未导入时 `/ca/info` 返回 `{"ok":true,"target":"mqtt","state":"none"}`。`code` 与 0x34 的 `result` 相同。

## 3.6 测试证书样本

蓝牙 `0x34`、网页 `/ca` 与 MQTT `cfg.ca.*` 共用同一套校验规则，联调时可使用以下 5 份 OpenSSL 样本覆盖成功与失败路径：

| 文件 | 生成方式 | 期望结果码（0x34 / 网页 / MQTT） |
| --- | --- | --- |
| `ca-valid.pem` | `openssl req -x509 -newkey rsa:2048 -nodes -days 3650 -subj '/CN=P2 Test CA' -addext basicConstraints=critical,CA:TRUE -keyout ca.key -out ca-valid.pem` | `0` / 200 / `0` |
| `ca-expired.pem` | 同上，把 `-days 3650` 换成 `-not_before 20200101000000Z -not_after 20210101000000Z` | `7` / 400 `expired` / `66` |
| `leaf.pem` | `openssl req -x509 -CA ca-valid.pem -CAkey ca.key -newkey rsa:2048 -nodes -days 365 -subj '/CN=broker' -addext basicConstraints=critical,CA:FALSE -keyout leaf.key -out leaf.pem` | `6` / 400 `not_ca` / `65` |
| `big.pem` | 拼接多张证书使总长 >4,096 B | `2` / 413 `size` / `3` |
| `garbage.pem` | 任意文本 | `5` / 400 `not_pem` / `64` |
