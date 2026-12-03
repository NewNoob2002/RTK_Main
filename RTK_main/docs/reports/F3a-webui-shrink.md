# F3a — WebUI V2 构建体积精简交付报告

分支 `feat/f3a-webui-shrink`（worktree `RTK_Main-f3a`）。任务卡 `docs/tasks/F3a-webui-shrink.md`，依据 ADR-0026 §7。
未执行 `git commit/push`、flash、monitor 或任何串口操作；未改任何 C/C++ 源码与冻结文件。

## 1. 结论

`main/web/ui/index.html.gz`：**64,013 B → 59,872 B（−4,141 B，−6.5%）**，≤ 60,000 B 验收线，距 65,536 B 硬上限余 5,664 B（原 1,523 B）。
页面 UI、交互、WS 协议均未改动；仅构建链变化，固件构建仍不依赖 Node.js 或第三方 Python 包。

## 2. 体积对比

| 阶段 | raw HTML | gzip | 相对基线 |
| --- | --- | --- | --- |
| 基线（esbuild 压缩 + stdlib `gzip -9`） | 201,256 B | 64,013 B | — |
| 仅 terser（`passes=3`）+ stdlib `gzip -9` | 200,899 B | 62,745 B | −1,268 B |
| terser + zopfli（入库，`numiterations=100`） | 200,899 B | **59,872 B** | **−4,141 B** |

- zopfli 单项收益 −2,873 B（与 ADR-0026 §7 试算 −2.8 KB 一致）；terser 单项 −1,268 B，低于试算的 −1.9 KB（试算基线可能不同），合计 −4.1 KB，低于 ADR 预计的 −4.7 KB，但满足 ≤ 60,000 B。
- 调参实测（均基于同一 raw HTML）：zopfli 迭代数 15/100/300 → 59,899/59,872/59,861 B，100 之后收益可忽略，取 100（约 2.8 s）；`blocksplittingmax` 5 → 60,223 B，15 与 30 相同。
- terser 额外选项实测：`pure_getters`+`unsafe_*` 仅 −36 B，`passes=5` 反而 +253 B，`toplevel/mangle.toplevel/hoist_funs` +494 B。均不采用，保持 `passes=3` 的安全配置。
- 距 ≥ 4.0 KB 腾出目标：实得 4,141 B；任务卡预估的 58.5–59.5 KB 未达到，实际 58.5 KiB（59,872 B）。

## 3. 改动文件

| 文件 | 改动 |
| --- | --- |
| `main/web/app/package.json`、`package-lock.json` | devDependencies 新增 `terser` 5.51.4、`@gfx/zopfli` 1.0.15（精确版本）；锁文件新增 11 个包（见 §6） |
| `main/web/app/vite.config.ts` | `minify: "terser"`、`cssMinify: "esbuild"`、`terserOptions {ecma:2017, compress:{passes:3}, format:{ascii_only:true, comments:false}}` |
| `main/web/app/scripts/build-post.mjs` | 用 `pack.py --no-precompressed --out-html` 取规范内联 HTML；zopfli 生成确定性 gzip，`gunzipSync` 回环校验、≤ 65,536 B 校验后写入 `builds/web-dist[-check]/index.html.gz`；`--copy-ui` 一并拷贝 `index.html.gz` |
| `main/web/app/scripts/check-dist.mjs` | 5 项（`index.html`、`app.css`、`app.js`、`index.html.gz`、`logo.png`）两次独立构建逐字节一致，且均与 `main/web/ui/` 入库文件一致 |
| `tools/web_mock/pack.py` | 仅标准库；新增 `choose_gzip()` 与 `--no-precompressed`；见 §4 |
| `main/CMakeLists.txt` | `web_ui_gz` 的 `DEPENDS` 加入 `${web_ui_dir}/index.html.gz` |
| `main/web/ui/app.js`（重新生成）、`main/web/ui/index.html.gz`（新增入库） | 由 `npm run build:ui` 生成 |

`main/web/ui/index.html`、`app.css`、`logo.png` 字节不变。

## 4. 设计要点

