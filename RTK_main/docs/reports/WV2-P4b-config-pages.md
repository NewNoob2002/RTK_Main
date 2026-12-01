# WV2-P4b 实现报告 — GNSS / Data Output / Network / NTRIP / Bluetooth / Diagnostics

## 1. 文件清单

全部改动严格限定在 `docs/tasks/WV2-P4-common.md` 允许的 P4b 写入范围内，未修改 `src/core/**`、`src/ui/**`、`src/main.ts`、`src/i18n/{en,zh,index}.ts`、`src/pages/{overview,placeholder,context}.ts`、已有样式、已有测试、`tools/web_mock/**`、`main/web/ui/**`、`docs/web/**` 或冻结文件。

| 文件路径 | 类型 | 职责 |
| --- | --- | --- |
| `main/web/app/src/pages/routes-b.ts` | 修改 | 分派 `gnss`/`output`/`network`/`ntrip`/`bluetooth`/`diagnostics` 六个路由，其余路由返回 `null` |
| `main/web/app/src/i18n/en-b.ts` | 修改 | P4b 英文文案（带 `cfg`/`gnss`/`out`/`net`/`ntrip`/`bt`/`diag` 前缀） |
| `main/web/app/src/i18n/zh-b.ts` | 修改 | P4b 中文文案（`satisfies Record<keyof typeof enB, string>` 全覆盖） |
| `main/web/app/src/styles/pages-b.css` | 修改 | P4b 页面局部布局样式（仅引用 tokens，符合 Safari 12 门禁） |
| `main/web/app/src/services/config-service.ts` | 新增 | 串行批量执行器 `runSerialBatch`、`orderEnableLast`、预设与恢复默认计划（复用 `services/output-presets.ts`）、设置值解码、MAC 格式化/校验、CSQ 格式化、目录修订拉取器 `createCatalogFetcher`、诊断查询类型收窄 `queryDiagnostic` |
| `main/web/app/src/pages/p4b-shared.ts` | 新增 | P4b 共用界面设施：`createPageHost`（离线 `controls` fieldset、结果未知提示与重连同步、toast 反馈）、`createCapStepper`、`createDraftBanners`、`reportBatch`、五态串行草稿表单 `buildDraftForm`、只读指标列表与错误码映射 |
| `main/web/app/src/pages/gnss.ts` | 新增 | GNSS 页面（FM-07–09 只读、FM-14–19） |
| `main/web/app/src/pages/output.ts` | 新增 | Data Output 页面（FM-20–46） |
| `main/web/app/src/pages/network.ts` | 新增 | Network 页面（FM-47–51、FM-53–57） |
| `main/web/app/src/pages/ntrip.ts` | 新增 | NTRIP 页面（FM-52、FM-58–67） |
| `main/web/app/src/pages/bluetooth.ts` | 新增 | Bluetooth 页面（FM-72–75） |
| `main/web/app/src/pages/diagnostics.ts` | 新增 | Diagnostics 页面（FM-68–71） |
| `main/web/app/tests/unit/p4b-pages.test.ts` | 新增 | P4b 服务与页面单元测试（含 50 次切页订阅无泄漏、catalog 警告/非法历史值、诊断截断、NTRIP 33 s 超时、GNSS 700 ms 合并与越界拦截） |
| `main/web/app/tests/e2e/p4b-pages.spec.ts` | 新增 | P4b Playwright E2E 验收套件（E-02、E-04–E-18、E-28、E-29 与 24 张审阅截图采集） |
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
| FM-20–FM-38（动态消息目录 19 项 NMEA/RTCM/UNLOG） | Data Output | `src/pages/output.ts`（`renderCatalog`、`refreshCatalog`、`sendSingle`）、`config-service.ts`（`createCatalogFetcher`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-07） |
| FM-39（`ignored > 0` 提示、非法历史周期 disabled、Off 按位允许、Base 模式提示） | Data Output | `src/pages/output.ts`（`renderCatalog` L204–L225） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-07） |
| FM-40–FM-43（4 套输出预设：Rover 1 Hz / Survey 5 Hz / Base RTCM3 / Minimal NMEA） | Data Output | `src/services/config-service.ts`（`OUTPUT_PRESETS`、`planPreset`，复用 `services/output-presets.ts`）、`src/pages/output.ts`（`confirmBatch`、`runBatch`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-08：`limited` 过滤跳过项 + `normal` 串行部分失败三组结果） |
| FM-44（恢复默认：仅发被覆盖项） | Data Output | `src/services/config-service.ts`（`planRestoreDefaults`）、`src/pages/output.ts`（`restoreBtn`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-09） |
| FM-45（GGA Gate 开关、最小卫星阈值与 `GGA held` 状态） | Data Output | `src/pages/output.ts`（`gateOn`、`gateMin`、`gateBadge`、`heldAlert`、`syncGate`） | `p4b-pages.spec.ts`（E-10） |
| FM-46（保存到闪存 `cmd save`） | Data Output | `src/pages/output.ts`（`saveToFlash`，区分成功 / 错误码 / 超时结果未知） | `p4b-pages.spec.ts`（E-11：`normal` / `save-fail` / `save-timeout`） |
| FM-47（Wi-Fi SoftAP 只读信息：SSID=`hello.bt_name`、地址=`location.host`，无 STA/AP+STA 假入口） | Network | `src/pages/network.ts`（`wifi` 只读列表、`netAp`） | `p4b-pages.spec.ts`（E-12） |
| FM-48–FM-51（4G 阶段、`enable_pending`、SIM、CSQ `99`→`--`、IP） | Network | `src/pages/network.ts`（`phaseBadge`、`pendBadge`、`cellInfo`）、`config-service.ts`（`formatCsq`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-12：`cell-offline`） |
| FM-53–FM-57（4G 开关、APN、用户名、只写密码、认证方式，`net.enable=1` 最后发送，按 `caps` 隐藏） | Network | `src/pages/network.ts`（`cellForm`）、`p4b-shared.ts`（`buildDraftForm`）、`config-service.ts`（`orderEnableLast`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-12 五态 + 顺序验证、E-15 刷新不覆盖脏草稿） |
| FM-52（NTRIP 连接状态读数） | NTRIP | `src/pages/ntrip.ts`（`linkBadge`、`statusList`） | `p4b-pages.spec.ts`（E-13） |
| FM-58–FM-65（NTRIP 开关、Host、Port、Mountpoint、User、只写 Password、GGA 周期、RTCM 来源） | NTRIP | `src/pages/ntrip.ts`（`form`）、`p4b-shared.ts`（`buildDraftForm`，`autocomplete="off"`、不回显不入 `localStorage`） | `p4b-pages.spec.ts`（E-13） |
| FM-66–FM-67（独立 33 s 源表六态、加载中禁用按钮、选点填草稿、改 caster 立即作废） | NTRIP | `src/pages/ntrip.ts`（`fetchTable`、`renderTable`、`sync`、`casterDirty`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-14：`table-ok` / `table-empty` / `table-error` / `table-timeout`） |
| FM-68（`status.dev` 运行时长、8-bit/内部堆、最大块、复位原因） | Diagnostics | `src/pages/diagnostics.ts`（`runtime`、`syncCounters`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-18） |
| FM-69（前端会话计数：丢帧、截断、迟到 ACK、超时、重连） | Diagnostics | `src/pages/diagnostics.ts`（`frontend` 只读 `transport.stats` 与 `transport.requests.stats`） | `p4b-pages.spec.ts`（E-18、E-28） |
| FM-70（`cmd diag` 堆与 BootArena 快照及截断警告） | Diagnostics | `src/pages/diagnostics.ts`（`diagCard("d-hp", ...)`）、`config-service.ts`（`queryDiagnostic`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-18） |
| FM-71（`cmd diag.tasks` 任务栈与 HWM 快照） | Diagnostics | `src/pages/diagnostics.ts`（`diagCard("d-tk", ...)`）、`config-service.ts`（`queryDiagnostic`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-18） |
| FM-72–FM-74（蓝牙白名单展示、MAC 格式校验/重复拦截/上限 4 添加与删除） | Bluetooth | `src/pages/bluetooth.ts`（`addMac`、`sync`）、`config-service.ts`（`formatMacInput`、`isValidMac`） | `p4b-pages.test.ts` + `p4b-pages.spec.ts`（E-16） |
| FM-75（配对窗口 `bt.pair_next`） | Bluetooth | `src/pages/bluetooth.ts`（`pairSw`） | `p4b-pages.spec.ts`（E-17） |
| 跨页韧性（E-02 / E-15 / E-28 / E-29） | 全分片 | `p4b-shared.ts`（`createDraftBanners`、`createPageHost`、`buildDraftForm`）、各页面 | `p4b-pages.spec.ts`（E-02 `reconnect`、E-15 `cell-offline`、E-28 `invalid`、E-29 `caps-change`） |

