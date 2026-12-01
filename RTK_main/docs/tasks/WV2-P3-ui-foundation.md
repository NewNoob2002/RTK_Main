# WV2-P3 — UI 基础：外壳、组件、主题、i18n、响应式、Overview

先读 `AGENTS.md`、`docs/tasks/WV2-webui-v2.md`、`docs/web/v2-architecture.md`（§3 目录、§4.5 路由、§5 信息架构）、
`docs/web/v2-design-system.md`（本卡的视觉与组件规格，冲突时以它为准）、`docs/web/v2-test-plan.md`、
`docs/reports/WV2-P2a-frontend-core.md`（现有核心层）、`docs/reports/WV2-P0a-research.md`（图标清单与署名）、
`main/web/ui/{index.html,app.css,app.js}`（V1 行为与 Logo 参考）。

依赖已装好，**不得** `npm install`/新增依赖/联网。Chromium 用 `playwright.config.ts` 现有配置（`PW_CHROMIUM` 覆盖）。

## 写入范围

只写 `main/web/app/**`（除 `node_modules/`）、`docs/reports/WV2-P3-*.md`、`builds/**`。
**不得**写 `main/web/ui/`（V1 仍是固件页面，P4 才切换）、`tools/web_mock/`、任何 C++/CMake、`docs/web/`。
需要改 mock 或设计文档就停下，在报告“需 Architect 处理”一节写清楚。

## 交付

1. **样式**：`styles/layout.css`、`styles/components.css`，全部引用 tokens；补齐设计系统 §2.2 星座色（Light/Dark 各一套，
   对 surface ≥ 3:1，纳入 `check:contrast`，取值写进 tokens.css 注释）。遵守 §8 CSS 兼容（`lint:css` 必须通过）。
2. **图标** `ui/icons.ts`：只含研究报告 §“图标清单”的 20 个，几何从 `builds/web-research/lucide/icons/<name>.svg` 取
   （去空白，`stroke="currentColor"`，`aria-hidden="true"`），用 `createElementNS` 构造，不用 innerHTML。
   确认构建产物保留 Lucide ISC + Feather MIT 声明。
3. **组件** `ui/components/*.ts`：设计系统 §4 全表（Button、Input、Select、Stepper（700 ms 合并）、Switch、Checkbox、
   SegmentedControl、Tabs、Card（可折叠，记忆存 ui 切片，FM-86）、Table（<640 px 转卡片列表）、Badge、Tooltip、Toast（≤3，FIFO，
   错误 4.5 s / 成功 3 s）、Alert、Dialog（焦点陷阱、Esc、默认焦点“取消”、关闭后焦点回到触发元素）、Progress（含不确定态）、
   SaveState 五态、EmptyState/Loading/Error/Offline、Drawer、BottomTabs、Sidebar）。统一返回 `{el, update?, destroy?}`；
   `destroy` 释放监听与定时器。控件 disabled/readonly/pending 状态视觉一致。
4. **外壳** `ui/shell.ts` + `main.ts` 改造（替换 P2a 调试外壳）：
   - 架构 §5 的三档布局：≥1024 侧栏（分组 监控/配置/维护）+ Header；640–1023 图标栏（带 tooltip/aria-label）；<640 紧凑 Header +
     底部 Tab（Overview / GNSS / Output / More）+ Drawer。任何视口无横向滚动。
   - Header：连接状态（含 `Upgrading`/`Rebooting`，FM-01/84）、Fix Badge（FM-10，文字 + 颜色 + 形状）、卫星数、设备名、`GGA held`、主题切换。
   - 路由：全部页面按 §5 注册并带 caps 守卫；Factory 为 `system/factory`，不进侧栏。切页释放订阅、焦点到 `<h1>`、同步 `document.title`。
   - 离线（`conn` ≠ online）整页只读 + 顶部 Alert；`aria-live="polite"` 区域只播报连接/Fix 变化/操作结果，节流 ≥5 s。
   - 主题三态（Header 菜单 + 后续 System 页复用同一控件）；`index.html` `<head>` 内联首帧主题脚本（try/catch）；storage 不可用时正常降级。
   - 语言 en/zh 切换（`rtk.lang`，try/catch；首次按 `navigator.language`）。全部新文案进 `i18n/en.ts`，`zh.ts` 全覆盖。
