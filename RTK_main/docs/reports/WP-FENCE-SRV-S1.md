# WP-FENCE-SRV S1 交付报告

2026-12-03，分支 `feat/s1-fence-server`。实现目录：`server/fence-test/`。依据冻结的 S0 v1.0
（[WP-FENCE-SRV-S0](WP-FENCE-SRV-S0.md)）。本次**未修改** `RTK_main/` 下任何固件或冻结文件（仅新增本报告），
未 SSH 部署，未 `git commit/push`。

## 1. 交付内容

| 模块 | 路径 | 说明 |
| --- | --- | --- |
| 协议库 | `server/fence-test/protocol/` | `json.ts` 严格 JSON（拒重复键/BOM/孤立代理项，记录字面浮点路径）；`record.ts` 附录 A 二进制↔JSON 视图（含校验顺序与错误码）；`crc32.ts`；`paging.ts`；`schemas.ts` Ajv Draft-07 **直接加载** S0 `schema/*.json`；`envelope.ts`；`session.ts`（id 单调持久、10 s 重试×3、unknown 结局）；`client.ts`（12 个 op）；`sync.ts` 对账；`offlineQueue.ts`（TTL，过期/冲突/丢弃）；`txn.ts` 批量事务状态机 |
| 设备模拟器 | `server/fence-test/sim/` | `device.ts` 纯状态机：多 SN、10×40 槽、ver/set_ver/profile_rev、8 条幂等缓存、分页、60 s 事务空闲超时、本地改写与报警注入、故障注入；`mqttSim.ts`（LWT、离线/上线）；`fleet.ts`；`control.ts` HTTP 控制口；`cli.ts` |
| 一致性工具 | `server/fence-test/conformance/` | `device` 模式 31 例、`server` 模式 12 例；文本 + JSON 报告；退出码反映结果 |
| 服务端 fence-svc | `server/fence-test/src/` | REST + WebSocket 推送、SQLite（`node:sqlite`）、MQTT 客户端、单账户（`.env` 可配）、HttpOnly+SameSite=Strict Cookie、登录限速、全 API 未登录 401、凭证打码 |
| 前端 | `server/fence-test/web/` | Vite + Leaflet（在线 OSM）：登录、设备列表与同步态、设备详情(GGA)、10 槽地图绘制/编辑、code=9 冲突对比、报警档案、事件、可筛选/导出 MQTT 流水、管理员手动 op；仅 `textContent` 渲染 |
| 部署 | `Dockerfile`、`docker-compose.yml`、`Caddyfile`、`.env.example`、`.dockerignore`、`README.md` | Caddy `tls internal` 自签 HTTPS → fence-svc；构建上下文为仓库根（拷入冻结规范到 `/app/spec`）；可选 mosquitto（profile `broker`） |
| 测试 | `*/test/`、`test/e2e/run.mjs` | vitest 7 文件 198 例；Playwright E2E 13 步；证据文件见 `server/fence-test/test-results/`（已被 `.gitignore` 排除，需要时本地重跑生成） |

## 2. 关键设计与语义决策

- **规范零复制**：Schema 与向量由 Ajv/测试直接从 `RTK_main/docs/protocol/mqtt/` 读取（`FENCE_SPEC_DIR` → 包内 `spec/` → 仓库相对路径），镜像内只读拷贝。
- **冲突不覆盖**：设备返回 `code=9` 时服务器不重发、不覆盖；保存冲突记录（我的/设备版本），REST 返回 409，Web 弹出字段级对比，用户选择“采用设备版本”或“以设备最新版本为前提覆盖”（后者以新 `if_ver` 再写一次）。
- **写入前置条件**：所有 put/patch/del/begin/profile.set 均带服务器基线版本（`if_ver`/`if_set_ver`/`if_profile_rev`）；无基线时拒绝并要求先对账。
- **离线队列**：设备离线（LWT 或 retained online=false）时槽/档案写入返回 202，带 `expires_at`/`ttl_ms`（默认 300000 ms）；上线对账后按“过期→丢弃、前置条件陈旧→记冲突、其余下发”处理；队列持久化到 SQLite。
- **批量事务**：begin(count=最终套数)→暂存 put(txn)→commit；设备侧断线清事务；commit 返回 35/8/9 的处理与基线刷新按 S0 §4.8。
- **对账触发**：在线(retained online)、`fence.changed`、`dev.boot`、遥测中 `fence_set_ver`/`profile_rev` 变化、周期定时器（`RECONCILE_INTERVAL_MS`）；`set_ver` 倒退视为 SN 复用，清基线/队列/冲突。
- **模拟器与规范的对应**：模拟器本身通过 S0 向量（含带 `context` 的用例）；其幂等缓存跨 MQTT 断线保留、重启清空；直写期间存在 MQTT 事务时返回 5。

