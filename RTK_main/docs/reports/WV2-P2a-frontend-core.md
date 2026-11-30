# WV2-P2a 前端工程与核心层验收报告

## 交付

| 路径（相对 `main/web/app/`） | 内容 |
| --- | --- |
| `package.json` | 在既有依赖上配置 12 个 npm scripts |
| `tsconfig.json`、`tsconfig.test.json`、`vite.config.ts`、`index.html` | 严格 TypeScript、浏览器与测试类型隔离、Vite 构建和开发代理、首帧主题 |
| `scripts/build-post.mjs`、`scripts/icon-licenses.txt`、`scripts/paths.mjs` | 固定入口名和经典脚本、生成标记、Lucide ISC 与 Feather MIT 原文、调用固件使用的 Python 打包器 |
| `scripts/{lint,lint-css,check-cycles,check-contrast,check-dist,check-fm}.mjs` | 源码、CSS、依赖、对比度、产物、功能矩阵门禁 |
| `src/core/{transport,protocol,request-queue,store,router,lifecycle,caps,http}.ts` | 单连接及重连、有界解码、普通请求与源表槽、状态切片、路由守卫及卸载、XHR 超时 |
| `src/schema/settings.ts` | V1 可写键、动态输出目录、取值域、单位、归属页及 pending 清理方式 |
| `src/main.ts`、`src/ui/dom.ts`、`src/i18n/{en,zh,index}.ts`、`src/styles/{tokens,base}.css` | 临时调试壳、纯文本 DOM、双语骨架、三态主题 |
| `src/charts/{ring-buffer,geo,skyplot}.ts`、`src/services/{ota-header,output-presets}.ts` | 测试计划 §1 要求的纯函数与定长缓冲，供后续页面复用 |
| `tests/unit/`、`tests/integration/session.test.ts`、`tests/fixtures/manual-clock.ts` | 单元、有实际 Node WS 连接的集成测试、可控计时 |
| `playwright.config.ts`、`tests/e2e/smoke.spec.ts` | 从 Python mock 加载 gzip 产物并验收 E-01 |
| `builds/web-dist/`、`builds/web-dist-check/`、`builds/WV2-P2a/` | 生产产物、复现性比较产物、验证证据 |

## 规格取舍

- 按当前 V1 页面和固件线格式处理动态 GNSS 目录。目录随 ACK 返回，周期字典和配置字段用毫秒，目录设置通过字符串发送秒值，恢复默认用 `default`。输出写入因断线而结果未知时，新会话收到 config 后只发一次只读目录请求。
- 浏览器和 Node 工具使用独立的 TypeScript 配置，避免 Node 类型间接把新版 JS API 引入浏览器类型检查。运行时兼容性使用指定的 Vite 目标和 Acorn ES2017 检查。
- 星座 token 先引用已有且通过对比度检查的语义色，独立星座配色按设计系统留待 P3。定位及卫星遥测的生产订阅和状态接入等 P5a 协议定稿。
- Playwright 默认使用工作区内解包的 Chromium 131.0.6778.33。按 Architect 通知，`PW_CHROMIUM` 可以覆盖路径，且相对值从工程根解析。

## 产物

`builds/web-dist/index.html.gz` 评审修复后为 **12,674 B**（初次验收 12,579 B）。内联后原始 HTML 为 **33,625 B**，gzip 占 65,536 B 硬限的 19.3%，低于 49,152 B 目标。压缩页内联 JS 和 CSS，`logo.png` 供打包器读取。页面没有 PNG 引用。连续两次构建的五个输出 SHA-256 一致。

## 初次验收命令与结果

以下命令从 `RTK_main/` 执行。日志位于 `builds/WV2-P2a/`。

| 命令 | 结果 | 证据 |
| --- | --- | --- |
| `npm --prefix main/web/app run build` | PASS | Vite 产出固定名 IIFE 和 CSS，Python 打包器报告 gzip 12,579 B |
| `npm --prefix main/web/app run typecheck` | PASS | 浏览器源代码、配置和测试均通过 |
| `main/web/app/node_modules/.bin/tsc --project main/web/app/tsconfig.json --listFilesOnly` | PASS | 浏览器类型清单中没有 Node 类型或 ES2018+ 库 |
| `npm --prefix main/web/app run lint` | PASS | 核心层 DOM 边界、HTML 注入和运行时 API 禁用项通过 |
| `npm --prefix main/web/app run lint:css` | PASS | Safari 12 CSS 兼容项及语义色检查通过 |
| `npm --prefix main/web/app run check:cycles` | PASS | 源码依赖方向及无环检查通过 |
| `npm --prefix main/web/app run check:contrast` | PASS | 两个主题共 78 个组合通过，最低 3.28:1，属非文本组合 |
| `npm --prefix main/web/app run check:fm` | PASS | 88 项均有架构归属及测试计划映射 |
| `npm --prefix main/web/app test`（默认沙箱） | FAIL | 首次运行单元测试通过，Node WS 监听本机回环端口被沙箱以 EPERM 拒绝 |
| `npm --prefix main/web/app test`（本地回环权限） | PASS | 8 个测试文件，35 条单元测试与 8 条 WS 集成测试通过 |
| `npm --prefix main/web/app run e2e`（默认浏览器路径，本地回环权限） | PASS | E-01 从 `web_mock.py --index` 读 gzip。3 个业务请求，0 外部请求、0 个 404、0 个控制台错误、0 个页面异常 |
| `PW_CHROMIUM=builds/web-artifacts/tools/chromium-extracted/chrome-linux/chrome npm --prefix main/web/app run e2e`（本地回环权限） | PASS | 相对工程根的浏览器覆盖路径可用，E-01 通过 |
| `python3 -B builds/WV2-P2a/dev-smoke.py`（本地回环权限） | PASS | 启动 `npm --prefix main/web/app run dev -- --port 5175 --strictPort` 和本机 mock，验证 HMR 入口、`/ota/info` 代理、`/ws` 代理收到 hello |
| `sha256sum -c builds/WV2-P2a/dist.sha256` | PASS | 重建后的 HTML、CSS、JS、Logo 和 gzip 逐字节一致 |
| `RTK_WEB_DIST_CHECK=1 node node_modules/vite/bin/vite.js build --configLoader runner`、`node scripts/build-post.mjs --check`（在 `main/web/app/` 执行），随后 `cmp` | PASS | 独立目录中的四个资产与生产目录逐字节一致 |
| `npm --prefix main/web/app run check:dist` | PASS | 按卡检测到 V1 资产，打印 SKIP 并退出 0。对入库 V2 资产的比较留待 P4 |
| `sha256sum -c docs/frozen.sha256` | PASS | 161 项通过 |
| `git diff --exit-code HEAD -- main/web/ui`、`git diff --check` | PASS | V1 页面与 HEAD 相同。工作区中的 C++、CMake 和 mock 改动属于并行的 P2b |
| `npm --prefix main/web/app run build:ui` | NOT_RUN | P4 切换命令 |
| 固件全量门禁、真机 HIL、WebKit 和完整页面回归 | NOT_RUN | 本卡验收范围为前端基础层、Node 集成与 Chromium E-01 |