5. **页面**：
   - **Overview 完整实现**（只读，§5 表 Overview 行全部 FM）。视觉优先级：连接 → 定位有效 → 是否 FIXED → HACC → 差分链路（4G/NTRIP/GGA Gate）→ 设备异常。
     关键数值 28 px tabular-nums；缺失字段显示 `Unavailable`/`--`，不显示 0；HACC ≥1000 mm 用 m。
   - 其余页面：页面骨架（`<h1>` + 一句说明 + EmptyState “将在后续阶段提供”），P4 替换。不做任何会发请求的控件。
   - 开发专用组件陈列页 `#/dev/components`：仅 `import.meta.env.DEV` 时注册，生产产物不得包含（构建后断言字符串不存在）；
     陈列所有组件的所有状态，供视觉回归与键盘测试。视觉测试改用 `vite preview` 的 dev 构建或单独的 gallery 构建，自行选择并在报告说明。
6. **视觉方向**：专业测量仪器风格。克制配色（品牌色只用于 Logo），卡片 1 px 边框无阴影，信息密度高但层级清楚；
   状态用 Badge（文字 + soft 底 + 图标/形状），不只靠颜色；不用渐变、玻璃拟态、Emoji、大统计卡。Logo 沿用 V1 内联 SVG 与 “SingularXYZ” 文字。
7. **测试**：
   - 单元：组件（Dialog 焦点、Toast 上限与时长、Stepper 合并、Card 折叠记忆、Table 窄屏）、icons、i18n 全覆盖、路由守卫与卸载释放
     （切页 50 次后订阅/监听数量不增长）。
   - E2E（Chromium，用 mock `--scenario`）：E-03（normal/no-fix/single/float/fixed 的 Overview 文字+颜色+非颜色标识）、
     E-26（主题三态 + `storage-off`）、E-27（语言切换、协议值不翻译、360 px 长文本不截断关键状态）、E-30（Tab/Enter/Esc、Dialog 焦点，用 gallery）、
     E-33 中属于外壳的部分（离线只读、`Upgrading`/`Rebooting`、reduced-motion）、E-34（卡片折叠记忆与复位）、
     8 个视口（test-plan §5）无横向滚动、导航可达全部可见页面。
   - 视觉：Overview × {Light,Dark} × {390×844,1440×900} + gallery × {Light,Dark} × 1440×900，基线存 `builds/web-artifacts/baseline/`；
     另在 `builds/web-artifacts/p3-screens/` 留 8 视口 × 2 主题的 Overview 截图供 Architect 人工审阅。
   - E-01 继续通过（业务请求仍 = 3）。
8. **预算**：生产 `index.html.gz` ≤ 32,768 B（总预算 49,152 目标 / 65,536 上限，留给 P4/P5）。超出就停下说明来源。构建保持确定性。
9. **报告** `docs/reports/WV2-P3-ui-foundation.md`：文件清单、设计决策与偏差、星座色取值与对比度、gzip 体积（与 P2a 对比）、
   每条命令 PASS/FAIL/NOT_RUN、截图目录、遗留问题。

## 规则

- 注释中文；新增函数英文 TSDoc；命名 lowerCamelCase / PascalCase / UPPER_SNAKE_CASE；禁止 `any`、innerHTML 系列。
- 遵守依赖方向（`check:cycles`）：pages → services → core；pages → ui；ui 不依赖 pages；core 不引用 DOM。
- 不要 git commit / push，不要烧录。
- 全部 `npm run typecheck lint lint:css check:cycles check:contrast check:fm check:dist test e2e` 通过，两次构建字节一致。
- 最后一行写 `WV2-P3 FINISHED`。
