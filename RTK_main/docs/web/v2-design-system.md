# WebUI V2 设计系统（历史归档，已被 MD3 规范替代）

> **⚠️ 已废止（2026-12-15 PR #5 `e74e202`）**：`main/web/app` 已全面切换至 Material Design 3（主色 `#435e91`、品牌色 `#1a73e8`、药丸圆角 `9999px`）。**现行权威设计规范与 token 请见 [`main/web/DESIGN.md`](../../main/web/DESIGN.md) 与 `main/web/app/src/styles/tokens.css`**。本文仅作为旧版 WV2（2026-12-01 绿系主题）历史记录保留。

原状态：已实施（2026-12-01 WV2-P1 草案 r2）。方向：现代工业测量仪器 / 数据优先 / 克制。
参考的是 Tabler、shadcn/ui 的**组件状态与 token 分层思路**，不复制其视觉与代码（`docs/reports/WV2-P0a-research.md`）。

## 1 原则

1. 状态先于配置：Header 状态条与 Overview 首屏回答“连上没有、有没有定位、是不是 Fixed、精度够不够、差分通不通、有没有异常”。
2. 颜色只作冗余编码：每个状态同时有文字（或图标 + 可访问名称）。
3. 密度适中：卡片内 12–16 px 内边距，不做大号统计卡；关键数值 24–28 px、`tabular-nums`。
4. 无装饰：不用渐变、玻璃、Emoji；阴影仅用于浮层（Dialog、Drawer、Toast、下拉）。
5. 户外可读：浅色主题是一等公民；正文对比度 ≥ 4.5:1，控件边界与图形 ≥ 3:1。

## 2 Token（`styles/tokens.css`）

业务组件只能引用语义 token，不得出现十六进制颜色；`npm run lint:css` 在 `styles/` 以外的文件发现颜色字面量即失败。

### 2.1 颜色（语义层）

| Token | Light | Dark | 用途 / 对比度（WCAG 2.x，Light 对 `#FFFFFF` / Dark 对 `#1C2520`；对 `--c-bg` 见下注） |
| --- | --- | --- | --- |
| `--c-bg` | `#F5F7F6` | `#111714` | 页面背景 |
| `--c-surface` | `#FFFFFF` | `#1C2520` | 卡片、Sidebar |
| `--c-surface-2` | `#EEF2EF` | `#242F29` | 嵌套块、表头、hover |
| `--c-text` | `#19251D` | `#E6EDE8` | 正文 15.9 / 13.2 |
| `--c-text-muted` | `#5B6B61` | `#9AA9A0` | 次要文字 5.6 / 6.4 |
| `--c-border` | `#DCE3DE` | `#2C3832` | 卡片分隔（装饰性，不承担识别） |
| `--c-border-control` | `#7D8C83` | `#6A7A70` | 输入框、开关轨道等控件边界 3.5 / 3.5 |
| `--c-brand` | `#83CA98` | `#83CA98` | 仅 Logo 标识；浅色下对白 1.9:1，不得用于文字、指示条或状态 |
| `--c-primary` | `#27773F` | `#83CA98` | 主按钮底、链接、选中指示条、Fixed；Light 5.5，Dark 8.1；主按钮 Light 白字 5.5、Dark 深字 `#111714` 9.4 |
| `--c-on-primary` | `#FFFFFF` | `#111714` | 主按钮文字 |
| `--c-info` | `#2F6FA8` | `#6FA9DD` | 信息 5.3 / 6.3 |
| `--c-warn` | `#9A6212` | `#D99C3F` | 警告文字 5.1 / 6.6 |
| `--c-danger` | `#B83A3A` | `#ED8A8A` | 错误/危险 5.7 / 6.5 |
| `--c-*-soft` | 对应色 8% 叠白（静态 hex） | 对应色 12% 叠 surface（静态 hex） | Badge/Alert 底色，文字用对应实色；实测最低 Light warn 4.57、Dark info 5.1（下表） |
| `--c-focus` | `#2F6FA8` | `#6FA9DD` | 焦点环 2 px + 2 px offset |

Soft 底色（静态值，禁止 `color-mix()`，Safari 12 不支持）与其上实色文字的对比度：