## 3. 验证结果（均为本机实际运行）

环境：Node v26.13.0、npm 11.20、aedes 0.51.3（本地 broker）、Chrome（`/usr/sbin/google-chrome-stable`）+ playwright-core 1.65.2。

| 项目 | 结果 |
| --- | --- |
| `npm run typecheck`（服务端 + web 两个 tsconfig） | PASS，0 错误 |
| `npm run build`（`tsc -p tsconfig.build.json` + `vite build`） | PASS；web 产物 JS 177.6 kB（gzip 54.7 kB） |
| `npx vitest run --coverage` | **PASS：7 个文件、198 例**。含协议向量（`operations.json` 全部 cases 与 paged、`messages.json` 全部 cases、`records.json` valid/invalid 全部条目）、模拟器对向量的逐例重放（含 context）、回环协议（重试/幂等/对账/事务/离线队列，ManualClock）、集成、安全、一致性 |
| 协议库语句覆盖率（v8） | 总 92.67% 语句 / 83.59% 分支；`crc32.ts`、`paging.ts` 100%；`record.ts` 98.3%；`envelope.ts` 98.1%（`index.ts` 仅 re-export，计 0%）。“100% S0 向量”指向量用例全部执行并通过，不等于代码行 100% 覆盖 |
| 集成（本地 aedes + fence-svc + SimFleet，进程内，`src/test/integration.test.ts` 14 例） | PASS：上线同步、REST 写入、code=9 冲突、事件触发对账、离线 202 队列与上线下发、批量事务、报警/GGA、WS 推送、SN 复用重置等 |
| 一致性 · 测服务器（独立进程：aedes broker + `dist/src/main.js`，CLI `server --slow`） | **12/12 PASS**（`test-results/conformance-server.{json,txt}`） |
| 一致性 · 测设备（独立进程模拟器，已播种 `--seed`，CLI `device --write --slow`） | **31/31 PASS**（含 60 s 事务超时；`test-results/conformance-device.{json,txt}`）。另有变异测试：篡改 `fence.put` 应答 ver、篡改 `fence.get` crc 的缺陷设备均被判“不一致” |
| 安全（`src/test/security.test.ts` 16 例 + E2E） | PASS：未登录各类 `/api/*`（含不存在路径、导出）401；伪造 Cookie 401；WS 未登录被拒；Cookie `HttpOnly; SameSite=Strict; Path=/`（E2E 在真实 Chrome 中核对且脚本不可读）；登录限速 429 + `Retry-After`（口令正确也拒）；跨源 POST 403；CSP/nosniff/X-Frame-Options；`/api/config`、日志、MQTT 流水、导出无明文口令；CSV 防公式注入；请求体大小/类型限制；SN 非法/路径穿越；登出后会话失效。XSS：围栏名 `<svg/onload=x>` 在真实页面中仅作文本显示，无 `svg[onload]` 元素、无对话框、无页面脚本错误 |
| 前端 E2E（Playwright + 系统 Chrome，`npm run test:e2e`） | **13/13 PASS**：未登录跳转、错误口令、admin/admin 登录与设备同步态、Cookie 属性、GGA 定位 + 地图、地图点选 3 点新建围栏并落到设备、code=9 冲突对比并“采用设备版本”、XSS、报警档案编辑、MQTT 流水筛选 + CSV 导出、事件页、管理员手动 op、登出后 401；截图 `test-results/01..06*.png` |
| `sha256sum -c docs/frozen.sha256`（在 `RTK_main/` 下） | PASS：无任何非 OK 项（冻结文件未改动） |

## 4. 开发中发现并已修复的问题

1. **一致性工具 id 复用设备幂等缓存**：`device` 模式每次从固定 id 起步，命中被测设备持久化的幂等缓存而出现“应答与请求不匹配”。改为每次运行从随机 u32 起步（真实服务器 id 按 SN 持久单调）。
2. **事务用例失败级联 BUSY**：用例异常遗留未结事务会令后续全部 code 5。工具现在记录自己开启的事务，下一次 `fence.list` 前先 abort。
3. **报告 JSON 被打码破坏**：`summary.pass` 键被 `redactText` 的 `pass…:` 规则当作口令改写为 `***`，JSON 失效。报告/E2E 摘要键改为 `passed`（保持打码规则不放宽）。
4. **前端无限重渲染**：未登录时 `/api/me` 的 401 反复触发 `onUnauthorized`，登录页被不断重建。`web/src/api.ts` 对 `/api/me` 不触发该回调。
5. 其余：`conformance` 的 W-TXN-COMMIT 需暂存全部占用槽 + 2 个草稿槽（增量=count）；E2E 档案按数组下标访问；`fence.alarm` 判别字段为 `evt`。