- **确定性**：`@gfx/zopfli` 为纯 WASM 实现，无原生编译；zopfli 的 gzip 头 `1f8b 0800 00000000 0203`（mtime=0，XFL=2，OS=3）固定，同输入同参数逐字节一致，`check:dist` 两次独立构建验证。
- **单一 HTML 内联实现**：JS 侧不重复 `pack.py` 的内联逻辑，由 `build-post.mjs` 调用 `pack.py --out-html` 获取规范 HTML。`--no-precompressed` 避免读到上一次构建遗留在 `builds/web-dist-check`（`emptyOutDir:false`）里的旧 gz。
- **`pack.py` 防过期**：先打包规范 HTML，再 `gzip.decompress` 预压缩件并逐字节比较；一致且 ≤ 64 KiB 才采用（stdout `source=precompressed`）。不一致、损坏、超限均向 stderr 打印 WARNING 并回退 `gzip.compress(raw, 9, mtime=0)`；文件缺失时静默使用标准库（stdout 标明 `source=stdlib (no precompressed)`）。
- **ES2017**：`build-post.mjs` 的 `acorn` `ecmaVersion: 2017` 校验与开发入口标记断言保持不变并通过；terser `ecma:2017`、`ascii_only:true` 保持内嵌词典 Unicode 转义，输出无非 ASCII 字节。

## 5. 门禁结果

执行目录 `RTK_main/main/web/app`（WebUI）或 `RTK_main`（固件、仓库）。

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 生成入库产物 | `npm run build:ui` | PASS（raw=200,899 B；stdlib 62,745 B；zopfli 59,872 B） |
| 类型检查 | `npm run typecheck` | PASS |
| lint | `npm run lint` | PASS |
| CSS lint | `npm run lint:css` | PASS |
| 依赖环 | `npm run check:cycles` | PASS |
| 对比度 | `npm run check:contrast` | PASS（124 对，最小 3.28） |
| FM 覆盖 | `npm run check:fm` | PASS（88 项） |
| 可复现 | `npm run check:dist` | PASS：5 项两次独立构建 + `main/web/ui/` 逐字节一致 |
| 单元/集成 | `npm test` | PASS：18 文件 / 163 用例 |
| E2E | `PW_CHROMIUM=…/chrome npm run e2e` | PASS：115 用例（见下注） |
| 固件构建 | `idf.py -B builds/f3a build`（`IDF_PATH=~/esp/esp-idf`，IDF v6.1） | PASS；编译 0 `warning:`；日志 `Packing and gzipping web UI` → `raw=200899 B, gzip=59872 B / 65536 B (91.4%), source=precompressed`；镜像 1,638,876 B |
| 依赖触发 | `touch main/web/ui/index.html.gz` 后再次 `idf.py build` | PASS：`pack.py` 重新执行（DEPENDS 生效） |
| 堆白名单 | `python3 -I tools/g7b_check/g7b_check.py --build builds/f3a` | PASS（`G7b PASS`） |
| 冻结输入 | `sha256sum -c docs/frozen.sha256` | PASS：全部 OK，0 项非 OK |

注：
- **E2E 浏览器**：本 worktree 的 `builds/web-artifacts/tools/chromium-extracted` 不存在（`builds/` 被 gitignore，各 worktree 独立）。首次 `npm run e2e` 因 `browserType.launch: executable doesn't exist` 全部失败，属环境问题而非回归。处理：只读复用主检出 `RTK_Main/RTK_main/builds/web-artifacts/tools/chromium-extracted/chrome-linux/chrome`（经 `PW_CHROMIUM` 绝对路径），并把主检出的 `builds/web-artifacts/baseline`（25 张视觉基线）复制到本 worktree 的 `builds/`（已忽略，不入库）。视觉截图比对对象即为新 terser+zopfli 产物对应页面，全部通过，表明压缩未改变渲染。
- **CMake 告警**：构建日志含 IDF `component_validation.cmake` 对 `wpa_supplicant` 的 CMake Warning，属 IDF 自身，与本卡改动无关；编译阶段 `warning:` 为 0。
- 未单独跑 `CONFIG_RTK_TRACE_ENABLE=n` 第二份构建与 host 测试：本卡不改任何 C/C++ 与 CMake 构建逻辑（仅 `DEPENDS` 一行），属 `NOT_RUN`。
- 未跑 `tools/doc_check`：无 C/C++ 函数改动，`NOT_RUN`。

