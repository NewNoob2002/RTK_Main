# WV2-P4 公共规则（P4a / P4b 都必须遵守）

先读 `AGENTS.md`、`docs/tasks/WV2-webui-v2.md`、`docs/web/v2-architecture.md`（§4 核心层、§5 信息架构与 FM、§5.1）、
`docs/web/v2-design-system.md`、`docs/web/v2-test-plan.md`（E 用例、§3.1 FM↔E 映射、mock 场景）、
`docs/reports/WV2-P0b-feature-matrix.md`（每个 FM 的 V1 行为、协议键、错误处理）、`docs/web/ws-protocol.md`、
`docs/reports/WV2-P2a-frontend-core.md`、`docs/reports/WV2-P3-ui-foundation.md`、V1 源码 `main/web/ui/app.js`（行为基准）。

## 并行与写入范围

两个分片在**各自独立的 git worktree** 并行开发，之后由 Architect 合并。为避免冲突，只写自己分片拥有的文件：

| 共享文件 | 规则 |
| --- | --- |
| `src/pages/routes-<a|b>.ts` | 只改自己的；在此按 `ctx.route` 分派到自己的页面，其余返回 `null` |
| `src/i18n/en-<a|b>.ts`、`zh-<a|b>.ts` | 只改自己的；键名加页面前缀（如 `fw`/`sys`/`fac`，`gnss`/`out`/`net`/`ntrip`/`bt`/`diag`），zh 必须全覆盖 |
| `src/styles/pages-<a|b>.css` | 只改自己的；只引用 tokens |
| `src/pages/<page>.ts`、`src/services/<domain>-service.ts` | 新建自己分片的文件 |
| `tests/unit/<slice>-*.test.ts`、`tests/e2e/<slice>-*.spec.ts` | 新建自己的测试文件 |
| `src/core/**`、`src/ui/**`、`src/main.ts`、`src/i18n/{en,zh,index}.ts`、`src/pages/{overview,placeholder,context}.ts`、其他 styles、已有测试 | **不得修改**。确需修改（核心缺陷、通用组件缺失）：先在页面内局部实现，并在报告“需 Architect 处理”节写明位置、原因与建议补丁 |
| `tools/web_mock/**`、`main/web/ui/**`、C++/CMake、`docs/web/**` | 不得修改；mock 缺场景写进报告 |

已有测试中断言占位页文案的，若因你替换页面而失败：不改旧测试，在报告中列出失败用例与原因，由 Architect 合并时处理。

## 实现要求

- 页面只通过 `ctx.transport.requests`（请求队列）与 `ctx.http` 访问设备；不得直接用 WebSocket、不得自定义协议格式。
- 设置项的类型/范围/单位只来自 `src/schema/settings.ts`；表单分 Draft / Pending / Confirmed，config/status 刷新不得覆盖脏草稿（E-15）。
- 保存态用 SaveState 五态；ACK 超时 = “结果未知，重新连接以同步”，不得判为失败，不得自动重发非幂等/危险命令。
- 离线由 shell 统一只读；页面控件放进返回的 `controls` fieldset（参见 `ShellPage`）或使用默认包裹。
- 缺失字段显示 `Unavailable`/`--`，不显示 0；设备字符串一律 `textContent`。
- caps 驱动：不支持的项隐藏或显示统一的“不支持”说明，不显示虚假入口。
- 组件全部复用 `src/ui/components`；`destroy`/scope 释放监听与定时器；切页 50 次订阅不增长。
- 注释中文；新增函数英文 TSDoc；禁止 `any`、innerHTML 系列；遵守 `check:cycles` 依赖方向。

## 测试与端口

- 每个分片用独立端口避免冲突：P4a `WV2_MOCK_PORT=8791 WV2_GALLERY_PORT=8792`，P4b `8793/8794`（npm 脚本前加环境变量）。
- Chromium：`PW_CHROMIUM=/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-wv2/RTK_main/builds/web-artifacts/tools/chromium-extracted/chrome-linux/chrome`。
- E2E 用 mock `--scenario`（`scenario.ts` 的 fixture）。截图存 `builds/web-artifacts/p4<a|b>-screens/`（每页 390×844 与 1440×900 × Light/Dark）。
- 全部 `npm run typecheck lint lint:css check:cycles check:contrast check:fm check:dist test e2e` 通过；两次构建字节一致。
- 依赖已装（node_modules 为符号链接），**不得** `npm install`、联网、git commit/push、烧录。

## 报告

`docs/reports/WV2-P4<a|b>-*.md`：文件清单、每个 FM 的实现位置与对应 E 用例、与 V1 行为差异（逐条说明理由）、gzip 增量、
每条命令 PASS/FAIL/NOT_RUN、截图目录、“需 Architect 处理”。最后一行写 `WV2-P4<a|b> FINISHED`。
