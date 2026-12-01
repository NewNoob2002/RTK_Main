# WV2-P4b 实现报告 — GNSS / Data Output / Network / NTRIP / Bluetooth / Diagnostics

## 1. 文件清单

| 文件路径 | 类型 | 职责 |
| --- | --- | --- |
| `main/web/app/src/core/request-queue.ts` | 最小增量（评审修复授权） | 为 `RequestQueue.batch` 增加可选 `BatchHooks`（供服务层复用核心 generation 保护）；新增单一协调接口 `refreshCatalog(fromConfig?)` 与 `catalogLoading`，合并核心与页面目录刷新并消除重复回查 |
| `main/web/app/src/core/store.ts` | 最小增量（评审修复授权） | 新增只读计数 `gnssCapsRevision`（仅在 `beginSession` 与普通 `caps` 到达时递增），使 Output 页在同内容普通 `caps` 到达时回查目录而不受蜂窝 `caps` 干扰 |
| `main/web/app/src/pages/routes-b.ts` | 修改 | 分派 `gnss`/`output`/`network`/`ntrip`/`bluetooth`/`diagnostics` 六个路由，其余路由返回 `null` |
| `main/web/app/src/i18n/en-b.ts` | 修改 | P4b 英文文案（带 `cfg`/`gnss`/`out`/`net`/`ntrip`/`bt`/`diag` 前缀） |
| `main/web/app/src/i18n/zh-b.ts` | 修改 | P4b 中文文案（`satisfies Record<keyof typeof enB, string>` 全覆盖） |
| `main/web/app/src/styles/pages-b.css` | 修改 | P4b 页面局部布局样式（仅引用 tokens，符合 Safari 12 门禁） |
| `main/web/app/src/services/config-service.ts` | 新增 | 复用 `RequestQueue.batch` 的 `runSerialBatch`、跨页共享表单保存锁（`beginFormSave`/`isFormSaving`/`subscribeFormSave`）、条件草稿清理 `discardMatchingDraft`、跨页共享 NTRIP 源表控制器 `getTableController`、预设/恢复默认计划与 `planSignature`、值解码、MAC/CSQ 格式化与诊断类型收窄 |
| `main/web/app/src/pages/p4b-shared.ts` | 新增 | P4b 共用界面设施：`createPageHost`（含 `alive()` 卸载守卫）、`swapPanel`（卸载后不建子 scope）、`createBatchStatus`（`saveFailed` 同样列出失败项与未执行项）、`createCapStepper`、`createDraftBanners`、`reportBatch`、五态串行草稿表单 `buildDraftForm`（撤销单键能力时清空并销毁 input） |
| `main/web/app/src/pages/gnss.ts` | 新增 | GNSS 页面（FM-07–09 只读、FM-14–19） |
| `main/web/app/src/pages/output.ts` | 新增 | Data Output 页面（FM-20–22 GGA Gate、FM-23–46 动态目录及 V2 预设/恢复默认/闪存保存） |
| `main/web/app/src/pages/network.ts` | 新增 | Network 页面（FM-47–51、FM-53–57） |
| `main/web/app/src/pages/ntrip.ts` | 新增 | NTRIP 页面（FM-52、FM-58–67） |
| `main/web/app/src/pages/bluetooth.ts` | 新增 | Bluetooth 页面（FM-72–75） |
| `main/web/app/src/pages/diagnostics.ts` | 新增 | Diagnostics 页面（FM-68–71） |
| `tools/web_mock/web_mock.py` | 授权扩展 | 新增 `cmd diag` / `cmd diag.tasks`（含 `diag-trunc` 截断场景）、`catalog-ignored`（`ignored:2`、历史非法周期 `RMC:300`、GGA 禁 Off）、`cell-pending`（`enable_pending` 真实启停转换）与跨客户端 `config` 广播，并补充 `--selftest` |
| `main/web/app/tests/unit/p4b-pages.test.ts` | 新增 | P4b 服务与页面单元测试（7 组用例覆盖 50 次切页订阅与定时器无泄漏、跨客户端 `config`/同内容 `caps` 刷新目录、旧 ACK 不删新草稿、卸载无副作用、切页保留源表 Loading、首条失败 `saveFailed` 列表、`caps` 撤销清密码、`unsupported` 禁用门控/配对开关） |
| `main/web/app/tests/e2e/p4b-pages.spec.ts` | 新增 | P4b Playwright E2E 验收套件（E-02、E-04–E-18、E-28、E-29、跨客户端目录刷新、NTRIP 切页保持 Loading 与 24 张审阅截图采集） |
| `builds/web-artifacts/p4b-screens/*.png` | 新增 | 6 页 × 2 视口（390×844、1440×900）× 2 主题（Light、Dark）共 24 张截图 |

