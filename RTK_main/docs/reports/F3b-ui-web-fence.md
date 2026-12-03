# F3b-ui 交付报告：WebUI V2 电子围栏页

- 分支：`feat/f3b-ui`（未 merge、未 push）
- 依据：`docs/tasks/F3b-web-fence.md` §2（F3b-ui）、已签字的 `docs/web/ws-protocol.md` §10
- 范围：`main/web/app`（源码）、`main/web/ui`（构建产物）、`tools/web_mock/web_mock.py`、`tools/web_mock/pack.py`。**未改动任何 C/C++ 固件文件**，也未改动 `docs/**`（本报告除外）。

## 1. 体积结果

| 项 | F3a 基线 | F3b-ui | 增量 |
| --- | --- | --- | --- |
| 打包后 HTML（raw） | 200,899 B | 217,439 B | +16,540 B |
| `main/web/ui/index.html.gz`（zopfli，交付件） | 59,872 B | **65,494 B** | +5,622 B |
| 硬上限 | 65,536 B | 65,536 B（未调整） | 余量 **42 B** |
| 同一 HTML 经 stdlib `gzip -9` | 62,745 B | 68,646 B | +5,901 B |

余量只有 42 B，后续任何前端改动都要先重新测体积。

### 模块增量（分项测量，stdlib gzip 口径，粗略值）

| 模块 | 增量 |
| --- | --- |
| 围栏页 `src/pages/fence.ts` + `fence-model.ts`（SVG 预览、槽位表、编辑、报警档案、日志、冲突横幅） | ≈ 5.4 KB |
| 协议层（`protocol.ts` 新帧/caps/status.fence、`request-queue.ts` 数据帧表、`transport.ts` time.sync）、路由/导航、`fence.css` | ≈ 0.5 KB |
| i18n（`en-fence.ts` / `zh-fence.ts` + `cfg_not_found`/`cfg_dup_name`） | ≈ 0.5 KB（中文以 `\uXXXX` 转义进包，单字成本高） |

为压进上限做过的取舍：报警档案只显示当前类型（没有 16 行汇总表）；预览只用比例尺条，不显示东西/南北跨度文字；槽位表的状态和输出用纯文本；尽量复用已有 i18n key；改用 `||` 避免 es2017 对 `??`/`?.` 的降级膨胀；横幅用同一个 `banner()` 工厂。试过 terser 的 `unsafe_*` 等选项，收益只有 50–130 B 且风险不对称，已回退，`vite.config.ts` 未改。

## 2. 与契约的偏离（需 Architect 关注）

1. **`tools/web_mock/pack.py` 新增 `--no-size-check` 标志**（仅允许与 `--no-precompressed` 同用，否则 `parser.error`）；`main/web/app/scripts/build-post.mjs` 在取"规范 HTML"那一步传入它。
   - 原因：build-post 为了拿规范 HTML 会跑一次 `pack.py --no-precompressed`，该路径对 stdlib `gzip -9` 的结果按 65,536 B 判错。围栏页后，同一 HTML 的 stdlib gzip 为 68,646 B，会让构建在到达真正的 zopfli 检查前就失败。
   - 影响面：这份 stdlib gzip 只是临时文件，不会交付。交付件仍由 `build-post.mjs` 用 zopfli 生成，并在 `gz.length > maxGzipBytes` 时抛错；`pack.py` 默认路径（固件构建用，读取预压缩件并逐字节核对）上限检查不变。
   - **风险提示**：若预压缩件与源文件不一致，`pack.py` 会回退到 stdlib gzip，此时 68,646 B 会超限并让固件构建失败。这是故意的"防过期"行为，但意味着固件构建依赖 `ui/index.html.gz` 与 `ui/*` 同步（`npm run check:dist` 已覆盖）。
   - 上限 65,536 B 没有被调大。
