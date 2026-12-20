# 交接补充：已测总结、平台不可改项、同事待完善/新增与 TLS 1.2 预留

适用基线：冻结协议 **v1.0.1** + **CA3** + **v1.1** 扩展、设备 P2 v1.41、测试服务 `server/fence-test`。详细 HIL 证据与未测项见 [KNOWN-LIMITATIONS.md](KNOWN-LIMITATIONS.md)。本文汇总四件事：**已测到什么程度**、哪些东西平台侧**改不了**、同事**要补什么**、**TLS 1.2 与 CA 管理怎么接**。

## 1. 当前已测范围总结（MQTT 电子围栏服务端 + 真机联调）

| 维度 | 已验证内容 | 结论与证据 |
| --- | --- | --- |
| 协议与契约（S0 + CA3 + v1.1 + G6） | 冻结协议 v1.0.1、6 份 Draft-07 Schema（基础 3 份 + `ca3.json` + `v1_1.json` + `cfg.json`）、编解码/CRC/分页/操作/事件/CA3/v1.1/G6 向量 | `frozen.sha256` 167/167 项 `OK`；`check_spec.py` 8/8 组 `PASS`。 |
| 测试服务与一致性（S1/S3） | `fence-svc`（REST/WS/SQLite/离线队列/冲突/批量事务）、前端地图与逐点坐标编辑（含批量粘贴 `lat,lon`、Alarm Profile 0–15 映射）、TLS 1.2 选项预留 | Vitest 9 个测试文件 **214/214 PASS**（含 `mqttTls` 单测、`server` 12/12、`device` 31/31）；`typecheck`、`build` PASS；Playwright E2E 15/15 PASS（S3）。 |
| 真机 VPS TLS 1.2 联调（S2/F4） | P2 v1.41（ESP32 + CM680 + EC600U）连 VPS `mqtts://...:8883`（TLS 1.2）：全部 12 项操作、40 点 `fence.put`（~975 B）+ 2 页 `fence.get`（664 B，CRC 一致）、600–1,500 B 下行阶梯（1,500 B 约 262 ms，`rx_dropped=0`）、两轮整套双组切组、`code=9/32/33`、报警档案、2080 室内时间屏蔽 | **PASS**（蓝牙/Wi-Fi 堆与栈均在预算内），见 `WP-FENCE-SRV-HIL.md`。 |
| 跨通道互通（F3b/F3c） | 设备本地 Wi-Fi Web/WS 分页 `fence.put`（3 页 40 点与 1 页 4 点）、`patch`/`del` 触发 `fence.changed src="web"`，VPS 自动对账拉回 40 顶点一致 | **PASS**，见 `F3b-HIL.md`、`OLED-MQTT-F3c-fw.md`。 |
| 尚未真机执行（NOT_RUN） | MQTT 批量 `fence.sync` 切组瞬间物理断电（注：单槽 `put`/`del` 6+6 注入点物理断电已随 PR #13/#16 HIL PASS，见 `HIL-fence-powerloss.md`）、室外有星 `fence.alarm` 边界进出事件、实机 LED/声振目视校准、真实手机浏览器交互、公司生产平台与生产 broker 接入复测 | 见 [KNOWN-LIMITATIONS.md](KNOWN-LIMITATIONS.md) 与 §5 验收清单。 |

## 2. 平台侧无法修改的部分（改动必须走固件或协议版本流程）