## 2. FM 实现位置与 E 用例映射

| FM 编号 | 归属页面 | 实现位置 | 对应测试与 E 用例 |
| --- | --- | --- | --- |
| FM-07（GNSS 模块状态/型号/固件） | GNSS | `src/pages/gnss.ts`（`syncStatus`、`failAlert`、`info`） | `p4b-pages.spec.ts`（E-04/E-05/E-06、E-28） |
| FM-08（GNSS 观测速率） | GNSS | `src/pages/gnss.ts`（`syncStatus` 展示 `status.gnss.hz`，缺失显 `--`） | `p4b-pages.spec.ts`（E-04/E-05/E-06） |
| FM-09（GNSS 故障态不伪造定位） | GNSS | `src/pages/gnss.ts`（`failAlert` 在 `state==="failed"` 时显示危险提示） | `p4b-pages.spec.ts` + `overview.spec.ts` |
| FM-14（定位速率设置与错误处理） | GNSS | `src/pages/gnss.ts`（`rateCtl`、`segmentedControl`）、`p4b-shared.ts`（`setKey`、`unknown`） | `p4b-pages.spec.ts`（E-04：`normal` / `ack-error` / `ack-timeout`） |
| FM-15–FM-18（GPS/BeiDou/GLONASS/Galileo 星座开关） | GNSS | `src/pages/gnss.ts`（`CONSTS`、`constCtls`，按 `caps` 显示/隐藏） | `p4b-pages.spec.ts`（E-05：`normal` + `limited`） |
| FM-19（截止仰角 Stepper） | GNSS | `src/pages/gnss.ts`（`cutoff`）、`p4b-shared.ts`（`createCapStepper`，700 ms 合并与越界本地拦截） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-06：`normal` + `limited`） |
| FM-20–FM-22（GGA Gate 开关、最小卫星阈值与 `GGA held` 状态） | Data Output | `src/pages/output.ts`（`gateOn`、`gateMin`、`gateBadge`、`heldAlert`、`syncGate`、`unsup` 禁用保护） | `p4b-pages.spec.ts`（E-10） |
| FM-23–FM-46（动态消息输出目录与各 NMEA/RTCM/UNLOG 报文配置，含 `ignored > 0`、历史非法值 disabled、Off 按位允许、Base 模式提示） | Data Output | `src/pages/output.ts`（`renderCatalog`、`refreshCatalog`）、`src/core/request-queue.ts`（单一 `refreshCatalog` 协调点） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-07：`catalog-ignored` + 跨客户端刷新） |
| V2 补充（4 套预设 / 恢复默认 / `cmd save` 写闪存） | Data Output | `src/services/config-service.ts`（`OUTPUT_PRESETS`、`planPreset`、`planRestoreDefaults`、`planSignature`）、`src/pages/output.ts`（`openBatch` 弹框目录校验、`execBatch`、`saveFlash`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-08 `limited`+部分失败、E-09、E-11 `normal`/`save-fail`/`save-timeout`） |
| FM-47（Wi-Fi SoftAP 只读信息：SSID=`hello.bt_name`、地址=`location.host`，无 STA/AP+STA 假入口） | Network | `src/pages/network.ts`（`wifi` 只读列表、`netAp`） | `p4b-pages.spec.ts`（E-12） |
| FM-48–FM-51（4G 阶段、`enable_pending`、SIM、CSQ `99`→`--`、IP） | Network | `src/pages/network.ts`（`phaseBadge`、`pendBadge`、`cellInfo`）、`config-service.ts`（`formatCsq`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-12：`cell-pending` 真实状态转换） |
| FM-53–FM-57（4G 开关、APN、用户名、只写密码、认证方式，`net.enable=1` 最后发送，按 `caps` 隐藏并在撤销时清密码） | Network | `src/pages/network.ts`（`cellForm`）、`p4b-shared.ts`（`buildDraftForm`）、`config-service.ts`（`orderEnableLast`、`discardMatchingDraft`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-12 五态+首条失败列表+顺序验证、E-15） |
| FM-52（NTRIP 连接状态读数） | NTRIP | `src/pages/ntrip.ts`（`linkBadge`、`statusList`） | `p4b-pages.spec.ts`（E-13） |
| FM-58–FM-65（NTRIP 开关、Host、Port、Mountpoint、User、只写 Password、GGA 周期、RTCM 来源） | NTRIP | `src/pages/ntrip.ts`（`form`）、`p4b-shared.ts`（`buildDraftForm`，保存期间锁定源表选点与表单） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-13） |
| FM-66–FM-67（跨页共享的 33 s 独立源表六态、加载中禁用按钮、选点填草稿、改 caster 作废且断线不误报） | NTRIP | `src/pages/ntrip.ts`（`fetchTable`、`renderTable`）、`config-service.ts`（`getTableController`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-14：`table-ok`/`table-empty`/`table-error`/`table-timeout`+切页返回 Loading） |
| FM-68（`status.dev` 运行时长、8-bit/内部堆、最大块、复位原因） | Diagnostics | `src/pages/diagnostics.ts`（`runtime`、`syncCounters`） | `p4b-pages.spec.ts`（E-18） |
| FM-69（前端会话计数：丢帧、截断、迟到 ACK、超时、重连） | Diagnostics | `src/pages/diagnostics.ts`（`frontend` 只读 `transport.stats` 与 `transport.requests.stats`） | `p4b-pages.spec.ts`（E-18、E-28） |
| FM-70（`cmd diag` 堆与 BootArena 快照及截断警告） | Diagnostics | `src/pages/diagnostics.ts`（`diagCard("d-hp", ...)`）、`config-service.ts`（`queryDiagnostic`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-18：`diag-trunc` 真实 mock） |
| FM-71（`cmd diag.tasks` 任务栈与 HWM 快照） | Diagnostics | `src/pages/diagnostics.ts`（`diagCard("d-tk", ...)`）、`config-service.ts`（`queryDiagnostic`） | `p4b-pages.spec.ts`（E-18：`diag-trunc` 真实 mock） |
| FM-72–FM-74（蓝牙白名单展示、MAC 格式校验/重复拦截/上限 4 添加与删除） | Bluetooth | `src/pages/bluetooth.ts`（`addMac`、`sync`）、`config-service.ts`（`formatMacInput`、`isValidMac`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-16） |
| FM-75（配对窗口 `bt.pair_next` 及 `unsupported` 禁用保护） | Bluetooth | `src/pages/bluetooth.ts`（`pairSw`、`pairUnsupErr`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-17） |
| 跨页韧性（E-02 / E-15 / E-28 / E-29） | 全分片 | `p4b-shared.ts`、`config-service.ts`、各页面 | `p4b-pages.spec.ts`（E-02 `reconnect`、E-15、E-28 `invalid`、E-29 `caps-change`） |