### `pack.py` 命中与回退测试

在仓库外的临时副本上执行（原 `main/web/ui/` 未改动），均 `rc=0`：

```sh
python3 -I tools/web_mock/pack.py --ui-dir <ui> --out <out>
```

| 场景 | 结果 |
| --- | --- |
| 1. 入库 gz 与规范 HTML 一致 | `raw=200899 B, gzip=59872 B … source=precompressed`；输出与 `main/web/ui/index.html.gz` `cmp` 一致 |
| 2. 副本 `app.js` 末尾追加 `/*x*/` | stderr `WARNING: …/index.html.gz does not match the packed HTML (precompressed 200899 B vs packed 200905 B); stale ui/ files? Falling back to stdlib gzip -9. Re-run npm run build:ui…`；`gzip=62751 B … source=stdlib (fallback)`，输出是合法 gzip（mtime=0） |
| 3. 预压缩件被截断为 1000 B | stderr `WARNING: … is not a valid gzip stream (Compressed file ended before the end-of-stream marker was reached); falling back…`；`gzip=62745 B … source=stdlib (fallback)` |
| 4. 无 `index.html.gz` | `source=stdlib (no precompressed)`，62,745 B |
| 5. `--no-precompressed` | `source=stdlib (precompressed ignored)`，62,745 B |
| 6. `--out` 与预压缩件为同一文件 | 先读后写，`source=precompressed`，文件不变 |

## 6. 新增依赖清单（dev-time，不进固件）

直接依赖（`package.json`，精确版本）：`terser` 5.51.4（BSD-2-Clause）、`@gfx/zopfli` 1.0.15（Apache-2.0，WASM，唯一运行时依赖 `base64-js` 1.5.1）。
间接依赖（锁文件新增）：`@jridgewell/gen-mapping` 0.3.13、`@jridgewell/resolve-uri` 3.1.3（resolve）、`@jridgewell/source-map` 0.3.11、`@jridgewell/trace-mapping` 0.3.31、`buffer-from` 1.1.2、`commander` 2.20.3、`source-map` 0.6.1、`source-map-support` 0.5.21，共 9 个间接包，加两个直接依赖，锁文件共新增 11 个包（+133 行）。

> `npm install` 提示 `esbuild@0.25.12` 的 postinstall 未被 `allowScripts` 覆盖；该包为既有依赖，本卡未改动，构建与测试均正常。

## 7. 可复现验证

```sh
cd RTK_main/main/web/app
npm ci
npm run build:ui        # 重新生成 ../ui/{index.html,app.css,app.js,index.html.gz}
git status --short ../ui  # 此时应与入库内容无差异
npm run check:dist      # PASS: 5 assets … match byte for byte
```

浏览器未装时运行 E2E：`PW_CHROMIUM=<chrome 绝对路径> npm run e2e`，并确保 `builds/web-artifacts/baseline` 存在。

## 8. 与契约的偏离 / 未解决问题

- 体积未到任务卡估计区间的下沿（预计 58.5–59.5 KB，实得 59,872 B ≈ 58.5 KiB），但满足硬性验收 ≤ 60,000 B；距 60,000 B 验收线仅余 128 B。F3b 若新增超过约 5.6 KB gzip 将触及 65,536 B 上限，ADR-0026 §7 的预案是提至 73,728 B 并写入报告。
- 任务卡 §3.2 描述 `--no-precompressed` 为“可选项”，实现为必选路径（`build-post.mjs` 依赖它）。
- AGENTS.md §6 禁止联网安装；本次按任务卡 §2 的显式授权运行 `npm ci` 与 `npm install -D --save-exact terser @gfx/zopfli`，未使用 `pip`/`idf.py add-dependency`。
- 任务卡写 `IDF_PATH=~/esp/esp-idf`，与 AGENTS.md §5 的 `~/esp/esp-idf-v6.1` 不同；本机仅存在前者，已按任务卡使用。
- 视觉基线与 Chromium 复用主检出资源（只读使用），未改动主检出。