| 语义 | Light soft | 文字/soft | Dark soft | 文字/soft |
| --- | --- | ---: | --- | ---: |
| primary | `#EEF4F0` | 4.96 | `#28392E` | 6.34 |
| info | `#EEF3F8` | 4.75 | `#263537` | 5.10 |
| warn | `#F7F2EC` | 4.57 | `#333324` | 5.35 |
| danger | `#F9EFEF` | 5.03 | `#35312D` | 5.28 |

注：Badge/Alert 自带不透明 soft 底，放在 `--c-bg` 或 `--c-surface` 上对比度不变。`--c-text` 对 `--c-bg` 为 14.7（Light）/ 15.3（Dark）。
prompt 给的 `#5796CF/#D99C3F/#DC6262` 在白底上不足 4.5:1，浅色主题改为上表加深值；深色主题 info/danger 提亮为
`#6FA9DD`/`#ED8A8A`，使其在 soft 底上仍 ≥ 4.5:1。`npm run check:contrast` 从 `tokens.css` 读取全部组合复算，低于阈值即失败。

### 2.2 定位质量与星座色

| 语义 | Token | 文字标签 |
| --- | --- | --- |
| 无定位 | `--c-fix-none` = danger | NO FIX |
| 单点 | `--c-fix-single` = warn | SINGLE |
| DGPS | `--c-fix-dgps` = info | DGPS |
| Float | `--c-fix-float` = info | FLOAT |
| Fixed | `--c-fix-fixed` = primary | FIXED |

星座（天空图、C/N₀ 共用；Light / Dark 各一套，均对 surface ≥ 3:1）：GPS `--c-gps`、BeiDou `--c-bds`、
GLONASS `--c-glo`、Galileo `--c-gal`、QZSS `--c-qzss`、SBAS/其他 `--c-sat-other`（中性灰）。
具体值在 P3 用 `tools` 中的对比度脚本选定并记录到 tokens.css 注释。图例总带星座缩写，不单靠颜色。

### 2.3 其他 token

| 类别 | 值 |
| --- | --- |
| 字体 | `system-ui, -apple-system, "Segoe UI", Roboto, "PingFang SC", "Microsoft YaHei", sans-serif`；数字 `font-variant-numeric: tabular-nums`；等宽 `ui-monospace, SFMono-Regular, Menlo, Consolas, monospace`（MAC、SN、报文名） |
| 字号 | 12（标注）/ 14（正文、控件）/ 16（卡片标题）/ 22（页面标题，手机 20）/ 28（关键数值，手机 24） |
| 间距 | `--s-1..6` = 4 / 8 / 12 / 16 / 24 / 32 px |
| 圆角 | 控件 6 px，卡片 10 px，Badge 999 px |
| 阴影 | `--shadow-pop`（浮层一种），卡片不用阴影，用 1 px `--c-border` |
| 断点 | `--bp-sm` 640、`--bp-lg` 1024、`--bp-xl` 1440（CSS 中以常量写入 media query，token 作文档） |
| z-index | base 0 / sticky 10 / drawer 40 / dialog 50 / toast 60 |
| 动效 | 120 ms（hover/按压）、200 ms（Drawer/Dialog）；`prefers-reduced-motion: reduce` 时为 0 |
| 触控 | 主要控件最小 44×44 px（手机），桌面行高 36 px |

## 3 主题

- 三态：Light / Dark / System，默认 System。System Settings 与 Header 均可切换。
- 实现：`<html data-theme="light|dark">`；System 时不设置属性，由 `@media (prefers-color-scheme: dark)` 选深色。
  `<head>` 内联 ~200 B 脚本在首帧前读取 `localStorage['rtk.theme']`（try/catch；失败按 System），避免闪烁。
- 图表从 `getComputedStyle` 读 token；主题变化（`matchMedia` change 或手动切换）触发图表重绘。
- 成本（V1 分析结论保留）：约 +1 KB raw / +0.4 KB gzip；主要成本是视觉回归基线翻倍（每页 Light/Dark）。

## 4 组件清单（`ui/components/`）

全部为原生 DOM 工厂函数，返回 `{el, update?, destroy?}`；不引入框架。

