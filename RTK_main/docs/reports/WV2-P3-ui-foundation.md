# WV2-P3 WebUI 基础验收报告

任务基线 `ca1391884774869054859a2470665b0d735c48d9`。评审修复后生产 gzip **27,493 B**，通过本阶段的 32,768 B 门禁。首次加载 E-01 为 3 个业务请求，外部请求、404、浏览器错误和上行 WS 业务帧均为 0。

## 交付文件

以下源码路径相对于 `main/web/app/`。

| 文件 | 改动 |
| --- | --- |
| `index.html`、`src/main.ts` | 安全区视口配置，沿用首帧主题脚本，连接现有 HTTP、WS 与新界面 |
| `src/core/router.ts`、`src/core/store.ts` | 支持在开发环境注册额外路由、切换语言时重挂载当前页面、避免重复发布同一路由 |
| `src/ui/shell.ts`、`src/ui/preferences.ts`、`src/ui/receiver-status.ts` | 三档导航、页头、离线与独占操作锁定、节流播报、显示偏好、Fix 与 GGA 判定 |
| `src/ui/icons.ts` | 研究报告所列 20 个 Lucide SVG 的 DOM 工厂 |
| `src/ui/components/{shared,controls,display,feedback,navigation,overlays}.ts` | 设计系统组件、控件通用状态、计时与监听清理 |
| `src/pages/{overview,placeholder,gallery}.ts` | 只读概览、能力守卫下的占位页及 System 本地偏好、开发组件陈列页 |
| `src/i18n/{en,zh}.ts` | 生产和开发文案，中文键覆盖检查，原始设备字段照原值显示 |
| `src/styles/{tokens,base,layout,components,gallery}.css` | 语义 token、两套星座色、三档布局、窄表转换、响应式组件与开发样例排版 |
| `package.json`、`vite.config.ts`、`playwright.config.ts` | 独立陈列构建与 preview，复用既有 Chromium 路径及 `PW_CHROMIUM` 覆盖 |
| `scripts/{build-post,check-dist}.mjs` | P3 gzip 上限、生产包排除开发内容、两次独立构建比较与原有 V2 入库门禁 |
| `tests/unit/{shell,ui-components,syntax}.test.ts` | 真实页面挂载 50 次、组件行为、语言/图标校验、构建断言 |
| `tests/e2e/{smoke.spec,foundation.spec,scenario}.ts`、`tests/e2e/visual/foundation.spec.ts` | Chromium 端到端、原有 Python mock 场景、截图基线及视口审阅图 |
| `docs/reports/WV2-P3-ui-foundation.md` | 本报告 |

## 设计与契约

- 读数按连接、定位有效性与 Fix、HACC、差分链路、接收机异常排列。Fix 使用文字、浅底颜色和形状。阈值与读数来自已确认的 config 和 status 组，缺失时显示占位。HACC 达到 1,000 mm 时以 m 显示，保留两位小数。关键数字桌面和平板为 28 px，手机按设计系统为 24 px。
- System 提供三态主题、语言、卡片复位和 Factory 入口，均为本地交互。其余业务页提供占位。连接中、离线、会话终止及独占操作期间禁用设备控件，导航、主题、语言和卡片显示偏好仍可操作。现场告警和遥测数值保持可读，单一全局礼貌播报合并连接、Fix 和操作结果，每次播报至少间隔 5 秒。
- 生产界面沿用 V1 SVG 几何与 SingularXYZ 字标。Lucide 图标和 V1 Logo 均由 SVG DOM 构造。解压完整产物核对了 Lucide ISC 和 Feather MIT 的两份许可文本。
- `#/dev/components` 在 Vite 开发模式和显式 `--mode gallery` 构建可用。Chromium 的陈列用例通过 `vite preview` 加载独立构建，代理到本机原版 mock。生产构建断言 HTML、JS、CSS 缺少陈列路由、标题、专用样式及调试 API。
- 截图保留 mock 的首个状态快照，冻结后续状态帧，并在视觉用例中把模拟 uptime 归零。E-03、E-33 的状态与断线验证使用独立 mock 实例。升级与重启页头采用陈列页通过现有 store 操作切片驱动，未发起 OTA 或重启请求。

## 星座色

表为相对于各主题 `--c-surface` 的 WCAG 对比度。浅色 surface 为 `#FFFFFF`，深色为 `#1C2520`。