| 类别 | 固定内容 | 平台应对 |
| --- | --- | --- |
| 线路契约 | 协议 v1.0.1 的主题、信封、操作、错误码、Schema 与向量均已冻结（`frozen.sha256`）。 | 只按 caps 能力使用；需要新字段/操作走协议版本历史，先向固件侧提需求，勿在平台私自扩展线路格式。 |
| 容量上限 | P2：10 槽、每槽 ≤40 点、16 个 Type（= Alarm Profile 0–15）、4 个音型（`sound=0..3`，G9 起；此前为 1）、`max_inflight=1`、下行 ≤1,500 B、上行 ≤1,024 B。名称 ≤16 UTF-8 字节，规范化后全套唯一。 | 一律读 `dev.caps.limits` 校验，不得硬编码；UI 对超限提示而不是尝试下发。 |
| 记录格式 | 记录 `24 + 16×N` 字节，坐标量化 `1e-7°`（WGS-84 十进制度），首尾量化后不得重合，经度跨度 >180° 的多边形不支持（设备按局部 ENU 判定）。 | 编码前量化并去除重复闭合点；跨日界线围栏拆分或拒绝。 |
| 版本归属 | 槽 `ver`、整套 `set_ver`、`profile_rev` 均由设备生成并持久化，溢出回 `34`。本地（网页/蓝牙/控制台）改动优先，服务器写必须带 `if_*` 前提，冲突回 `9`。 | 禁止平台自增版本或自动换前提重试；`9` 后拉设备值，由用户确认再重提。 |
| 事务与缓存 | 设备只有一个暂存事务，60 s 无进展释放，设备侧断线/重启丢暂存；终态缓存 8 条、重启清空，大载荷 `fence.get` 至少保证 `max_inflight` 条精确重放；`fence.alarm` 在 RAM 维护 8 槽环形缓冲跨断线暂存（超 8 条覆盖最旧项），QoS 1 PUBACK 后出队；`alarm.remote` 激活具备 10 分钟安全超时。 | 平台重连/重启后必须先对账再开新 `txn`，不得续用旧事务。 |
| 时间 | 事件时间源优先级 GNSS > 服务器 > 浏览器；室内冷启动 UTC 已屏蔽（年份 <2024 或 ≥2080 视为无效）；v1 **不启用基于 `ts` 的防重放窗口**。 | 事件可能无 `ts`，用接收时间记录；防重放靠 TLS、Clean Session、`if_*` 前提与事务，不要依赖 `ts`。 |
| 下行包长 | EC600U 原文收包（`dataformat=2,0,0`）实测 1,500 B 可达，仅验证 P2/F4 组合。 | 其他模组/旧固件以其 caps 为准；旧 HEX 模式 >471 B 会静默截断。 |
| 传输与证书 | TLS 在 EC600U 模组内运行，仅 **TLS 1.2**，Keep Alive = `60 s`；设备不再内置 CA，首次连接前经网页 `/ca` 或蓝牙 `0x34` 导入，在线支持 CA3（`cfg.ca.get/set/reset`）远程轮换与失败自动回滚；v1.1 经网页/控制台/NVS 配置的 `mqtt.client_id` 与 `mqtt.user` 支持 0–63 B 可见 ASCII（空值回落 SN；蓝牙 `0x33` 沿用 ≤15 B 或精确 16 B SN，超 16 B 回全零）；当前设备只验证服务器，**未配置客户端证书**；IP 直连证书须同时含 `DNS:<IP>` 与 `IP:<IP>` SAN 及 `keyUsage=critical,digitalSignature`。 | 证书必须满足 SAN 要求，否则设备 `mqtt status` 显示 `last_step=open`、`last_error=open:5`。平台保证 Client ID 唯一且一账号绑定一台设备 SN，并按 CA3 流程运维轮换。 |
| 遥测与旧通道 | v1.1 仅使用标准 MQTT，已移除旧版 ThingsBoard `v1/devices/me/telemetry` 与 `v1/devices/<SN>`，改用 `p2/<SN>/telemetry`（QoS 0 结构化遥测）与 `alarm.remote`（标准信封操作）；设备仅订阅 `p2/<SN>/req`。 | 生产 ACL 放行 `p2/<SN>/telemetry`；仅在兼容未升级旧设备过渡期保留 `v1/devices/*` ACL，迁移后撤销。 |
| 设备本地网页 | 设备 Wi-Fi 模式本地网页走 WS，不经 MQTT；其修改以 `src="web"` 触发 `fence.changed`。 | 平台把它当作另一个写入方，靠对账与 `code=9` 处理。 |

## 3. 同事需要完善与新增的内容

测试服务 `server/fence-test` 是**联调与验收工具，不随交接**。公司平台需自行实现下列项目（括号内为测试服务现状）。

### 3.1 必须完成（上线前）

1. **身份与权限**（测试服务：单账户 admin/admin，会话仅存内存）：多用户、角色（只读/围栏编辑/档案编辑/管理员）、SSO、审计日志（谁在何时对哪台设备改了什么）、口令策略与登录限速。
2. **设备注册与凭证管理**（测试服务：设备按 SN 自动出现，MAX_DEVICES=1000）：SN 登记与白名单、`SN` 合法性校验（禁 `/ + # NUL`，预留 `me` 和服务账号名）、broker 账号与 ACL 自动生成/回收（可用 mosquitto Dynamic Security 或平台 broker 的对应机制）、SN 复用/换板时清除基线与离线队列。
3. **生产存储与保留**（测试服务：SQLite 单文件，事件 20,000 条/流水 50,000 条）：换成生产数据库，备份、迁移、按设备/时间的保留策略；围栏镜像、版本、冲突记录、离线队列、事件与请求流水分表。
4. **离线队列持久化与过期**（测试服务：队列在 SQLite，TTL 默认 300 000 ms）：多实例部署下串行化同一 SN 的下发，保证"上线→重取 caps→对账→逐项校验 TTL/前提→再发"。
5. **上线对账与周期对账的可观测性**：对账失败、版本倒退（SN 复用）、`caps` 变化、`code=6/9/32/34` 等需要告警与仪表盘，而不仅是日志。
6. **底图与坐标系**（测试服务：在线 OSM，WGS-84）：公司地图若为 GCJ-02/BD-09，必须在**平台前端**做坐标转换，**线路上始终是 WGS-84**；否则围栏在设备上会整体偏移数百米。
7. **TLS 与密钥运维**：见 §4。
8. **公网加固**：反向代理 HTTPS、HSTS、CSRF/Origin 校验、请求体上限、WS 同源校验、速率限制；凭证（口令、broker 密码、私钥）只进密钥管理，不入库、日志、流水与导出。