Node v26 运行 Playwright 时有 `module.register()` 弃用提示和颜色环境变量提示。E-01 的浏览器控制台错误计数为零。

## 评审修复

| 评审项 | 修复及回归证据 |
| --- | --- |
| #1 FAIL，预设误关闭报文 | 正的期望周期只在正周期选项里取不大于期望值的最大项。期望为 0 时只选目录实际允许的 Off。`helpers.test.ts` 的含 Off 掩码用例覆盖正周期过小、明确关闭以及设备不允许关闭。 |
| #2 蜂窝与 NTRIP 字符 | 按 `Registry.cpp:1108–1120` 分开校验。蜂窝 APN、用户和密码拒绝双引号、反斜杠，NTRIP 主机只接受字母、数字、点和连字符，NTRIP 用户拒绝冒号。`settings.test.ts` 验证同一字符在不同键上的差异。 |
| #3 Safari 12 焦点回退 | CSS 门禁拒绝包含 `:focus-visible` 的逗号选择器列表。门禁回归验证已有独立 `:focus` 时仍会拒绝混写，属性值中的引号内逗号仍合法。 |
| #4 config 的 pending | 只有收到成功 ACK 的 pending 才会被 config 清除。`store.test.ts` 覆盖同键第二次写入未被前一次迟到的 config 清掉。 |
| #5 白名单的 pending | ACK 和状态更新共用白名单目标判断。当前状态已满足增删目标时，成功 ACK 立即清除 pending。回归覆盖早到 status、幂等增删及 ACK 后才收到目标状态。 |
| #6 两处静态门禁 | TS lint 检查模板字面量成员键和模板各片段内的颜色。依赖门禁要求 `charts → core/store` 使用显式 `import type`。回归覆盖同一文件中混用类型导入与运行时导入、动态导入和转导出。 |
| #7 设置表单测 | 新增 `tests/unit/settings.test.ts`，覆盖 30 个登记键、动态目录键、类型、范围、字符集、`clearBy` 和 `settingError()` 的能力边界。 |
| #8 注释语言 | 将俄文注释改为中文，增加前端源码与脚本的注释扫描回归。全仓源码 `rg --pcre2` 扫描仅命中 7 处既有单位符号 `Ω`、`µ`。 |

### 本轮复测

| 命令（在工程根执行，除非另注） | 结果 | 证据 |
| --- | --- | --- |
| `npm --prefix main/web/app run typecheck`、`lint`、`lint:css` | PASS | `builds/WV2-P2a/review-static.log` |
| `npm --prefix main/web/app run check:cycles`、`check:contrast`、`check:fm`、`check:dist` | PASS | 78 组对比度和 88 项 FM 映射通过。V1 的 `check:dist` 按卡返回 SKIP。 |
| `node node_modules/vitest/vitest.mjs run --configLoader runner tests/unit/`（在 `main/web/app/` 执行） | PASS | 构建结束后串行复跑，76 项单元测试通过。额外的一次并行复跑曾读到 Vite 尚未后处理的产物，导致两项语法产物断言失败。 |
| `npm --prefix main/web/app test`（本机回环权限） | PASS | 10 个测试文件，76 项单元与 8 项集成测试通过。证据见 `review-test.log`。 |
| `npm --prefix main/web/app run e2e`（本机回环权限） | PASS | Chromium E-01 通过，记录到 3 个业务请求，外部请求、404 和浏览器错误均为 0。证据见 `review-e2e.log`。 |
| 连续两次 `npm --prefix main/web/app run build`，第二次后执行 `sha256sum -c builds/WV2-P2a/review-dist.sha256` | PASS | HTML、CSS、JS、Logo 和 gzip 字节一致。 |
| `git ls-files`、`rg --files` 与 `rg --pcre2` 扫描源码注释 | PASS | `builds/WV2-P2a/review-comment-scan.log` |
| `sha256sum -c docs/frozen.sha256`，`git diff --exit-code HEAD -- main/web/ui`，`git diff --check` | PASS | 161 项冻结校验通过，V1 页面与 HEAD 一致。 |

WV2-P2a FIX FINISHED
