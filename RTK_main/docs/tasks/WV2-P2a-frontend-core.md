# WV2-P2a — V2 前端工程与核心层

先读 `AGENTS.md`、`docs/tasks/WV2-webui-v2.md`、`docs/web/v2-architecture.md`（本卡的规格，冲突时以架构文档为准）、
`docs/web/v2-design-system.md`、`docs/web/v2-test-plan.md`、`docs/web/ws-protocol.md`、`main/web/ui/app.js`（V1 行为参考）。

依赖已由 Architect 装好：`main/web/app/package.json` + `node_modules/`（vite 6.4.1、vitest 3.2.4、typescript 5.9.3、
happy-dom 17.6.3、@playwright/test 1.49.1、acorn、ws）。**不得** `npm install`/新增依赖/联网；需要新依赖就停下并在报告中说明。
可修改 `package.json` 的 `scripts` 字段。Chromium 在 `~/.cache/ms-playwright/chromium-1148`。

## 写入范围

只写 `main/web/app/**`（除 `node_modules/`）与 `docs/reports/WV2-P2a-*.md`、`builds/**`。
**不得**写 `main/web/ui/`（V1 继续是固件页面，直到 P4 切换）、`tools/web_mock/`（P2b 并行在改）、任何 C++/CMake。

## 交付

1. 工程：`tsconfig.json`（strict、noUncheckedIndexedAccess、noImplicitOverride、lib 不含 ES2018+ 以外的运行时 API——用 `lib: ["ES2017","DOM"]`）、
   `vite.config.ts`（架构 §2：iife、`build.target` 列表、单 JS/CSS、固定文件名、无 sourcemap、`emptyOutDir` 只针对 `builds/web-dist/`）、
   `index.html`、`scripts/build-post.mjs`（把 HTML 改写为 `<link rel="stylesheet" href="app.css">` 与 `<script src="app.js"></script>`，
   复制 `../ui/logo.png` 到 `builds/web-dist/`，头部 `/*! GENERATED … */` 与 Lucide ISC/Feather MIT 声明，确定性输出）。
   npm scripts：`dev`、`build`（→ `builds/web-dist/`，然后调 `python3 ../../../tools/web_mock/pack.py --ui-dir builds/web-dist --out builds/web-dist/index.html.gz` 打印 gzip）、
   `build:ui`（P4 切换用：把 3 个文件复制进 `main/web/ui/`；本阶段**不执行**）、`typecheck`、`lint`、`lint:css`、`check:cycles`、`check:contrast`、
   `check:dist`（P4 后才有意义：现在 `main/web/ui` 仍是 V1，脚本在检测到 V1 时打印 SKIP 并以 0 退出，检测依据为 GENERATED 头）、
   `check:fm`（从 `docs/reports/WV2-P0b-feature-matrix.md` 抽 FM 号，检查都出现在 `docs/web/v2-test-plan.md` §3.1 表中）、`test`、`e2e`。
   路径以 `RTK_main/` 为根解析，不写死绝对路径。
2. `src/core/`：`transport.ts` `protocol.ts` `request-queue.ts` `store.ts` `router.ts` `lifecycle.ts` `caps.ts` `http.ts`，
   以及 `src/schema/settings.ts`（V1 全部可写键：键、类型、范围/枚举、单位、页面、caps 依赖、pending 清除方式 config/status:bt/catalog/ack）。
   严格按架构 §4：id 1..65535、超时表、五种结果、table 独立槽、批量中止、断线 unknown/cancelled、不重放、caps 两桶、status 组替换+断线清空、
   pending 清除、drafts 不被覆盖、op 独占、ui 切片 localStorage try/catch、factory 会话级。`core/` 不得引用 DOM 全局（lint 检查）。
3. `src/ui/dom.ts`（`h()` 元素构造、只用 textContent/属性，禁止 innerHTML/outerHTML/insertAdjacentHTML/document.write）、
   `src/i18n/{en,zh,index}.ts` 骨架（en 为键源，zh 全覆盖单测）、`src/styles/tokens.css`（按设计系统 §2 全部 token，Light/Dark/System：
   `:root` Light，`[data-theme=dark]` 与 `@media (prefers-color-scheme: dark){:root:not([data-theme=light])}` Dark）、
   `src/main.ts` 临时调试外壳：显示连接状态、hello 设备名、caps/config 键数、status 各组原始值（textContent），主题三态切换。
   P3 会替换此外壳；不要做页面 UI。
4. 测试：test-plan §1 单元与集成全部条目（syntax.test.ts 用 acorn ecmaVersion 2017 解析 `builds/web-dist/app.js`）；
   `playwright.config.ts` + `tests/e2e/smoke.spec.ts`（E-01：业务请求数、0 外部请求、0 控制台错误；服务端用
   `python3 tools/web_mock/web_mock.py --port <p> --index builds/web-dist/index.html.gz`）。若 P2b 尚未提供 `--index`，E2E 记 NOT_RUN，不要改 mock。
   `window.__rtkDebug` 仅在 `import.meta.env.MODE !== 'production'` 时存在，构建后断言产物不含该字符串。
5. 报告 `docs/reports/WV2-P2a-frontend-core.md`：文件清单、设计偏差及理由、gzip 体积、每条命令及 PASS/FAIL/NOT_RUN、遗留问题。

## 规则

- 注释用中文；新增函数英文 TSDoc。命名 lowerCamelCase / PascalCase / UPPER_SNAKE_CASE。禁止 `any`（外部输入用 `unknown` + decoder）。
- 不要 git commit / push。不要烧录。
- 最后一行写 `WV2-P2a FINISHED`。