## 3. 与 V1 行为差异及理由

1. **ACK 超时不判为失败，统一展示“结果未知，重新连接以同步”**：V2 遵循 `v2-architecture.md`，超时后在页顶显示警告横幅并提供“Reconnect to sync”，绝不自动重发非幂等/写配置命令。
2. **表单分 Draft / Pending / Confirmed 三态，且 config/status 心跳不覆盖脏草稿（E-15）**：通过 `store.editDraft`、`store.displayValue`、`discardMatchingDraft` 与 `createDraftBanners` 保留未保存草稿，在设备端变化或 `caps` 收缩时给出明确提示。
3. **预设与恢复默认采用严格串行批量并展示三组结果，明确说明非原子操作**：确认框列出 `Skipped` 项与“not atomic”提示（默认焦点在 Cancel），弹框期间目录变更则自动以最新计划重新确认；首条明确失败标为 `saveFailed` 并展示失败项与未执行项。
4. **4G/NTRIP 表单将 `net.enable=1` / `ntrip.enable=1` 排在最后发送**：避免在参数尚未写入前先触发拨号或连接。
5. **NTRIP 源表跨页共享 33 s 独立槽位与状态区分**：切页返回保持 Loading 与有效缓存，区分断线、caster 改动、设备 `err:"timeout"` 与本地 33 s 无回包超时；保存表单期间锁定源表选点器与拉取按钮。
6. **Wi-Fi 热点保持纯只读**：仅展示 `hello.bt_name` 与 `location.host`，不增加硬件不支持的 STA/AP+STA 假配置项。
7. **截止仰角与 GGA 门控阈值采用 Stepper 700 ms 合并与本地越界拦截**：减少冗余 `set` 帧并在前端直接拦截非法范围。
8. **设备字符串全部使用 `textContent` 且缺失值显 `--`/`Unavailable`**，杜绝 HTML 注入与缺失值伪装为 `0`。