## 5. VPS 部署与真实 Mosquitto / Caddy 冒烟（2026-12-03）

部署目标：VPS `34.150.68.236`（Ubuntu 24.04，Docker 29.1.3 + Docker Compose v2.40.3，路径 `~/rtk-fence-srv/server/fence-test`）。
连接真实 mosquitto 2.0.18 TLS 1.2（`mqtts://34.150.68.236:8883`，专用账号 `fence-svc` + S0 §2.2 ACL，通过 `docker-compose.override.yml` 挂载 `/etc/mosquitto/certs/ca.crt` 至 `NODE_EXTRA_CA_CERTS` 验证信任链）。

部署中发现并已修复提交至 `main` 的 3 项实战问题：
1. `docker-compose.yml` 补充 `extra_hosts: ["host.docker.internal:host-gateway"]`（Linux Docker 宿主机解析）。
2. `Caddyfile` 补充 `default_sni {$SITE_ADDRESS:localhost}`（解决纯 IP 访问无 TLS SNI 经 Docker NAT 时 `tlsv1 alert internal error`），并将 `X-Forwarded-Host` 由 `{host}` 改为 `{http.request.hostport}`（兼容非 443 端口同源校验）。
3. `protocol/client.ts` `getCaps()` 兼容 S0 §2.3 旧版 N3a `dev.caps` 回复（实机 `1826M0056` 在线对账触发），并补回归单测（`sim/test/loopback.test.ts`，总单测增至 199 例）。

| 实测项 | 结果 |
| --- | --- |
| `docker compose up -d --build`（`node:24-alpine` + `caddy:2-alpine`） | **PASS**（生产镜像 0 vulnerabilities，`fence-svc` healthy，总内存 47.97 MiB：Caddy 11.64 MiB + fence-svc 36.33 MiB） |
| 公网 HTTPS 访问 `https://34.150.68.236`（`/healthz`、`/`、未登录 `/api/devices` 401） | **PASS**（`/healthz` 返回 `{"ok":true,"mqtt":true}`，`/` 200，未登录 401，安全头 CSP/HSTS/HttpOnly/SameSite=Strict/Secure 全部生效） |
| 真实 mosquitto TLS 1.2 + 真机 `1826M0056`（N3a/F2 固件）上线对账 | **PASS**（识别为 `fw:"legacy-n3a"`、`slots_total:0`、`sync_state:"synced"`，零报错） |
| 真实 mosquitto TLS 1.2 + S0 模拟器 `SIMVPS01` + Caddy `wss://34.150.68.236/ws` | **PASS**（同步 10 槽 / 2 个预置围栏；经公网 HTTPS 完成 `PUT`/`PATCH`/`DELETE` 往返闭环，WSS 实时收到 89 条推送；测后已清理临时 `SIMVPS01` 账号与进程） |

### 剩余未验证项
- **真机 S0/F4 HIL**：当前实机 `1826M0056` 为 N3a/F2 固件（仅基础查询）；待 F4 设备端 MQTT 围栏落地后用 `conformance device` 与 VPS 联合验收（S2）。
- **公网口令提醒**：当前按用户 2026-12-02 决定使用 `admin`/`admin`，可通过编辑 VPS `~/rtk-fence-srv/server/fence-test/.env` 的 `ADMIN_PASSWORD` 后 `docker compose up -d` 随时修改。
- **规模**：单进程、单账户、会话存内存；`MAX_DEVICES` 默认 1000，未做压测。

## 6. 复现命令

```bash
cd server/fence-test
npm ci && npm run typecheck && npm run build
npx vitest run --coverage           # 198 例
npm run test:e2e                    # 需 Chrome；CHROME_BIN 可指定
# 一致性（独立进程）：
npm run broker &                    # aedes @127.0.0.1:1883
MQTT_URL=mqtt://127.0.0.1:1883 PORT=8080 WEB_DIR=web/dist npm start &
node dist/sim/cli.js --broker mqtt://127.0.0.1:1883 --sn SIMDEV02 --seed --telemetry-ms 0 &
node dist/conformance/cli.js device --broker mqtt://127.0.0.1:1883 --sn SIMDEV02 --write --slow
node dist/conformance/cli.js server --server-url http://127.0.0.1:8080 --user admin --password admin --broker mqtt://127.0.0.1:1883 --slow
```