| 组件 | 要点 |
| --- | --- |
| Button | primary / secondary / ghost / danger；loading（内联 spinner + `aria-busy`）、disabled；图标按钮必须有 `aria-label` |
| Input / Select / Stepper | label 关联、单位后缀、范围提示、错误文本 `aria-describedby`；Stepper 连点合并 700 ms 后提交（沿用 V1） |
| Switch / Checkbox | `role="switch"` + `aria-checked`；pending 时显示过渡态，不阻塞其他控件 |
| SegmentedControl | 定位速率等枚举；`role="radiogroup"` |
| Tabs | `role="tablist"`，方向键切换 |
| Card | 标题 + 可选操作区 + 内容；Header 内可放 Badge |
| Table | 卫星表、目录、白名单；窄屏转为卡片列表（不横向裁切，修复 V1 390 px 目录被裁的问题） |
| Badge | 状态文字 + 色；Fix、模块状态、门控状态 |
| Tooltip | 只放补充说明，不放唯一信息；触屏用点击展开 |
| Toast | 最多 3 条，FIFO 挤出；错误类 4.5 s（与 V1 `app.js:1091` 相同）、成功 3 s；需要用户处理的错误改用页面内 Alert，不靠 Toast；`role="status"`，错误 `role="alert"` |
| Alert | 页面级持久提示（离线、Operation 进行中、不支持） |
| Dialog | 危险确认：说明操作、影响、是否清配置、是否重启、是否断 Wi-Fi；焦点陷阱，Esc 取消，默认焦点在“取消” |
| Progress | OTA 上传；不确定阶段用不确定进度 + 文字 |
| SaveState | 表单保存状态行（五态）：未保存 / 正在保存 / 已保存 / 部分成功或结果未知（列出已应用、失败或未知、未执行三组）/ 失败 |
| EmptyState / Loading / Error / Offline | 统一结构：图标 + 标题 + 一句说明 + 可选重试 |
| Drawer / BottomTabs / Sidebar | 见架构 §5 |

## 5 可访问性（目标 WCAG 2.2 AA）

- 页面切换后焦点移到页面 `<h1>`，`document.title` 同步。
- 实时数值不加 `aria-live`；仅连接状态、Fix 类型变化、操作结果通过一个 `aria-live="polite"` 区域播报，节流 ≥ 5 s。
- 所有交互可键盘完成；Sidebar、Drawer、Dialog 有可见焦点。
- 天空图/C/N₀ 提供等价的卫星表；图表 `<svg role="img" aria-label="…">` 给出摘要（可见/参与数）。

## 6 国际化

- `i18n/en.ts` 为键的唯一来源（TS 类型从中推导），`zh.ts` 必须覆盖全部键（单测检查）。默认 English。
- 只翻译界面文案；协议键、设备返回字符串（型号、挂载点、错误码原文）、配置值原样显示。错误码映射为本地化说明并附原码。
- 语言选择存 `rtk.lang`（try/catch）；首次按 `navigator.language` 以 `zh` 开头选中文，否则 English。
- 体积：两套文案均内联（预计 zh ≈ 4–6 KB raw / 2 KB gzip），不做按需加载（单文件约束）。
- 手机 360 px 宽下长文本换行，不截断关键状态；视觉回归覆盖 zh。

## 7 品牌

- Logo：沿用 V1 内联 SVG 标识与 “SingularXYZ” 文字（`main/web/ui/index.html:13–14`）；V1 页面不引用 `logo.png`
  （`pack.py` 只在出现 `src="logo.png"` 时替换），V2 同样不内联 PNG（6.4 KB），文件保留在原处；不修改品牌标识形状与比例。
- `--c-brand` 只用于 Logo；选中导航指示条与 Fixed 状态用 `--c-primary`（深色主题下两者同值）。不铺大面积品牌色。

## 8 CSS 兼容

目标 Safari 12 / Chrome 61 / Firefox 60（与 JS 目标一致）。禁止 `color-mix()`、flex 容器 `gap`（用 margin；grid `gap` 可用）、
CSS 嵌套、`:has()`、容器查询、`aspect-ratio`、`inset`；`:focus-visible`（Safari 15.4+）必须同时提供 `:focus` 回退样式。CSS 自定义属性可用。
`npm run lint:css` 检查。