## 4. Gzip 体积增量

- **P4 起点基线**：`gzip = 27,515 B`
- **评审修复后最终产物**：
  - `builds/web-dist/index.html`: `0.50 kB`（gzip `0.33 kB`）
  - `builds/web-dist/app.css`: `22.77 kB`（gzip `5.18 kB`）
  - `builds/web-dist/app.js`: `102.07 kB`（gzip `36.26 kB`）
  - 单文件 `index.html.gz`：`raw = 128,587 B`，**`gzip = 42,917 B` / `65,536 B`（65.5%）**
- **相对 P4 起点总增量**：`42,917 - 27,515 = +15,402 B ≤ 15,500 B`（评审修复后预算上限内，余量 `98 B`）。
- **字节级可复现**：`npm run check:dist` 两次独立构建全部 5 个产物字节完全一致。

## 5. 验证命令结果表

说明：以下 E2E 与集成验证均基于 `tools/web_mock/web_mock.py` 本地模拟环境与 Playwright 规则验证，**不等同于 ESP32 实机 HIL / 烧录验证**；未执行 `idf.py`/烧录/串口/联网/git 提交操作。

| 命令 | 状态 | 关键输出 / 说明 |
| --- | --- | --- |
| `sha256sum -c docs/frozen.sha256` | PASS | 全部冻结文件校验 `OK` |
| `python3 tools/web_mock/web_mock.py --selftest` | PASS | `SELFTEST PASS: 31 scenarios and gzip index` + `HTTP, WS handshake, §6 examples, all §5 error codes, bye, 1009, OTA §2.3` |
| `npm --prefix main/web/app run typecheck` | PASS | `tsc --noEmit && tsc --noEmit --project tsconfig.test.json` 0 错误 |
| `npm --prefix main/web/app run lint` | PASS | `PASS: TypeScript source restrictions` |
| `npm --prefix main/web/app run lint:css` | PASS | `PASS: Safari 12 CSS and semantic colors` |
| `npm --prefix main/web/app run check:cycles` | PASS | `PASS: source dependency directions and cycles` |
| `npm --prefix main/web/app run check:contrast` | PASS | `PASS: 78 contrast pairs; minimum 3.28` |
| `npm --prefix main/web/app run check:fm` | PASS | `PASS: 88 FM entries have page assignments and test coverage` |
| `npm --prefix main/web/app run check:dist` | PASS | `raw=128587 B, gzip=42917 B / 65536 B (65.5%)`；`PASS: five assets from independent builds match byte for byte` |
| `npm --prefix main/web/app test` | PASS | 14 个测试文件、112 项测试全部通过（含 `p4b-pages.test.ts` 7 组回归用例与既有 13 文件 105 项） |
| `WV2_MOCK_PORT=8793 WV2_GALLERY_PORT=8794 PW_CHROMIUM=... npm --prefix main/web/app run e2e` | PASS | 51 / 51 通过（含全部 P3 视觉基线、Overview/Foundation、真实 mock 场景 `catalog-ignored`/`cell-pending`/`diag-trunc`、跨客户端目录刷新、NTRIP 切页保持 Loading 及 24 张截图） |
| ESP32 实机 HIL / 烧录验证 | NOT_RUN | 任务卡禁止烧录与串口操作；仅完成 Mock 与前端测试验证 |

