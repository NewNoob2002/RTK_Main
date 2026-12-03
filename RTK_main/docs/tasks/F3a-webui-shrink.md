# F3a — WebUI V2 构建体积精简（terser + zopfli，为 F3b 腾出 gzip 预算）

状态：**已批准待实施**（2026-12-03，Architect 起草）。分支 `feat/f3a-webui-shrink`，worktree `../RTK_Main-f3a`。
上游：
- [ADR-0026](../adr/ADR-0026-fence-store-multi-writer.md) §7（体积精简方案，2026-12-02 用户批准“先精简再扩页”）
- [WV2-webui-v2.md](WV2-webui-v2.md)（64 KiB = 65,536 B 硬上限、dev-time npm + 产物入库 + `pack.py` 纯标准库约定）
- [AGENTS.md](../../AGENTS.md)

下游：F3b（网页围栏页、报警档案编辑、`time.sync` 与 `ws-protocol.md` §10 扩展）。

---

## 1. 目标

当前 `main/web/ui/` 经 `tools/web_mock/pack.py` 打包后 gzip 体积为 **64,013 B / 65,536 B**（仅余 1,523 B），无法直接容纳 F3b 围栏与报警档案页面。
本卡仅做**零运行时成本的构建期体积精简**（不改页面 UI/交互功能、不改 WS 协议、不改任何 C/C++ 固件源码），目标将 `index.html.gz` 降至 **≤ 60,000 B**（预计 ~58.5–59.5 KB，腾出 ≥ 4.0 KB 空间），同时保持：
- 固件构建（`idf.py build`）完全不依赖 Node.js 或第三方 Python 包；
- 构建产物 100% 字节级可复现（`npm run check:dist` 通过）；
- 所有既有 WebUI 单元测试、集成测试与 Playwright E2E 零回归。

---

## 2. 授权与边界

- **显式授权 dev-time 依赖安装**：允许在 `RTK_main/main/web/app/` 中运行 `npm install -D` 安装 `terser` 与 zopfli 压缩依赖（例如 `@gfx/zopfli`、`node-zopfli` 或纯 JS/WASM zopfli 实现；优先选无需脆弱原生编译或本机可直接稳定安装的包，须写入 `package.json` `devDependencies` 与 `package-lock.json`）。
- **允许修改的文件范围**：
  - `RTK_main/main/web/app/{package.json,package-lock.json,vite.config.ts}`
  - `RTK_main/main/web/app/scripts/{build-post.mjs,check-dist.mjs}`（及必要测试脚本）
  - `RTK_main/main/web/ui/{index.html,app.css,app.js,index.html.gz}`（由 `npm run build:ui` 生成入库）
  - `RTK_main/tools/web_mock/pack.py`（仅用 Python 标准库！）
  - `RTK_main/main/CMakeLists.txt`（仅更新 `web_ui_gz` 的 `DEPENDS` 以纳入 `index.html.gz`）
  - `RTK_main/docs/reports/F3a-webui-shrink.md`（交付报告）
- **禁止修改**：
  - 任何 C/C++ 源码（`components/**`、`main/modules/**`、`main/app/**`、`main/board/**`、`main/data/**`）；
  - 任何冻结文件（`AGENTS.md`、`docs/**` 除 `docs/reports/`、`sdkconfig.defaults` 等，`sha256sum -c docs/frozen.sha256` 必须 100% OK）；
  - 不得破坏 `main/web/app` 的 ES2017 目标兼容性（`acorn` `ecmaVersion: 2017` 校验继续保留）。
- **严格禁止**：`idf.py flash`、`monitor`、访问串口、`git commit/push`。

---

## 3. 技术要求

### 3.1 Terser JS 压缩（`main/web/app/vite.config.ts`）

- 将生产构建压缩器切换为 `minify: "terser"`，配置 `terserOptions`（如 `compress: { passes: 3, ... }`、`format: { ascii_only: true, comments: false }`），保留 `acorn` `ecmaVersion: 2017` 语法检查与 license 头注入逻辑（`build-post.mjs` 统一注入 `/*! GENERATED ... */` 与 `icon-licenses.txt`）。
- 验证 gallery 构建（`npm run build:gallery`）与开发检查标记断言（禁 `__rtkDebug` / `.gallery-` 混入生产包）全部继续有效。

### 3.2 Zopfli 离线压缩与 `pack.py` 逐字节校验（ADR-0026 §7）

