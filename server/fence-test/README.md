# 围栏测试服务器（WP-FENCE-SRV · S1）

测试用服务端、设备模拟器和双向一致性工具，支持 **S0 v1.0.1** 基础协议、**CA3** 和 **v1.1** 扩展（`RTK_main/docs/protocol/mqtt_fence_protocol.md`，Schema/向量在
`RTK_main/docs/protocol/mqtt/`）。**仅用于测试环境**，
单账户、无多租户、无生产级加固。

| 目录 | 内容 |
|---|---|
| `protocol/` | 纯 TS 协议库：严格 JSON、附录 A 二进制记录↔JSON 视图、CRC32、分页、Ajv(Draft-07) 直接加载 S0、CA3 和 v1.1 Schema、`DeviceSession`（id/重试/幂等）、对账、冲突、离线队列(TTL)、批量事务状态机 |
| `sim/` | MQTT v1.1 设备模拟器：多 SN、10×40 槽、版本号、8 条幂等缓存、分页、60 s 事务超时、LWT/离线、本地改写与报警注入、故障注入；HTTP 控制口 |
| `conformance/` | 双向一致性工具：`device`（测设备，本工具扮服务器）/ `server`（测服务器，本工具扮设备）；文本 + JSON 报告 |
| `src/` | **fence-svc**：REST + WebSocket 推送、SQLite（Node 内置 `node:sqlite`）、MQTT / ThingsBoard 传输、登录/会话/限速、凭证打码 |
| `web/` | Vite + Leaflet（在线 OSM 瓦片）前端，无框架，全部用 `textContent` 渲染（防 XSS）；NTRIP / HTTP(S) / MQTT 页含按设备连接诊断与事件筛选 |
| `cert-lab/` | 证书实验与按设备诊断后端（Python `asyncio`，独立任务提交）：提供 NTRIP (2101/2102) 上游转接与模拟源、HTTP(S) (28080/28443) TLS 负向证书切换、mosquitto 日志跟踪，并通过 `/api/status` 返回 `diag` 诊断数据与事件日志 |
| `accounts/` | 可选的设备 MQTT 账户服务（Python 标准库），与 broker 同机运行，供网页创建、重置、删除账户 |
| `test/e2e/` | Playwright(系统 Chrome) 端到端脚本 |

## 环境要求

Node ≥ 22.13（开发使用 v26；`node:sqlite` 在 22.13+ 无需 flag）、npm。不需要编译原生依赖。

## 快速开始（本机，无 Docker）

```bash
cd server/fence-test
npm ci
npm run build                      # tsc + vite build
# 1) 需要一个 MQTT broker（mosquitto 或任意 3.1.1 broker）。仅联调可用 aedes：
npm run broker                    # = node test/dev-broker.mjs（aedes，监听 127.0.0.1:1883）
# 2) 服务端（默认 admin/admin，监听 8080，托管 web/dist）
MQTT_URL=mqtt://127.0.0.1:1883 WEB_DIR=web/dist DB_PATH=data/fence.sqlite npm start
# 3) 模拟 3 台设备（带演示围栏），可选 HTTP 控制口 7071
npm run sim -- --broker mqtt://127.0.0.1:1883 --count 3 --seed --control-port 7071
# 浏览器打开 http://127.0.0.1:8080 ，admin / admin 登录
```

开发前端热更新：`npm run dev:web`（Vite 代理 `/api`、`/ws` 到 8080）。

## 配置（.env / 环境变量）

见 `.env.example`。要点：

