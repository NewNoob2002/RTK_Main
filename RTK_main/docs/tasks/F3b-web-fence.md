# 任务卡 F3b — 网页电子围栏、报警档案与浏览器校时（固件 + WebUI V2）

- **上游**：ADR-0026 §4、§5、§7；`docs/web/ws-protocol.md` §10（2026-12-03 已签字）；F3a（`376575c`，gzip 降至 59,872 B）；F4（`1a412fd`，S0 v1.0.1 + 完整报警档案与时间基）。
- **拆分方式**：基于同一份冻结契约 `docs/web/ws-protocol.md` §10，拆为两个无文件重叠的并行工作树：
  - **F3b-fw**（分支 `feat/f3b-fw`，Codex `gpt-6.2-sol high`）：固件侧 `components/web_proto`、`main/modules/web`、`main/modules/fence`、`test/web_proto`、`tools/main_host_check`。**严禁改动 `main/web/**` 与 `tools/web_mock/**`**。
  - **F3b-ui**（分支 `feat/f3b-ui`，Claude Sonnet 5.5 high）：前端侧 `main/web/app`、`main/web/ui`、`tools/web_mock`。**严禁改动任何 C/C++ 固件文件**。

---

## 1. F3b-fw（固件侧）范围与硬约束

1. **`components/web_proto`**：
   - `Error.hpp` / `Error.cpp` 新增 `kNotFound`（`"not_found"`）与 `kDupName`（`"dup_name"`）。
   - `Request.hpp` / `Request.cpp`：当 `t=="cmd"` 时允许可选嵌套对象 `"args":{...}`（仅一层标量，遵守 `ws-protocol.md` §1 两层上限），在 `Request` 暴露 `std::string_view args{}`（指向原帧内 `"args"` 切片，零堆分配，不增加 `Request` 大缓冲）；非 `cmd` 帧或非 `args` 键的嵌套对象保持 `kBadJson` 拒绝，既有 `test/web_proto` 语义 100% 兼容。
   - `test/web_proto` 补充 `cmd` 带 `args`、合法/非法嵌套、`not_found`/`dup_name` 映射单测。
2. **`main/modules/fence`**：
   - `FenceModule` 增加 `setHostTime(uint64_t epochMs)`（调用 `time_.setHostEpoch(epochMs, uptime())` 并返回当前 `Stamp` / 刷新 MQTT 时间快照），仅在 `kLink` 调用。
   - 如需从 `WebModule`（同在 `kLink`）直接复用 `FenceModule` 的 `store()`、`status()`、`get()`、`submit()`，保持不破坏 `FenceModule` 现有单执行器串行不变式，且调用 `FenceModule::submit` 或同线程直调路径时不得自锁（`WebModule` 与 `FenceModule` 都在 `kLink` 上运行！注意：`FenceModule::submit()` 内部若走队列等待自身会死锁，请专门核查并复用 `kLink` 同线程执行路径，且仍须触发 `changed()` / `publishMqttSnapshot()` / 关机写入门控 `StoreWriteGate`！）。
3. **`main/modules/web`（`WebLogic` / `WebModule` / 可拆分 `WebFence.cpp` 保持单函数 ≤ 60 行）**：
   - `hello.caps` / `caps` 新增 `"fence":{"slots":10,"max_points":40,"types":16,"sounds":1}`。
   - `status` 新增 `fence` 组（`set_ver`、`profile_rev`、`alarm`、`slot`），仅在首次全量或变化时发送。
   - 实现 `ws-protocol.md` §10 全部 8 条 `cmd`：`time.sync`、`fence.list`（5 槽/页）、`fence.get`（16 点/页，int32 `1e-7°`）、`fence.patch`（`Src::kWeb`）、`fence.del`（`Src::kWeb`）、`fence.log`（最多 16 条单帧）、`alarm.profile.get`（16 类型单帧）、`alarm.profile.set`（`Src::kWeb`）。
   - 所有出站帧严格 ≤ 1,024 B（经现有 `web::JsonWriter` 定长缓冲，不新增静态大缓冲，零堆分配）。
   - 所有写操作完成后正常触发 `FenceModule` 的 `fence.changed` MQTT 事件与 `dirty_` 判定刷新，确保 Wi-Fi 模式下网页修改后服务器能及时收到 `fence.changed` 并对账！
4. **验证门禁（F3b-fw 必跑）**：
   - `clang-format --style=file --dry-run --Werror`
   - `python3 -I tools/doc_check/doc_check.py --base <base>`
   - `sha256sum -c docs/frozen.sha256`（168/168 PASS）
   - `test/web_proto` 常规 + ASan/UBSan 全过
   - `tools/main_host_check` 常规 + ASan/UBSan 全过（新增 Web 围栏全链路单测：caps/status.fence、`time.sync` 优先级、`fence.list` 2 页、`fence.get` 3 页 40 点、`fence.patch` 正常/重名/空槽、`fence.del`、`fence.log`、`alarm.profile.get/set`、最坏 1,024 B 边界）
   - `idf.py -B builds/f3b-fw build`（0 warning）+ `idf.py -B builds/f3b-fw size` + `python3 -I tools/g7b_check/g7b_check.py --build builds/f3b-fw`（`G7b PASS`）
   - 交付报告写入 `RTK_main/docs/reports/F3b-fw-web-fence.md`（记录 Flash/DRAM/IRAM 增量与全门禁结果）。