### 3.2 建议增加（体验与健壮性）

- **批量替换 UI**：测试服务只提供 `POST /api/devices/:sn/batch` 与管理员手动 op，未做批量编辑界面；平台需要时按 PLATFORM-GUIDE §5 的事务流程实现，并只在设备宣告 `fence.sync.*` 时启用。
- **多边形校验提示**：自交只告警（设备接受）、点数下限 3、首尾重合、经度跨度；与设备端 `validateRecord` 同口径提前拦截。
- **报警档案编辑**：16 类型的 `mode/sound/blink_ms/motor`，`sound` 受 `limits.sounds` 约束，`blink_ms` 取 `null`、`0` 或 `100–2000`；支持 `alarm.profile.list` 时单次拉取全表，展示 `profile_rev` 冲突。
- **远程报警与结构化遥测**：接入 `alarm.remote`（严格整数 `active:0|1`，10 分钟安全超时）以及 `p2/<SN>/telemetry` 结构化遥测。
- **`fence.alarm` 事件**：时间线、地图高亮、与围栏版本关联；设备无定位时不产生进出事件，不要补造。
- **多设备与分组**：按项目/组织分组、批量下发（逐台串行，注意每台独立冲突）。
- **设备健康**：`dev.status` 周期探测（含 v1.1 可选 `soc`/`charging`/`csq`/`uptime_s`/`net_rtk`/`remote_alarm`）、`p2/<SN>/telemetry`、`net` 事件（断线 ≥60 s）、`dev.boot` 重启次数、固件版本分布及 CA 有效期监控（`cfg.ca.get`）。
- **国际化与无障碍**：测试前端仅中文；类型名（业务含义）由平台自定义映射到 Profile 0–15，设备不存业务名。
- **自动化验收**：把 conformance 工具接入 CI，对目标 broker 与至少一台宣告完整能力的设备跑"测服务器/测设备"两个方向（见 [CONFORMANCE-GUIDE.md](CONFORMANCE-GUIDE.md)）。

### 3.3 需要与固件侧协商的事项（平台自己改不了）

| 事项 | 现状 | 需求去向 |
| --- | --- | --- |
| 运行期 CA 信任库更新/轮换 | **已实现**（网页 `/ca`、蓝牙 `0x34`、MQTT CA3 `cfg.ca.get/set/reset` + `dev.ca`） | 平台按 CA3 规范对接远程查询与两段轮换 |
| `APP-07/09` TLS 开关与失败原因展示 | **固件已实现**（蓝牙 `0x33` v2/v3） | Nav App 适配 `0x33` v2/v3 |
| 客户端证书（mTLS） | 未实现 | 固件新增特性；服务器侧接口已预留（§4.2） |
| 更多音型、业务可读 Type 名称 | `limits.sounds=4`（G9 外置喇叭四音型，板载蜂鸣器单音），Type 仅编号 | 平台按 `dev.caps.limits.sounds` 放开选择；Type 名由平台映射 |
| 更大记录/更多点 | 40 点、1,500 B | 受模组 AT 与 RAM 限制，需固件评估 |
| NTRIP over TLS / 4G HTTPS | NTRIP over TLS 1.2 已实现（G3，`ca/ntrip`，见 `docs/reports/HIL-g3-ntrip-tls.md`）；4G HTTPS 仅有证书链探测（CA4，`ca/http`），无业务通道 | 4G HTTPS 业务通道仍在固件路线图 |

## 4. TLS 1.2 预留接口

### 4.1 broker 侧（平台）