| Token | Light | 对比度 | Dark | 对比度 |
| --- | --- | ---: | --- | ---: |
| `--c-gps` | `#245E93` | 6.78:1 | `#75B5F5` | 7.25:1 |
| `--c-bds` | `#A13D58` | 6.32:1 | `#F28DAA` | 6.87:1 |
| `--c-glo` | `#287345` | 5.79:1 | `#79C694` | 7.73:1 |
| `--c-gal` | `#976017` | 5.25:1 | `#EAB566` | 8.47:1 |
| `--c-qzss` | `#7052A2` | 6.14:1 | `#C4A3F5` | 7.42:1 |
| `--c-sat-other` | `#596971` | 5.70:1 | `#A5B5BC` | 7.44:1 |

## 初次产物与验证

`builds/web-dist/index.html.gz` 解压为 **81,648 B**。P2a 评审后 gzip 为 **12,674 B**，P3 增加 **14,625 B**，距 P3 上限 **5,469 B**。两次构建的 HTML、JS、CSS、Logo 文件和 gzip 逐字节一致。日志见 `builds/WV2-P3/`。

以下 npm 命令从 `main/web/app/` 执行，其余命令从工程目录执行。

| 命令或检查 | 结果 | 证据 |
| --- | --- | --- |
| `npm run typecheck` | PASS | 严格 TS 及测试类型检查 |
| `npm run lint` | PASS | 源码限制与核心层 DOM 边界 |
| `npm run lint:css` | PASS | Safari 12 CSS 规则及语义色 |
| `npm run check:cycles` | PASS | 依赖方向与环检测 |
| `npm run check:contrast` | PASS | 两主题 78 组，最低 3.28:1，星座色最低 5.25:1 |
| `npm run check:fm` | PASS | 88 项 FM 具备页面归属及测试映射 |
| `npm run check:dist` | PASS | 两份独立生产构建及打包，5 个文件字节一致 |
| `npm run build`、`npm run build:gallery` | PASS | 生产 gzip 与独立陈列构建；打包调用现有 `pack.py` |
| `npm test`（默认沙箱） | FAIL | 86 项单元通过，8 项 WS 集成受本机回环监听 EPERM 限制 |
| `npm test`（本机回环权限） | PASS | 12 个文件 94 项全过，含 8 项真实 WS 集成 |
| `npm run e2e -- --update-snapshots --workers=3` | PASS | 修复首次运行的两处断言和进度动画截图不稳定后，31 项通过，生成视觉基线 |
| `PW_CHROMIUM=builds/web-artifacts/tools/chromium-extracted/chrome-linux/chrome npm run e2e` | PASS | 最终 31 项通过，含 E-01、E-03、E-26、E-27、E-30、E-33 外壳、E-34、8 视口及视觉比对 |
| `python3 -B` 核对本地 SVG、解压产物和 PNG 尺寸 | PASS | 20 份几何与源 SVG 一致，生产产物保留两份许可且无开发内容，16 张审阅图尺寸与文件名一致 |
| `git diff --check`、`git diff --exit-code HEAD -- main/web/ui tools/web_mock main/CMakeLists.txt`、`sha256sum --quiet -c docs/frozen.sha256` | PASS | 检查空白、写入范围及冻结文件 |
| `npm run build:ui`、mock 单独自检、固件构建/烧录、其他引擎、真机门户、HIL、30 分钟 soak | NOT_RUN | 本阶段验证前端源码、打包产物和 Chromium，固件入口切换及其余回归属于后续阶段 |

- `builds/web-artifacts/baseline/` 有 7 张 P3 基线，包含概览两主题与两视口、陈列两主题以及 360 px 中文概览。首次从空的基线目录运行时，使用上述 `--update-snapshots` 命令创建基线。
- `builds/web-artifacts/p3-screens/` 有 16 张概览截图，按 8 个指定视口、两种主题保存，供 Architect 审阅。

## 需 Architect 处理

视觉基线待 Architect 人工验收。P4 接入配置、OTA 和 Factory 业务后，需用真实操作流程重验全局反馈。WebKit、真机门户、固件资源和 HIL 本阶段未验证。未发现需要修改 mock 或冻结设计文档的事项。

## 评审修复

依据 `builds/web-artifacts/reviews/WV2-P3-review.md` 修复 1 项 FAIL 和 7 项 Minor。