2. **`pack.py` 没有 `--check` 标志**。任务卡写的是"`pack.py --check`（或对应校验）"，我用 `python3 -I tools/web_mock/pack.py --ui-dir main/web/ui --out <临时>` 作为对应校验：输出 `raw=217439 B, gzip=65494 B / 65536 B (99.9%), source=precompressed`，且输出文件与 `main/web/ui/index.html.gz` `cmp` 一致，无 WARNING。
3. `build-post.mjs` 的超限报错现在附带实际字节数，便于排查。

## 3. 功能对照（任务卡 §2）

| 要求 | 实现 |
| --- | --- |
| hello 且有 `caps.fence` 时静默 `cmd time.sync {epoch_ms: Date.now()}` | `src/core/transport.ts`；失败不弹提示 |
| `#/fence` 页，仅在 `caps.fence` 存在时可达，位于配置组 | `router.ts`/`shell.ts`/`routes-b.ts`；无能力时显示 unsupported |
| 10 槽列表（名称/启用/报警方向/类型/输出/点数/版本/来源）；空槽区分；顶部 set_ver、报警状态、主报警槽 | `fx-sl` 卡片（桌面表格，手机折叠为卡片行） |
| 离线 SVG 多边形预览（点击用到的槽→分页 `fence.get`，自动缩放，顶点编号，比例尺，无地图瓦片） | `fx-pv` 卡片；`fence-model.ts: project()` 等比例投影 + 取整比例尺 |
| `fence.patch` 编辑（名称 1–16 UTF-8 字节、启用、进/出栏、类型 0–15、LED/蜂鸣/振动）；`fence.del` 带确认框；`dup_name`/`not_found` 明确提示 | `fx-ed` 卡片；`dup_name` 显示在名称字段下；无顶点坐标编辑 |
| 冲突横幅（打开编辑时记录槽版本；`status.fence.set_ver` 变化且槽版本变化→"重新载入/覆盖"） | `banner()` 工厂；设备不按版本拒绝写入，"覆盖"仅是重置本地基线 |
| 报警档案（`alarm.profile.get/set`：模式、声音受 `caps.fence.sounds` 限制、闪烁默认/常亮/自定义 100–2000、振动；保存更新 rev；`profile_rev` 外部变化横幅） | `fx-pr` 卡片 |
| `fence.log` 最近 16 条（格式化时间、ts_src、src、op、槽、版本、结果码；码 9 高亮） | `fx-lg` 卡片；uptime 显示 `+x.x s`，Unix 秒显示 UTC；码 9 用 danger 徽标 |
| zh/en、明/暗、桌面侧栏与手机 | 已验证（390/1280 截图人工检查；360 px 无横向溢出由 E2E 断言） |

## 4. web_mock

- 新场景 `fence`、`fence-ext`（默认场景不变，避免影响既有测试）。
- 全部 8 个命令：`time.sync`、`fence.list`、`fence.get`、`fence.patch`、`fence.del`、`fence.log`、`alarm.profile.get`、`alarm.profile.set`；`status.fence` 随每个 status 帧下发；`hello.caps.fence = {slots:10, max_points:40, types:16, sounds:1}`。
- 错误：`not_found`、`dup_name`（同时写一条结果码 33 的 log）、`bad_value`；命令帧 `args` 为对象，数值最大 2^53。
- 初始数据：槽 0 "Field-A"（40 点，mqtt）、槽 3 "Gate"（4 点，web）、槽 7 "工地B"（5 点，boot，停用）；`set_ver` 6、档案 `rev` 3。
- `fence-ext` 另有 `POST /mock/fence-ext`（204）：改名槽 0 为 "MQTT-Edit"，`ver`/`set_ver` 各 +1，并写 log，用于外部变化横幅的 E2E。
- 所有帧 < 1024 B（最大 `fence.list` 页 391 B）。
- `run_selftest` 新增 `fence`/`fence-ext` 分支（hello caps、status.fence、time.sync、list/get、dup_name、patch/del 的 ver/set_ver、档案 rev、log、`/mock/fence-ext` 在两个场景下分别 204/404）。