## 3. 与 V1 行为差异及理由

1. **ACK 超时不判为失败，统一展示“结果未知，重新连接以同步”**：V1 将请求超时视作普通失败提示；V2 遵循 `v2-architecture.md` 与 `WV2-P4-common.md`，超时后在页顶显示警告横幅并提供“Reconnect to sync”触发重连同步，绝不自动重发非幂等/写配置命令。
2. **表单分 Draft / Pending / Confirmed 三态，且 config/status 心跳不覆盖脏草稿（E-15）**：V1 在收到状态/配置推送时可能冲掉正在输入的表单内容；V2 通过 `store.editDraft`、`store.displayValue` 与 `createDraftBanners` 保留未保存草稿，在设备端配置变化或 `caps` 收缩时给出明确横幅提示。
3. **预设与恢复默认采用严格串行批量并展示三组结果，明确说明非原子操作**：V1 未在确认前展示将被跳过的目录项，也不区分“已生效 / 失败或未知 / 未执行”；V2 在确认框中列出 `Skipped` 项与“not atomic”提示（默认焦点在 Cancel），执行时显示进度并在失败/超时处立即停止。
4. **4G 表单强制将 `net.enable=1` 排在最后发送**：避免在 APN/认证参数尚未写入前先触发拨号导致使用旧参数连接。
5. **NTRIP 源表独立 33 s 六态槽位与 caster 变更立即作废**：与普通设置队列分离；拉取期间禁用触发按钮，改动 Host/Port 立即使既有源表作废，选点仅写入草稿而不隐式保存。
6. **Wi-Fi 热点保持纯只读**：仅展示 `hello.bt_name` 与 `location.host`，严格不添加硬件不支持的 STA/AP+STA 假配置项。
7. **截止仰角与 GGA 门控阈值采用 Stepper 700 ms 合并与本地越界拦截**：减少连续微调产生的冗余 `set` 帧，同时越界输入在前端直接报错、不向设备发帧。
8. **设备字符串全部使用 `textContent` 且缺失值显 `--`/`Unavailable`**：杜绝 V1 潜在的 HTML 注入与缺失读数伪装成 `0` 的问题。