| 变量 | 默认 | 说明 |
|---|---|---|
| `ADMIN_USER` / `ADMIN_PASSWORD` | admin / admin | 单账户；默认口令启动时告警，公网部署必须修改 |
| `TRANSPORT` | `mqtt` | `mqtt` 连接 broker，`tb` 使用 ThingsBoard CE REST 和 WebSocket |
| `TB_URL` | 空 | `tb` 必填，ThingsBoard HTTP(S) 基础地址，例如 `https://tb.example.com` |
| `TB_USERNAME` / `TB_PASSWORD` | 空 | `tb` 必填，使用有权读设备及发送 RPC 的 ThingsBoard 租户账号；通过环境变量或本地 `.env` 注入 |
| `TB_DEVICES` | 空 | `tb` 可选，`SN=设备 UUID` 的逗号列表；留空时每次连接读取租户设备列表，以设备名作为 SN |
| `MQTT_URL` `MQTT_USERNAME` `MQTT_PASSWORD` | `mqtt://127.0.0.1:1883` | 订阅 `p2/+/resp` `p2/+/evt` `p2/+/online`、`p2/+/telemetry` 与旧版 `v1/devices/me/telemetry` |
| `MQTT_CA_FILE` `MQTT_CERT_FILE` `MQTT_KEY_FILE` `MQTT_TLS_SERVERNAME` `MQTT_TLS_REJECT_UNAUTHORIZED` | 空 / `true` | TLS 1.2 预留（`mqtts://` 或 `wss://` 时生效，最低版本固定 `TLSv1.2`；客户端证书/私钥须成对配置） |
| `COOKIE_SECURE` | false | HTTPS 部署置 true（compose 已设） |
| `TRUST_PROXY` | false | 位于 Caddy 之后置 true，使登录限速/同源校验使用转发头 |
| `LOGIN_MAX_FAILS` / `LOGIN_WINDOW_MS` | 5 / 10 min | 每 IP 失败次数超限 → 429 + `Retry-After` |
| `OFFLINE_TTL_MS` | 300000 | 离线队列项 TTL（S0 默认 5 min） |
| `RECONCILE_INTERVAL_MS` | 300000 | 周期性对账；0 关闭 |
| `MQTT_LOG_KEEP` / `EVENT_KEEP` | 50000 / 20000 | 流水/事件保留条数 |
| `ACCOUNT_SVC_URL` / `ACCOUNT_SVC_TOKEN` | 空 | 设备 MQTT 账户服务地址与令牌；留空时网页不显示账户功能 |
| `CERT_LAB_URL` / `CERT_LAB_USER` / `CERT_LAB_PASS` | 空 / admin / 空 | 证书实验后端（`cert-lab/`）管理口地址与 Basic Auth 凭证；配置后在网页开放 NTRIP、HTTP(S) 证书实验与 NTRIP / HTTP(S) / MQTT 按设备连接诊断 |
| `DEVICE_MQTT_HOST` / `DEVICE_MQTT_PORT` | 空 / 8883 | 网页提示给设备填写的 broker 地址 |
| `FENCE_SPEC_DIR` | 自动查找 | 协议目录（含 `schema/`、`vectors/`、`ca3/` 和 `v1_1/`） |

ThingsBoard 模式（`TRANSPORT=tb`，仅历史/实验性后端联调；注：现行 v1.1+ P2 固件已全面切换为标准 MQTT 并移除了 `mqtt.tb` / `v1/devices/*`，见 `RTK_main/docs/protocol/mqtt/v1_1/README.md`）将 `active` 保存在 `SERVER_SCOPE`（ThingsBoard 默认设置）。服务通过 REST 登录取得 JWT，收到 HTTP 401 后重新登录。双向 RPC 的 HTTP 408/504 进入 S0 超时重试，`active=false` 触发现有离线处理。WebSocket 重连会重新订阅最新 `evt`、围栏遥测和 `active`。未配置 `TB_DEVICES` 时会订阅租户内名称符合 S0 SN 格式的设备，指定映射可限定联调范围。跨网络联调请使用 HTTPS，以便保护 JWT 和登录凭证。