## 5. 门禁结果

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 类型检查 | `npm run typecheck` | PASS |
| TS 规则 | `npm run lint` | PASS |
| CSS（Safari 12） | `npm run lint:css` | PASS |
| 依赖方向/环 | `npm run check:cycles` | PASS |
| 对比度 | `npm run check:contrast` | PASS（124 对，最小 3.28） |
| FM 覆盖 | `npm run check:fm` | PASS（88 项） |
| 构建产物 | `npm run build:ui` | PASS（zopfli gzip=65,494 B / 65,536 B） |
| 产物一致性 | `npm run check:dist` | PASS（5 个资产与 `main/web/ui` 逐字节一致） |
| pack.py 校验 | `python3 -I tools/web_mock/pack.py --ui-dir main/web/ui --out <tmp>` | PASS（source=precompressed，输出与 `index.html.gz` cmp 一致） |
| Vitest | `npm test` | PASS：19 文件 / 174 用例（新增 `tests/unit/fence.test.ts` 10 项、`request-queue.test.ts` +1 项） |
| Playwright | `npm run build:gallery && npx playwright test` | PASS：119 用例（含视觉 27、新增 `tests/e2e/fence.spec.ts` 4 项） |
| mock 自测 | `python3 -B tools/web_mock/web_mock.py --selftest` | PASS（39 个场景 + gzip 索引） |
| 冻结校验 | `sha256sum -c docs/frozen.sha256`（在 `RTK_main`） | PASS（168/168） |
| 固件/C++ | — | NOT_RUN（本任务不涉及，未改动任何 C/C++） |

### 新增测试内容

- **Vitest**：`project()` 等比例投影与比例尺；名称 UTF-8 字节数、闪烁取值、日志时间格式、`slotChanged`；协议解码（`fence.list/get/log`、`alarm.profile`、`status.fence`、`caps.fence`，含畸形帧拒绝）；`Router.available()` 仅在有 `caps.fence` 时含 `fence`；hello 后静默 `time.sync`；围栏页（列表、SVG 40 个顶点圆点/多边形/比例尺、patch、dup_name、删除确认框）；冲突横幅的重新载入/覆盖；报警档案（自定义闪烁校验、常亮/默认映射、`profile_rev` 横幅）；日志（新→旧、码 9 徽标）；挂载/卸载无订阅与定时器泄漏、不支持设备的降级；请求队列对围栏数据帧的完成逻辑。
- **Playwright**：`fence` 场景（十槽列表、离线 SVG、time.sync 静默、无外部网络请求、360 px 无溢出；编辑/dup_name/删除确认；档案编辑与日志顺序）和 `fence-ext` 场景（`POST /mock/fence-ext` → 冲突横幅 → 重新载入/覆盖）。

## 6. 环境说明与未验证项

- 视觉基线目录 `builds/web-artifacts/baseline`（git 忽略）在新 worktree 里缺失，首次跑 Playwright 会有 25 项视觉用例失败；从 `RTK_Main-f3a` 工作树复制后全部通过。这是环境准备问题，不是回归。
- Playwright 的 `fill()` 只触发 `input` 事件，控件监听 `change`，E2E 里在 `fill` 后用 `press("Tab")` 触发；否则错误提示行折叠会造成布局位移，吞掉 Save 的点击。这是测试写法约束，不是页面缺陷。
- **未做真机验证**：页面只对 `web_mock` 测过，没有连真实固件（F3b 固件侧 `fence.*` 命令不在本任务范围）。字段口径依据 ws-protocol §10，真机联调时可能暴露差异。
- 体积余量只有 42 B；zopfli 输出对代码细节有 ±100 B 级的波动，下一次前端改动可能超限，需要先削减再合入。