## 4. Gzip 体积增量

- **P4 起点基线**（仅 Overview + 占位路由，未引入 P4b 业务与部分树摇组件）：`gzip = 27,515 B`
- **P4b 完成后构建产物**：
  - `builds/web-dist/index.html`: `0.50 kB`（gzip `0.33 kB`）
  - `builds/web-dist/app.css`: `22.77 kB`（gzip `5.18 kB`）
  - `builds/web-dist/app.js`: `96.88 kB`（gzip `34.77 kB`）
  - 合并内联后单文件 `index.html.gz`：`raw = 123,388 B`，**`gzip = 41,453 B` / `65,536 B`（63.3%）**
- **相对 P4 起点总增量**：`41,453 - 27,515 = +13,938 B ≤ 14,000 B`（预算内，余量 `62 B`）。
- **增量构成说明**：上述 `+13,938 B` 中包含约 `~2.7 KB` 原本在 P3 阶段因仅有 Overview 页面而被 Vite tree-shaking 移除的既有共享组件与服务（`stepper`、`table`、`saveState`、`progress`、`toast`、`dialog`、`toggleSwitch`、`segmentedControl`、`input`、`loadingState`、`errorState`、`services/output-presets.ts`），P4b 自身页面、服务、双语词条与样式的净增量约为 `~11.2 KB`。
- **字节级可复现**：`npm run check:dist` 两次独立构建全部 5 个产物字节完全一致。

## 5. 验证命令结果表

说明：以下 E2E 与集成验证均基于 `tools/web_mock/web_mock.py` 本地模拟环境与 Playwright 规则验证，**不等同于 ESP32-S3 实机 HIL / 烧录验证**；按任务卡禁令，未执行 `idf.py`/烧录/串口/联网/git 提交操作。