| 评审项 | 修复与证据 |
| --- | --- |
| FAIL 控件禁用视觉 | `components.css` 只淡化可见控件容器一次，覆盖原生禁用下拉框的默认透明度，保留隐藏输入的透明度为 0。单个禁用分段项单独淡化，整组锁定时统一淡化一次。禁用的开关、复选框和分段项使用默认光标。两主题 Chromium 测试断言实际计算样式、原生禁用状态及解锁后的恢复。 |
| Minor 1 链路徽标 | `overview.ts` 的缺失、不支持、`off` 和 `idle` 显示中性短横。`power-fault` 与 `error`、`failed` 同归危险色，保留协议原文。单元测试覆盖状态更新。 |
| Minor 2 字重兼容 | `layout.css` 和 `components.css` 使用 Chrome 61 与 Firefox 60 支持的 600、700 字重。 |
| Minor 3 控件行为 | 单测断言 Switch 的 `role`、初值与 `aria-checked` 切换、pending 作用范围，以及原生分段组的角色、选择和选项禁用。Chromium 另用 Space 切换实际开关。 |
| Minor 4 移动整页基线 | 整页截图夹具将底栏放入文档末尾，并断言其位于主内容后方。16 张审阅图保留实际固定底栏。 |
| Minor 5 颜色门禁 | `lint-css.mjs` 将十六进制与颜色函数字面量限定在 `styles/tokens.css`。夹具覆盖合法 token 引用、注释及被拒绝的组件和布局颜色。 |
| Minor 6 保存与 Tooltip | SaveState 的五态各有形状，`update()` 复用容器和徽标，刷新部分成功的三组结果。Tooltip 使用绝对定位，横向约束在视口内。单测校验五态与旧结果清理，Chromium 触屏用例断言展开前后下方内容位置一致。 |
| Minor 7 Alert 与错误样例 | Alert 随五种语义换用对应图标，切换语义时复用文本节点。删除陈列页错误输入的重复提示，保留与输入关联的错误文案。单测逐一比对五类 Alert 的 SVG。 |
| Bluetooth 导航图标 | Sidebar 和 Drawer 共用新加入的 Lucide `bluetooth.svg` 几何。陈列页和图标单测更新为 21 项，打包产物保留 Lucide ISC 与 Feather MIT 两份许可。 |

复测 gzip 为 **27,493 B**，解压 **82,365 B**。比评审前增加 **194 B**，比 P2a 增加 **14,819 B**，距 P3 上限 **5,275 B**。

| 命令或检查 | 结果 | 证据 |
| --- | --- | --- |
| `npm run typecheck`、`npm run lint`、`npm run lint:css` | PASS | `builds/WV2-P3/review-static.log` |
| `npm run check:cycles`、`npm run check:contrast`、`npm run check:fm` | PASS | 依赖无环，78 对颜色和 88 项 FM 映射通过 |
| `npm run check:dist` | PASS | 两次独立构建的 5 个文件逐字节一致 |
| `npm test`（本机回环权限） | PASS | 12 个文件 100 项通过，含 8 项 WS 集成。见 `review-test.log`。 |
| `npm run e2e -- --update-snapshots --workers=3` | PASS | 33 项通过，刷新 7 张视觉基线和 16 张视口审阅图。陈列基线采用零颜色容差。见 `review-e2e-baseline.log`。 |
| `npm run e2e`（`PW_CHROMIUM` 指向工作区现有 Chromium） | PASS | 33 项通过，复比视觉基线。E-01 维持 3 个业务请求。见 `review-e2e.log`。 |
| 图标几何、许可证、PNG 尺寸和缓存检查 | PASS | 21 个几何与本地 Lucide 源文件一致，gzip 内含完整许可。7 张基线及 16 张审阅图在原目录，根目录无 `node_modules/.vite`。 |
| `git diff --check`、`git diff --exit-code HEAD -- main/web/ui tools/web_mock main/CMakeLists.txt`、`sha256sum --quiet -c docs/frozen.sha256` | PASS | 源码空白、V1 与 mock 边界、冻结文件校验通过。 |
| 旧版浏览器实测、真机门户和 HIL | NOT_RUN | 本轮使用现有 Chromium 和本机 mock。 |

WV2-P3 FIX FINISHED