接口参考：[ThingsBoard CE REST API](https://thingsboard.io/docs/reference/rest-api/)、[WebSocket API](https://thingsboard.io/docs/reference/websocket-api/)、[Connectivity Status](https://thingsboard.io/docs/user-guide/connectivity-status/)。

## Docker（Caddy 自签 HTTPS + fence-svc）

```bash
cd server/fence-test
cp .env.example .env              # 改 ADMIN_PASSWORD、MQTT_URL 等
docker compose up -d --build      # 构建上下文是仓库根目录（需拷入 MQTT Schema 和向量）
# 可选：本地联调 broker
docker compose --profile broker up -d mosquitto
```

访问 `https://<SITE_ADDRESS>:8443`。Caddy 使用 `tls internal`（自签），浏览器会提示证书不受信任；
可导出 Caddy 根证书（`docker compose exec caddy cat /data/caddy/pki/authorities/local/root.crt`）并信任，或手动放行。
SQLite 数据在卷 `fence-data`（`/data/fence.sqlite`）。

## 设备 MQTT 账户（测试与中试用）

网页“设备总览”可单台或批量（一次 ≤200）创建设备的 MQTT 账户，也可重置密码、删除账户、下载 CA。
正式平台 ThingsBoard 的设备账户在 ThingsBoard 中创建，与此无关。

fence-svc 对公网开放，所以不直接接触 Docker 和密码文件，而是调用与 broker 同机的 `accounts/account_service.py`。
该服务只有列表、创建、重置、删除和读取 CA 五个接口，写入密码文件后让 mosquitto 重载，重载失败会还原文件。

- 用户名即 SN：只含字母、数字、`-`、`_`，以字母或数字开头，≤63 位。
- 密码随机 15 位（手机 App 的输入上限），只在应答中出现一次，不落库、不写日志。
- ACL 文件里有 `user X` 段的账户（`backend`、`fence-svc`）是保留名，不能经网页操作。
- 重置或删除后，用旧密码建立的连接会立即断开（mosquitto 2.1.4 实测）。
- 批量创建为整批成功或整批不写入。平台登记随后逐台进行，失败时账户仍保留。

部署（以 `docs/handoff/mqtt-self-hosting/examples` 的 broker 为例）：

```bash
mkdir -p ~/fence-accounts && cp accounts/account_service.py ~/fence-accounts/
# ~/fence-accounts/accounts.env，权限 0600，变量说明见 account_service.py 文件头。
# ACCOUNTS_HOST 填 fence-svc 所在 Docker 网桥的地址，不要监听公网。
sudo cp accounts/fence-accounts.service /etc/systemd/system/
sudo systemctl enable --now fence-accounts
```

然后在 `.env` 设置 `ACCOUNT_SVC_URL`、`ACCOUNT_SVC_TOKEN`、`DEVICE_MQTT_HOST`，重启 fence-svc。
fence-svc 自己的 MQTT 账户需在 broker 的 ACL 中有 `user` 段，允许读 `p2/+/resp|evt|telemetry`、读写 `p2/+/online`、写 `p2/+/req`。

## 按设备连接诊断（NTRIP / HTTP(S) / MQTT）

配合 `cert-lab/` 后端（由后端任务维护，配置 `CERT_LAB_URL` 启用）时，控制台的 **NTRIP 转接**、**HTTP(S) 与证书** 和 **MQTT 接入** 三个页面会展示按设备聚合的连接诊断视图：

- **异常优先排序**：无应答（TCP 未确认超时）、存在未恢复错误或故障提示的设备排在最前，其次为告警提示，再到正常在线与离线设备；已恢复的历史错误会标明“曾出错 · 已恢复”。
- **身份与识别依据**：区分设备自报 SN（`id`）、按同公网 IP 近期 MQTT 会话推测（`ip`，明确标注推测，不显示为已确认）、同 IP 多台无法确定（`ip_multi`）与未识别（`none`）。NTRIP 的 `Office` 挂载点不校验设备用户名密码，建议将设备端用户名设为 SN 以便准确识别；`RTK_AUTH` 会校验设备端认证；连接上游 Caster 的账号由 VPS 自动随机生成。
- **会话与噪声隔离**：可按设备展开查看最近会话、时长、流量、NTRIP GGA 次数与定位质量、断开原因及排查提示；公网扫描器噪声单独汇总成一行，不混入设备列表。NTRIP/HTTP 事件表默认隐藏噪声（可切换显示），增加设备列并支持按设备筛选，自动刷新保留展开与筛选状态。
- **旧后端兼容与异常说明**：旧版 `cert-lab` 未返回 `diag` 字段时，三页仍可正常操作基础功能并提示后端未升级；MQTT 页在 `/api/lab/status` 不可用或 `diag.mqtt_log.ok=false` 时会直接说明原因。

## API 概览（除 `/healthz`、`/api/login` 外全部需要登录，否则 401）

| | |
|---|---|
| `POST /api/login` `POST /api/logout` `GET /api/me` | HttpOnly + SameSite=Strict Cookie 会话 |
| `GET /api/devices`、`GET /api/devices/:sn`、`.../fences` | 设备列表/详情，含结构化 `telemetry`、`health`、`capabilities` 和同步状态 |
| `PUT/PATCH/DELETE /api/devices/:sn/fences/:slot` | 写围栏；`if_ver` 默认取服务器基线。200 成功 / 202 离线入队 / 409 冲突(code=9) / 422 设备拒绝 / 504 无应答 |
| `POST /api/devices/:sn/batch` | 批量事务（begin→put(txn)*→commit） |
| `GET /api/devices/:sn/profiles`、`PUT .../profiles/:type` | 读取缓存档案或按修订号修改单项 |
| `POST /api/devices/:sn/profiles/refresh` | 用 `alarm.profile.list` 一次读取全表，旧设备逐项读取 |
| `POST /api/devices/:sn/remote-alarm` | `{"active": 0}` 停止或 `{"active": 1}` 启动。设备需在线且宣告 `alarm.remote` |
| `GET /api/conflicts`、`POST /api/conflicts/:id/resolve` | 冲突对比；`action=use-device|overwrite` |
| `GET/DELETE /api/queue` | 离线队列 |
| `GET /api/events`、`GET /api/mqtt-log`、`/api/mqtt-log/export?format=json|ndjson|csv` | 事件（含 CA3 `dev.ca`）、可筛选 MQTT 流水及导出（已打码） |
| `GET/POST /api/accounts`、`POST /api/accounts/:sn/reset`、`DELETE /api/accounts/:sn`、`GET /api/accounts/ca` | 设备 MQTT 账户；`POST` 体为 `{"sns": [...]}`，密码仅在创建/重置应答中返回 |
| `POST /api/ca/inspect` | 本地 X.509 CA PEM 链预检（不触达设备） |
| `GET /api/devices/:sn/ca[?target=...]`、`POST/DELETE .../ca/:target` | CA3 远程查询、768 B 分片下发（支持 `skip_precheck` / `sha256_override` 负向联调）与删除 |
| `POST /api/devices/:sn/op` | 管理员手动 op 诊断（含 `cfg.ca.*`） |
| `WS /ws` | 推送 device/log/event/queue/batch/ca/broker（需 Cookie + 同源） |

写操作的冲突语义：设备返回 `code=9` 时**不会覆盖设备**，保存冲突记录并返回 409，Web 弹出字段级对比，
由用户选择“采用设备版本”或“以设备最新版本为前提覆盖”。

## 测试

```bash
npm run typecheck
npm test                 # vitest：协议向量、模拟器、MQTT 集成、ThingsBoard HTTP/WS mock、安全、一致性
npm run build && npm run test:e2e     # Playwright + 系统 Chrome（CHROME_BIN 可覆盖路径）
```

### 一致性工具（对真实 broker/设备/服务器）

```bash
# 测设备：本工具扮服务器。默认只读；--write 才会写空闲槽（含 CA3 http 槽与远程报警，用例结束时恢复）；--slow 含 60 s 事务超时
node dist/conformance/cli.js device --broker mqtts://host:8883 --ca ca.pem --sn <SN> [--write] [--slow] --json r.json --text r.txt
# 测服务器：本工具扮设备（随机 SN，结束后重置），需与被测服务器共用 broker
node dist/conformance/cli.js server --server-url https://host:8443 --user admin --password '***' \
     --broker mqtt://host:1883 [--insecure] [--slow] --json r.json
# CA3 直连联调（查询 / 768 B 分片轮换并等待 dev.ca 事件 + 自动对账 / 删除）
node dist/conformance/cli.js ca3 get   --broker mqtts://host:8883 --ca ca.pem --sn <SN> [--target all|mqtt|ntrip|http]
node dist/conformance/cli.js ca3 set   --broker mqtts://host:8883 --ca ca.pem --sn <SN> --target mqtt --pem new-ca.pem [--wait-event 75] [--skip-precheck]
node dist/conformance/cli.js ca3 reset --broker mqtts://host:8883 --ca ca.pem --sn <SN> --target http
```

退出码：全部通过/跳过 = 0，有失败 = 1。报告中的口令/Cookie 一律打码。

### 模拟器控制口

`--control-port 7071`（默认仅监听 127.0.0.1，可用 `SIM_CONTROL_TOKEN` 要求 Bearer；默认模拟 17 项操作并每 5 秒发布标准遥测。`--legacy` 模拟 12 项操作，搭配 `--ca3` 模拟 15 项。`--ca3-mqtt-pem file` 可预置 MQTT CA）：
`GET /sims`、`POST /sims/:sn/{offline,online,reboot,local-put,local-delete,alarm,position,profile,faults,ca}`。
例：`curl -XPOST localhost:7071/sims/SIM0001/ca -d '{"trialOutcome":"tls"}'`（让下次 MQTT 试连触发 `tls` 回滚并上报 `dev.ca`）。

## 安全说明

- 仅单账户；默认口令必须修改。登录失败按 IP 限速；会话令牌随机 32 字节，仅存内存（重启后需重新登录）。
- 全部 `/api/*`（含不存在路径）未登录 → 401；非 GET 请求校验同源 `Origin`；请求体 ≤256 KB 且必须 `application/json`。
- 前端只用 `textContent`/属性赋值渲染设备数据；响应带 CSP（`script-src 'self'`）、`nosniff`、`X-Frame-Options: DENY`。
- 日志、MQTT 流水、导出、`/api/config` 回显均经 `src/redact.ts` 打码；CSV 导出对 `=+-@` 开头单元格加前缀防公式注入。
- 地图瓦片来自在线 OSM（`tile.openstreetmap.org`），需要外网。

## 已知问题与待改进

### 1. Broker 保留 `online:true` 未被 LWT 覆盖时，周期对账失联不会将设备降级为离线

- **现象**：设备已实际离线或切到其他 broker，但页面仍显示“在线 + 同步失败”，周期对账（默认 `RECONCILE_INTERVAL_MS=300000` 每 5 分钟触发一次）反复记录 `dev.caps 失败：unknown: 重发 3 次后仍无应答`。
- **根因**：
  1. `src/manager.ts` 的 `d.online` 目前完全被动依赖 broker 下发的 `p2/<SN>/online` retained/LWT 载荷；当周期/手动 `reconcile` 因 `dev.caps` 重发 3 次无应答失败时，仅将 `sync_state` 置为 `"error"`，不会触发“探测失联降级”（对照协议 `RTK_main/docs/protocol/mqtt_fence_protocol.md` §2.1“保留在线态是探测提示，业务可用性以同会话 `dev.caps` 可达为准”）。
  2. 当 broker 侧因 ACL 变更/热重载（例如先撤销客户端权限再断开设备）拒绝该连接的离线发布与 LWT 遗嘱时，broker 会保留旧的 `{"online":true}`，从而使该状态持续存在。
- **临时处置**：使用具写权限的管理员账号向 broker 发布一条 retained 离线消息 `p2/<SN>/online` = `{"online":false}`（QoS 1、retain），服务会立即切为 `offline`。
- **后续改进方向**：在 `manager.ts` 对账超时失联路径增加“探测失联降级”——当 `dev.caps` 3 次重试无应答且超过阈值无上行（`last_seen` 过期）时自动置 `online = false` 并设 `resumeOnUplink = true`，设备一旦恢复任意上行或 `online:true` 即自动恢复在线并重新对账。