- 仅开放 **TLS 1.2**（设备不支持更高版本）；监听 8883，禁用明文 1883（仅隔离调试）；Keep Alive 兼容 60 s。
- 证书：服务器证书链须能被设备已导入的 CA 验证（设备不再内置 CA，首次经网页 `/ca` 或蓝牙 `0x34` 导入）；IP 直连同时含 `DNS:<IP>`、`IP:<IP>` SAN 与 `keyUsage=critical,digitalSignature`（含 EKU 时包含 `serverAuth`）；域名部署则含匹配的 `DNS:<主机名>`。
- 测试与生产使用**独立信任锚**，CA 私钥留部署侧；换 CA 时在过渡期让 broker/链路与设备通过 CA3（`cfg.ca.set` 两段提交与 60 s 试连）平滑切换。
- ACL 按登记 SN 隔离（`req` 只读、`resp`/`evt`/`online`/`telemetry` 只写）；平台账号读写 `p2/+/#`；禁止或清理 `req` 保留消息。

### 4.2 测试服务 fence-svc（已落地的预留接口，可作为同事实现参考）

`MQTT_URL` 为 `mqtts://` 时启用，**最低版本固定 TLS 1.2**，配置全部来自环境变量：

| 变量 | 含义 | 默认 |
| --- | --- | --- |
| `MQTT_CA_FILE` | 信任的 CA 文件（自签/私有 CA 必填；公网 CA 可空走系统信任库） | 空 |
| `MQTT_CERT_FILE` / `MQTT_KEY_FILE` | 客户端证书/私钥（双向认证预留，必须成对） | 空 |
| `MQTT_TLS_SERVERNAME` | 证书校验用的服务器名覆盖（SAN 与连接地址不一致时） | 空 |
| `MQTT_TLS_REJECT_UNAUTHORIZED` | 是否校验服务器证书；**生产必须 true** | `true` |

代码位置：`server/fence-test/src/mqttTls.ts`（选项生成，含单元测试）、`src/mqttBridge.ts`（传入 `mqtt.connect`）、`.env.example`。启动时证书文件读取失败或证书/私钥不成对即报错退出，避免静默降级。VPS 当前用 `docker-compose.override.yml` 把 `/etc/mosquitto/certs/ca.crt` 挂入容器并设 `NODE_EXTRA_CA_CERTS`；改用 `MQTT_CA_FILE` 可等价替换。

### 4.3 设备侧状态与后续方向

- 现状：`mqtt.tls`（默认开启）、`mqtt.host/port(8883)/pass`、Keep Alive 显式 60 s、`mqtt.client_id` 与 `mqtt.user` 支持 0–63 B（网页/控制台/NVS，空值回落 SN；蓝牙 `0x33` 沿用 ≤15 B 或精确 16 B SN）；CA 不再编译期内置，经网页 `/ca`、蓝牙 `0x34` 或 MQTT CA3 `cfg.ca.*` 管理，运行时按 SHA-256 哈希上传模块 UFS 复用；当前只验证服务器；蓝牙 `0x33` v2/v3 已上报连接状态与失败原因。
- 后续路线图（按排期，非当前交付）：① 客户端证书（mTLS）；② 4G HTTPS 业务客户端（NTRIP over TLS 已于 G3 实现；HTTPS 目前仅 CA4 证书链探测）。
- 联调排错速查（固件 V3.1.0 起，控制台 `mqtt status`）：
  - `last_step` 为失败所在步骤（`open`/`conn`/`sub`/`pub` 等），`last_error` 带来源前缀；`fails` 为连续失败次数（封顶 6），`backoff_ms` 为距下次重试的剩余时间。
  - `open:5`：TCP/TLS 建链失败，常见于 CA 不匹配、SAN 缺失、证书过期或端口不通（HIL 用错误 CA 实测 `+QMTOPEN: 2,5`）。EC600U 不提供握手失败细节，`tls_error` 固定 `n/a`。
  - `conn:5`：broker 拒绝认证，检查 `mqtt.pass`、配置用户名（空值时使用 SN）和 broker 上的账号状态（HIL 用错误口令实测 `+QMTCONN: 2,0,5`）。
  - 平台日志出现 `self-signed certificate in certificate chain` 表示**平台自己的 CA 未配置**（本轮 VPS 就是这样掉线的，修复为挂载 CA）。

## 5. 验收清单（同事上线前自检）

1. `check_spec.py` 与冻结散列通过（见 [README.md](README.md)）。
2. 目标 broker 仅 TLS 1.2 且证书 SAN 满足 §4.1；用 conformance 的"测设备"对真机跑只读与 `--write`。
3. 平台"测服务器"方向 12/12 通过；批量事务、离线队列、冲突 `9`、SN 复用清库场景各至少演练一次。
4. 弱口令/默认口令不存在；凭证未出现在日志、流水、导出。
5. 地图坐标系转换后，用已知点核对设备 `fence.get` 回读坐标与平台显示一致（误差 <1e-6°）。
6. 外场补测项（NVS 物理断电、室外 `fence.alarm`、LED/声振目视）按 [KNOWN-LIMITATIONS.md](KNOWN-LIMITATIONS.md) 执行并记录。