---

## 2. F3b-ui（前端 V2 + `web_mock`）范围与硬约束

1. **核心协议与状态（`main/web/app/src/core/`）**：
   - 按 `docs/web/ws-protocol.md` §10 扩展 `protocol.ts`、`store.ts`、`caps.ts`、`request-queue.ts`：
     - 支持 `cmd` 携带可选 `args`；解析 `caps.fence`、`status.fence`、`fence.list`、`fence.get`、`fence.log`、`alarm.profile` 及扩展 `ack`（`ts_src`、`ver`、`set_ver`、`rev`、`not_found`/`dup_name`）。
     - 每次 WS 收到 `hello` 且存在 `caps.fence` 时，自动静默发送一次 `cmd time.sync {epoch_ms: Date.now()}`。
2. **围栏页（`#/fence`，Configure 分组下，仅 `caps.fence` 存在时显示）**：
   - **槽列表**：展示 10 槽（名称、启用、报警方向 进/出栏、类型 0–15、输出图标 LED/蜂鸣/振动、点数、`ver`、最后写入方 `src`），空槽清晰区分；顶部显示当前 `set_ver`、当前报警状态与主报警槽。
   - **离线 SVG 多边形预览**：点击已用槽分页拉取 `fence.get`，在纯离线 SVG 画布中自动等比缩放绘制闭合多边形、顶点序号、比例尺/边界跨度（不依赖任何在线地图瓦片）。
   - **属性编辑（`fence.patch`）与删除（`fence.del`）**：编辑名称（1–16 UTF-8 字节）、启用开关、进/出栏、类型（0–15）、LED/蜂鸣/振动开关；删除需二次确认；清晰提示 `dup_name` / `not_found`。
   - **外部修改冲突提示（ADR-0026 §3）**：打开编辑表单时记录该槽 `ver`；若期间 `status.fence.set_ver` 变动并检测到该槽 `ver` 已被外部（如 MQTT）修改，显示提醒栏，提供“重新载入”或“仍以本地覆盖”操作。
   - **报警档案编辑（`alarm.profile.get` / `alarm.profile.set`）**：同一页内的分栏/Tab 或独立区块，按类型 0–15 编辑 `mode`（关/声光/仅声/仅光）、`sound`（受 `caps.fence.sounds` 约束，当前默认 0）、`blink_ms`（默认 -1 / 常亮 0 / 自定义 100–2000 ms）、`motor`（0/1），保存后更新 `rev`，同样支持外部 `profile_rev` 变化提醒。
   - **改动记录（`fence.log`）**：展示最近 16 条变更（时间格式化、时间来源、写入方、操作、槽号、版本、结果码，冲突 `9` 高亮）。
   - 保持现有 WebUI V2 的中英双语（`i18n/`）、浅/深主题、桌面侧栏 + 移动端适配风格；**不包含**坐标顶点编辑（ADR-0026 §7 明确不在第一版）。
3. **离线模拟器（`tools/web_mock/web_mock.py`）**：
   - 完整模拟 `caps.fence`、`status.fence` 与 §10 全部 8 条 `cmd`（含 40 点示例围栏 3 页 `fence.get`、10 槽 2 页 `fence.list`、重名检查、报警档案 16 类型、改动记录追加、`time.sync`、以及模拟外部 MQTT 变更用于测试冲突提醒）。
4. **体积与验证门禁（F3b-ui 必跑）**：
   - **gzip 体积硬预算**：`main/web/ui/index.html.gz` 须 **≤ 65,536 B**（F3a 基线 59,872 B，可用余量 5,664 B；优先保持在 65,536 B 内，严禁自行调大上限）。
   - `npm run build:ui` 生成 `main/web/ui/index.html` 与 `main/web/ui/index.html.gz`，且 `python3 tools/web_mock/pack.py --check`（或对应校验）确认纯标准库回检一致、无告警。
   - `npm run check:dist`、`npm test`（Vitest，新增围栏/档案/SVG/冲突提示单测）、`npx playwright test`（E2E 新增围栏页完整场景，含编辑/删除/SVG/档案/日志/外部变更提示）全部 PASS。
   - `sha256sum -c docs/frozen.sha256`（168/168 PASS）。
   - 交付报告写入 `RTK_main/docs/reports/F3b-ui-web-fence.md`（记录新 gzip 字节数、各模块增量、Vitest/Playwright 结果）。