1. **`main/web/app/scripts/build-post.mjs`**：
   - 先按既有流程产出 `index.html`、`app.css`、`app.js` 并拷贝 `logo.png`，调用 `pack.py --out-html`（或先由 `pack.py` 生成标准内联 `raw` HTML）；
   - 对 `raw` HTML 用 zopfli 生成标准 RFC 1952 gzip（固定确定性头字段，确保两次独立构建逐字节完全一致！），写入 `builds/web-dist/index.html.gz`（check 模式写 `builds/web-dist-check/index.html.gz`）；
   - 校验最终 `index.html.gz` 体积 `<= 65536` B，并同时用 `gzip.decompress`（或 Node `zlib.gunzipSync`）验证解压内容与 `raw` HTML 逐字节一致；
   - `build-post.mjs --copy-ui`（即 `npm run build:ui`）将 `index.html`、`app.css`、`app.js` 与 **`index.html.gz`** 一并复制到 `main/web/ui/`。
2. **`tools/web_mock/pack.py`（纯 Python 标准库）**：
   - 先调用 `pack_ui(args.ui_dir)` 生成规范内联 `raw` UTF-8 HTML；
   - 若 `args.ui_dir / "index.html.gz"` 存在且输出路径与它不是同一文件（或处理 `--no-precompressed` 选项供 `build-post.mjs` 生成 raw）：
     - 读取预压缩 `pre_gz`，用标准库 `gzip.decompress(pre_gz)` 解压并与 `raw` **逐字节比较**；
     - 若**完全一致**且 `len(pre_gz) <= MAX_GZIP_BYTES`，直接采用 `pre_gz` 写出并在 stdout 标明 `source=precompressed`；
     - 若**不一致**或损坏，向 stderr 打印明确警告（说明已回退），回退使用 `gzip.compress(raw, compresslevel=9, mtime=0)`（确保手改 `ui/` 或忘记跑 `build:ui` 时绝不会静默打包过期 HTML！）。
   - 同时保留 `--out-html` 供 `build-post.mjs` 获取规范 `raw` HTML，避免 HTML 内联逻辑在 JS 和 Python 重复实现。
3. **`main/web/app/scripts/check-dist.mjs`**：
   - 独立构建两次，逐字节校验 `index.html`、`app.css`、`app.js`、`index.html.gz`、`logo.png` 五项一致，且与 `main/web/ui/` 已入库文件（含 `index.html.gz`）逐字节一致！
4. **`main/CMakeLists.txt`**：
   - 在 `add_custom_command(OUTPUT "${web_ui_gz}" ...)` 的 `DEPENDS` 中加入 `"${web_ui_dir}/index.html.gz"`，确保 `index.html.gz` 更新时 CMake 自动重新运行 `pack.py` 并更新嵌入镜像。

---

## 4. 验收标准

1. **体积达标**：
   - 基线：`64,013 B`（97.7% / 65,536 B）。
   - 本卡验收：`main/web/ui/index.html.gz` **≤ 60,000 B**（目标 ~58.5–59.5 KB，净省 ≥ 4,000 B），报告分项给出仅 terser 与 terser + zopfli 对比数据。
2. **回退安全测试**：
   - 验证 `pack.py` 在预压缩 `index.html.gz` 与 `raw` 一致时命中 `precompressed`；
   - 验证修改 `app.js` 后 `pack.py` 检测到不一致、打印 stderr 警告并正确回退到 stdlib `gzip -9`（可加 Python 自测或脚本校验命令并在报告贴结果）。
3. **WebUI 全门禁 PASS**（在 `RTK_main/main/web/app`）：
   - `npm run build:ui`
   - `npm run typecheck`
   - `npm run lint`
   - `npm run lint:css`
   - `npm run check:cycles`
   - `npm run check:contrast`
   - `npm run check:dist`（两次独立构建 + 入库产物 5/5 逐字节一致）
   - `npm run check:fm`
   - `npm test`（Vitest 全过）
   - `npm run e2e`（Playwright 真实浏览器全过；如本机缺浏览器则记明原因，优先确认复用已装 Chrome/Playwright）
4. **固件与仓库门禁 PASS**：
   - `idf.py -B builds/f3a build`（0 warning；确认日志打印 `pack.py` 命中 `precompressed` 与新 gzip 字节数）；
   - `python3 -I tools/g7b_check/g7b_check.py --build builds/f3a`（PASS）；
   - `sha256sum -c docs/frozen.sha256`（全部 OK）。
5. **交付报告**：撰写 `RTK_main/docs/reports/F3a-webui-shrink.md`（改动文件、体积对比表、逐项门禁命令及结果、包依赖清单与可复现验证）。不执行 `git commit/push`。