## 6. 审阅截图目录

目录：`builds/web-artifacts/p4b-screens/`（共 24 张 PNG，全部验证无横向溢出）：

- `gnss-{390x844,1440x900}-{light,dark}.png`（4 张）
- `output-{390x844,1440x900}-{light,dark}.png`（4 张）
- `network-{390x844,1440x900}-{light,dark}.png`（4 张）
- `ntrip-{390x844,1440x900}-{light,dark}.png`（4 张）
- `bluetooth-{390x844,1440x900}-{light,dark}.png`（4 张）
- `diagnostics-{390x844,1440x900}-{light,dark}.png`（4 张）

## 7. 需 Architect 处理

1. **`src/core/` 最小增量审计（本轮评审修复按授权引入）**：
   - `src/core/request-queue.ts`：为 `batch` 增加可选 `BatchHooks`，新增单一目录协调点 `refreshCatalog(fromConfig?)` / `catalogLoading`（合并核心 post-`gnss.out.*` 刷新与页面刷新，消除重复读并向后兼容所有既有单测与集成测试）。
   - `src/core/store.ts`：新增只读 `gnssCapsRevision`（仅随 `beginSession` 与非蜂窝 `caps` 递增，供 Output 页响应同内容普通 `caps` 刷新目录）。
2. **`src/ui/components/controls.ts` 与 `src/ui/shell.ts` 后续可选整合**：
   - `controls.ts` 的 `input()` 目前仅监听 `change` 且不支持属性透传，P4b 仍在 `p4b-shared.ts` / `bluetooth.ts` 局部绑定内部 `<input>`。
   - `shell.ts` 尚未提供全局 toast 托管，当前各页面通过 `createPageHost` 自行托管并在卸载时随 `scope` 销毁。

## 8. 评审修复（针对 `builds/web-artifacts/reviews/WV2-P4b-review.md`，基线 `04b9d41`）

全部 **5 项 FAIL + 5 项 Minor** 均已逐条修复并补充自动化回归验证，无跳过项：