| 命令 | 状态 | 关键输出 / 说明 |
| --- | --- | --- |
| `npm --prefix main/web/app run typecheck` | PASS | `tsc --noEmit && tsc --noEmit --project tsconfig.test.json` 0 错误 |
| `npm --prefix main/web/app run lint` | PASS | `PASS: TypeScript source restrictions` |
| `npm --prefix main/web/app run lint:css` | PASS | `PASS: Safari 12 CSS and semantic colors` |
| `npm --prefix main/web/app run check:cycles` | PASS | `PASS: source dependency directions and cycles` |
| `npm --prefix main/web/app run check:contrast` | PASS | `PASS: 78 contrast pairs; minimum 3.28` |
| `npm --prefix main/web/app run check:fm` | PASS | `PASS: 88 FM entries have page assignments and test coverage` |
| `npm --prefix main/web/app run check:dist` | PASS | `raw=123388 B, gzip=41453 B / 65536 B (63.3%)`；`PASS: five assets from independent builds match byte for byte` |
| `npm --prefix main/web/app test` | PASS | 14 个测试文件、110 项测试全部通过（含 `p4b-pages.test.ts` 5 项及既有 13 个文件 105 项） |
| `WV2_MOCK_PORT=8793 WV2_GALLERY_PORT=8794 PW_CHROMIUM=... npm --prefix main/web/app run e2e` | PASS | 51 / 51 通过（含全部 P3 视觉基线对比、Overview/Foundation 既有测试、P4b 全部 E 用例及 24 张截图采集；无既有测试失败） |
| `sha256sum -c docs/frozen.sha256` | PASS | 全部冻结文件校验 `OK` |
| ESP32 实机 HIL / 烧录验证 | NOT_RUN | 任务卡禁止烧录与串口操作；仅完成 Mock 与前端测试验证 |

## 6. 审阅截图目录

目录：`builds/web-artifacts/p4b-screens/`（共 24 张 PNG，全部已验证 `documentElement.scrollWidth <= viewport.width` 无横向溢出，并人工抽检布局与暗亮对比度）：

- `gnss-{390x844,1440x900}-{light,dark}.png`（4 张）
- `output-{390x844,1440x900}-{light,dark}.png`（4 张）
- `network-{390x844,1440x900}-{light,dark}.png`（4 张）
- `ntrip-{390x844,1440x900}-{light,dark}.png`（4 张）
- `bluetooth-{390x844,1440x900}-{light,dark}.png`（4 张）
- `diagnostics-{390x844,1440x900}-{light,dark}.png`（4 张）

## 7. 需 Architect 处理

1. **`tools/web_mock/web_mock.py` 缺失以下场景 / 命令（P4b 禁止改 mock，已在 `p4b-pages.spec.ts` 中通过 `page.routeWebSocket` 局部覆盖验证）**：
   - `cmd diag` 与 `cmd diag.tasks` 未在 `web_mock.py` 中实现（默认回 `ok: false, err: "unsupported"`），建议在 mock 中补充标准 `t: "diag"`（含 `truncated: true` 场景）与 `t: "diag.tasks"` 响应。
   - `output_catalog` 响应固定 `ignored: 0`，缺少注入 `ignored > 0`、历史非法 `configured` 周期、以及禁 Off（`bit 0 = 0`）行的场景。
   - `status.cellular.enable_pending` 恒为 `False`，建议在 `cell-offline` 或专用场景支持切换为 `True`。
   - `caps-change` 场景仅移除 `gnss.rate` 的 `20 Hz`（立即生效控件），未缩小蜂窝草稿字段（如 `net.apn.maxLen`）以直接触发草稿作废提示。
2. **`src/ui/components/controls.ts` 的 `input()` 组件扩展建议（P4b 已在 `p4b-shared.ts` / `bluetooth.ts` 局部绑定内部 `<input>` 绕过）**：
   - 当前 `input()` 仅监听 `change` 而未提供 `onInput`，也不支持透传 `placeholder` / `maxLength` / `autocomplete`；表单页面在用户键入时即需标记脏草稿（`unsaved`）及 MAC 即时格式化，因此 P4b 暂时通过 `el.querySelector("input")` 绑定 `input` 事件与属性。建议后续在 `controls.ts` 为 `input()` 增加可选 `onInput`、`placeholder`、`maxLength`、`autocomplete`。
3. **`src/ui/shell.ts` 全局 Toast 容器建议（P4b 已在 `createPageHost` 内挂载并随 `ctx.scope` 销毁）**：
   - 当前 `PageContext` 未暴露全局 toast 通知回调，每个 P4b 页面各自挂载一份 `toast(ctx.clock)`。合并 P4a + P4b 时若希望跨页切换仍保留瞬时提示，建议由 `shell.ts` 统一托管并注入 `ctx.notify`。
4. **合并阶段视觉基线说明**：
   - 本 worktree 初始未包含 gitignored 的 `builds/web-artifacts/baseline/*.png`，验收时从主仓库 `RTK_Main-wv2/RTK_main/builds/web-artifacts/baseline/` 同步原始 P3 基线后 `visual/foundation.spec.ts` 全部通过（0 像素回归）。

WV2-P4b FINISHED