| 评审编号 | 修复内容 | 代码位置 | 回归测试 |
| --- | --- | --- | --- |
| **FAIL-1** | 在 `RequestQueue` 建立单一目录协调点 `refreshCatalog(fromConfig?)`，`Store` 增加 `gnssCapsRevision`；`output.ts` 订阅 `config` 与普通 `caps`（同内容亦刷新）触发合并回查，移除 `sendSingle`/`execBatch` 里的重复手调，`absorbOwnOutConfig` 吸收本页写后的紧随 `config` 帧实现零重复读；`openBatch` 确认前比对 `catalog` 引用与 `planSignature`，变化时以最新条目数重新弹出确认框 | `src/core/request-queue.ts`、`src/core/store.ts`、`src/pages/output.ts`、`src/services/config-service.ts` | `p4b-pages.test.ts`（跨客户端 `config`、同内容普通 `caps`、本页单写仅 1 次 `gnss.catalog`）；`p4b-pages.spec.ts`（双浏览器标签页跨客户端更新 GGA） |
| **FAIL-2** | `discardMatchingDraft` 仅在当前草稿未作废且值仍等于本次提交值时清理；新增跨页共享保存锁 `beginFormSave`/`isFormSaving`/`subscribeFormSave`，保存进行中跨页重载的新表单与 NTRIP 源表选点器/Fetch 按钮均保持锁定 | `src/services/config-service.ts`、`src/pages/p4b-shared.ts`、`src/pages/ntrip.ts` | `p4b-pages.test.ts`（旧 ACK 不删新草稿） |
| **FAIL-3** | `createPageHost` 提供 `alive()` 并在 `unknown`/`notify`/`setKey` 内置卸载守卫；`swapPanel` 接受 `alive` 守卫，父 scope 释放后拒绝创建子 `Lifecycle` 并立即销毁孤立组件；所有页面（`gnss`/`output`/`ntrip`/`bluetooth`/`diagnostics`/`p4b-shared`）每个 `await` 与批量进度回调后均检查 `host.alive()` | `src/pages/p4b-shared.ts`、全部 6 个页面文件 | `p4b-pages.test.ts`（卸载后 NTRIP 与 Diagnostics 迟到回包 0 `announce`、0 定时器、0 DOM 变更；50 次切页同时验证订阅数与 `clock.count`） |
| **FAIL-4** | 新增按 `Store` 托管的共享源表控制器 `getTableController`（无持久化 `store.subscribe` 泄漏），保留在途 `loading` 状态与按当前 `host:port` 签名匹配的挂载点结果，切页返回立即呈现 `Loading` 并在完成时切换为选点器 | `src/services/config-service.ts`、`src/pages/ntrip.ts` | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-14 切到 GNSS 再切回 NTRIP 仍显示 Loading 且 Fetch 禁用） |
| **FAIL-5** | `reportBatch` 改为 `!applied.length && !report.hasUnknown` 判为 `saveFailed`；新增 `createBatchStatus` 在 `saveFailed` 态下复用 `.save-details` 渲染失败项与未执行项列表，不改 `src/ui/**` | `src/pages/p4b-shared.ts`、`src/pages/output.ts` | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-12 多字段首条失败断言 `Save failed` + `Failed or unknown` + `Not applied`） |
| **Minor-1** | `runSerialBatch` 改为直接调用 `RequestQueue.batch(..., hooks)` 继承核心 `generation` 会话代保护；输出目录统一走 `RequestQueue.refreshCatalog`，彻底消除单写与批次后的重复只读请求 | `src/core/request-queue.ts`、`src/services/config-service.ts`、`src/pages/output.ts` | `p4b-pages.test.ts`（ACK 后断线重连取消余项不跨代续发；单写+config 仅 1 次目录查询） |
| **Minor-2** | 源表控制器以显式 `host:port` 签名配合 `conn.state` 区分断线（`disconnected`）、caster 改动（`stale`）、设备报错（含 `err:"timeout"`）与本地 33 s 无回包（`timeout`）；诊断请求被断线取消（`cancelled`）时撤掉 Loading 并显示可重试提示 | `src/services/config-service.ts`、`src/pages/ntrip.ts`、`src/pages/diagnostics.ts`、`src/i18n/{en,zh}-b.ts` | `p4b-pages.test.ts`（源表断线不误报 caster、设备 `timeout` 与 33 s 超时区分、诊断排队取消退出 Loading） |
| **Minor-3** | `buildDraftForm` 在单键能力被 `caps` 撤销时先清空 `<input>.value = ""`，再销毁子 `Lifecycle` 并清空容器，确保密码值不残留在隐藏 DOM 中 | `src/pages/p4b-shared.ts` | `p4b-pages.test.ts`（撤销 `net.pass` 清空并销毁密码输入） |
| **Minor-4** | `output.ts` 将 `ignored > 0` 警告移到空目录判断之前（空目录亦显示）；`output.ts` GGA 门控与 `bluetooth.ts` 配对开关在收到 `unsupported` 后禁用控件直到下次 `caps` | `src/pages/output.ts`、`src/pages/bluetooth.ts` | `p4b-pages.test.ts`（空目录 `ignored:3`、`bt.pair_next` `unsupported` 禁用并在下次 `caps` 恢复） |
| **Minor-5** | 在 `tools/web_mock/web_mock.py` 新增 `cmd diag`/`diag.tasks`（含 `diag-trunc`）、`catalog-ignored`、`cell-pending` 与跨客户端 `config` 广播并通过 `--selftest`；E-07/E-12/E-18 改为直接使用真实 mock 场景替代大部分 `routeWebSocket` 注入；修正报告 §2 的 FM-20–22 / FM-23–46 编号归属 | `tools/web_mock/web_mock.py`、`tests/e2e/p4b-pages.spec.ts`、`docs/reports/WV2-P4b-config-pages.md` | `web_mock.py --selftest`（31 场景 PASS）+ 51 项 E2E 全绿 |

WV2-P4b FIX FINISHED
