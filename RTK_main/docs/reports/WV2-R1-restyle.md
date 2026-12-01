# WV2-R1 全站视觉重构报告

分支：`wv2/r1-restyle`（基线 `4bf984b`）
范围：`RTK_main/main/web/app/**` 与构建产物 `RTK_main/main/web/ui/**`。严格未改动 `src/core/**`、`src/services/**`、`tools/web_mock/**`、固件 C/C++ 及任何冻结文件（`sha256sum -c docs/frozen.sha256` 全部 `OK`）。

## 1. 改动清单

按小步提交记录：

1. `e8aea94` `style(web): update R1 design tokens and expand contrast gate`
   - `main/web/app/src/styles/tokens.css`：对齐设计稿浅/深两套语义色值（bg/surface/header/surface-footer/track/seg-active/border/divider/text/muted/primary/primary-ink/primary-soft/warn/danger）、常暗侧栏 token 组（`--c-side-*`）、状态点 token（`--c-dot-*`）、深浅两套星座色 token、232px 侧栏与 56px 顶栏尺寸。
   - `main/web/app/src/styles/base.css`：标题字重与链接 hover 语义色。
   - `main/web/app/scripts/check-contrast.mjs`：扩展校验 `header`、`surface-footer`、`track`、`primary-ink/primary-soft` 以及常暗侧栏前景/背景组，总对数由 78 增至 124。
2. `1fe583e` `feat(web): restyle shell, dark sidebar, header pills, mobile 5-tabs and components`
   - `main/web/app/src/ui/shell.ts`、`src/ui/components/navigation.ts`、`src/styles/layout.css`：
     - 桌面（≥768px）：232px 常暗侧栏（顶栏 Logo + 板型徽章、Monitor/Configure/System 分组、底部设备名/固件+运行时间与 `Exit to Bluetooth` 按钮复用 `cmd exit` 与现有确认弹窗）；56px 顶栏（连接点+文字+可选 IP、右侧定位胶囊、SV/H/4G NTRIP 胶囊按真实字段显示、主题循环按钮 Light/Dark/System、语言切换按钮 EN/中文）。
     - 移动（<768px）：52px 顶栏（Logo + 定位胶囊 + 连接点）；底部 5 tab（Overview/GNSS/Output/Correction/More，无蜂窝能力时自动隐藏 Correction 避免无效入口；More 抽屉含其余页面、主题/语言快捷按钮与 Exit to Bluetooth）；正文预留底部留白，并在 `fullPage` 截图路径解除固定定位防止底栏覆盖内容。
     - 导航“NTRIP”更名为 **Correction / 差分源**，在 `shell.ts` 路由端口将 `#/correction` 别名映射到 `#/ntrip`（不修改 `src/core/router.ts`）。
   - `main/web/app/src/ui/icons.ts`：补充设计稿使用的 Lucide 线性图标（`cpu`、`list`、`radio-tower`、`activity`、`sliders-horizontal`、`signal`、`crosshair`、`map-pin`、`rotate-ccw`、`ellipsis`）。
   - `main/web/app/src/ui/components/display.ts`、`src/styles/components.css`、`src/styles/pages-a.css`、`src/styles/pages-b.css`：统一卡片、键值列表 `dl.readouts`、胶囊轨道分段控件、实心/柔底徽章、状态点+文字 `statusDot`、带计数下划线页签、表格、底部保存条（未保存计数/Discard/Save）、批量进度横幅与链路卡。
   - `main/web/app/src/i18n/{en,en-a,en-b,zh,zh-a,zh-b}.ts`：精简说明性段落与长提示，中英文键同步增删并通过 `ui-components.test.ts` 全键覆盖校验。
3. `41ef457` `feat(web): restyle all 10 pages and gallery to R1 mockups`
   - `overview.ts`：顶部 Solution Strip（实心定位徽章、卫星数、水平精度 est.、更新率、差分状态），缺失字段隐藏对应格/行，不显示 `0` 或 `--` 占位；无卫星数据时不渲染 Sky view / Constellations 卡；下方 Correction / 4G / Device 三张键值卡。
   - `ntrip.ts`（Correction 页）：标题右侧分段控件绑定 `rtcm.source`（Auto / Handheld app / NTRIP，沿用现有 `set` 与 ACK/回滚）；4G NTRIP 与 Handheld app 两张链路卡（不加 Wi-Fi/UHF 卡）；左栏 NTRIP client 两列网格表单 + 内联 Fetch mountpoints 与六态源表 + 底部保存条；右栏 Live 键值卡。
   - `output.ts`（Data Output 页）：NMEA / RTCM / GGA gate 下划线页签（含启用计数）；批量进度横幅（applied / failed / waiting 计数）；Preset 工具栏 + Restore defaults；5 列表格（Message + override 标记 / Period / Default / Applied / Status 状态点+文字）；保留现有目录协调、revision、Base 限制与部分失败逻辑。
   - `gnss.ts`、`network.ts`、`bluetooth.ts`、`diagnostics.ts`、`firmware.ts`、`system.ts`、`factory.ts`、`placeholder.ts`、`gallery.ts`、`p4b-shared.ts`、`main.ts`：全部套用新视觉规范与精简文案，保留全部危险操作确认流程与协议交互。
4. `b55763d` `fix(web): polish R1 layout details and update unit/E2E tests`
   - 修正卡片折叠箭头位置、Overview 实心定位徽章对齐、Output 顶栏按钮右对齐、移动端 `fullPage` 截图底栏处理、移除未使用的 `.field-compact` 死代码并复用 `p4b-shared.ts` 格式化函数。
   - 更新受影响的选择器/断言并新增 E2E：移动 5 tab 到达全部页面、主题切换后侧栏常暗且正文 token 切换、Overview 缺失字段不显示占位数值、`#/correction` 别名路由。
5. `d35db44` `build(web): update generated UI bundle for WV2-R1 restyle`
   - 通过 `npm run build:ui` 同步更新 `RTK_main/main/web/ui/app.css` 与 `app.js`。

## 2. Gate 验收结果

在 `RTK_main/main/web/app` 下执行完整验收命令（`PW_CHROMIUM=.../chrome-linux/chrome`、`WV2_MOCK_PORT=8805`、`WV2_GALLERY_PORT=8806`）：

| Gate | 状态 | 原文摘要 |
| --- | --- | --- |
| `npm run typecheck` | PASS | `tsc --noEmit && tsc --noEmit --project tsconfig.test.json`（0 errors） |
| `npm run lint` | PASS | `PASS: TypeScript source restrictions` |
| `npm run lint:css` | PASS | `PASS: Safari 12 CSS and semantic colors` |
| `npm run check:cycles` | PASS | `PASS: source dependency directions and cycles` |
| `npm run check:contrast` | PASS | `PASS: 124 contrast pairs; minimum 3.28` |
| `npm run check:fm` | PASS | `PASS: 88 FM entries have page assignments and test coverage` |
| `npm test` | PASS | `Test Files 17 passed (17)`, `Tests 147 passed (147)` |
| `npm run e2e` | PASS | `88 passed (1.2m)`（含全部视觉基线回归与新增 R1 用例） |
| `npm run build:ui` | PASS | `raw=178310 B, gzip=57369 B / 65536 B (87.5%)` |
| `npm run check:dist` | PASS | `PASS: five assets from independent builds match byte for byte` |
| `sha256sum -c docs/frozen.sha256` | PASS | 全部冻结文件 `OK` |

## 3. Gzip 体积对比与来源说明

| 指标 | 改版前基线 | R1 改版后 | 变化 | 预算 |
| --- | ---: | ---: | ---: | --- |
| `index.html` raw / gz | 459 B / 314 B | 459 B / 314 B | 0 B | — |
| `app.css` raw / gz | 23,647 B / 5,348 B | 33,530 B / 7,080 B | +1,732 B gz | — |
| `app.js` raw / gz | 128,569 B / 45,708 B | 141,030 B / 48,740 B | +3,032 B gz | — |
| `index.html.gz`（pack.py 总量） | **50,827 B** | **57,369 B** | **+6,542 B** | 硬上限 65,536 B（87.5%）；目标 +4 KiB（54,923 B），超出 +2,446 B |

超出 +4 KiB 目标约 **+2,446 B** 的具体来源：
1. **CSS（+1,732 B gz）**：常暗侧栏独立 token 与样式、顶部胶囊与主题/语言按钮、Solution Strip 桌面一体横条/移动 2×2 双套布局、胶囊分段控件、带计数下划线页签、底部保存条、批量进度横幅、链路状态卡。
2. **此前未进入生产包的组件与图标（~+1,100 B gz）**：`navigation.ts` 的 `tabs()` 之前仅在 gallery 使用（被 tree-shake），R1 Data Output 页签启用后进入生产包；新增 10 个设计稿 Lucide 图标几何路径。
3. **新增 R1 壳层与三页交互逻辑（~+1,932 B gz）**：`shell.ts` 侧栏底部设备信息 + Exit to Bluetooth 确认流程 + 移动抽屉偏好区 + 顶栏状态胶囊；`ntrip.ts` 头部 `rtcm.source` 分段控件 + 2 张链路卡 + Live 键值卡；`output.ts` NMEA/RTCM/GGA gate 三页签分流 + 批量进度横幅 + 5 列表格与状态点；对应中英文词条增量。

总量 57,369 B 仍在 65,536 B 硬上限之内，留有 8,167 B 余量。

## 4. 截图路径清单

全部截图位于 `RTK_main/builds/web-artifacts/r1/`：

- **桌面 1440×900 浅/深（`--scenario fixed`，8 页 × 2 = 16 张）**：
  - `overview-1440x900-{light,dark}.png`
  - `gnss-1440x900-{light,dark}.png`
  - `output-1440x900-{light,dark}.png`
  - `bluetooth-1440x900-{light,dark}.png`
  - `diagnostics-1440x900-{light,dark}.png`
  - `firmware-1440x900-{light,dark}.png`
  - `system-1440x900-{light,dark}.png`
  - `factory-1440x900-{light,dark}.png`
- **桌面 1440×900 浅/深 含蜂窝能力（`--scenario table-ok`，`fix=fixed` + 4G/NTRIP，3 页 × 2 = 6 张）**：
  - `correction-1440x900-{light,dark}.png`
  - `network-1440x900-{light,dark}.png`
  - `overview-cellular-1440x900-{light,dark}.png`
- **移动 390×844 浅/深（Overview / Output 用 `--scenario fixed`，Correction / More 用 `--scenario table-ok` 覆盖 5 tab，8 张）**：
  - `overview-390x844-{light,dark}.png`
  - `output-390x844-{light,dark}.png`
  - `correction-390x844-{light,dark}.png`
  - `more-390x844-{light,dark}.png`

注：`web_mock.py` 的 `--scenario fixed` 默认不开启 `self.cellular`（仅 `caps-change`/`cell-*`/`ntrip-fail`/`table-*` 启用蜂窝能力），因此 Correction 与 Network 页及 5 tab 移动图使用同样为 `fix=fixed` 且带蜂窝能力的 `--scenario table-ok` 补充捕获，以确保完整展示实时表单与链路卡。

## 5. 与设计稿对比的差异

| 区域 | 设计稿示例内容 | 实际实现 | 原因 |
| --- | --- | --- | --- |
| Sidebar 导航项 | 含 Satellites、Position、Factory 一级入口；无 Network | Satellites / Position 按 `telemetry.sat` / `telemetry.pos` caps 条件显示；保留 Network；Factory 保持从 System 页进入（侧栏不单列一级） | 遵守 `v2-architecture.md` §5 与既有路由/E2E 约束 |
| Overview 指标条与卡片 | 含在视卫星数（`32 / 41`）、VACC、差分龄期（`1.0 s`）、DOP、held 时长、Sky view 与 Constellations 卡、4G 运营商/dBm | 仅展示当前协议真实字段（定位徽章、卫星数、水平精度 est.、更新率、差分状态、Correction/4G/Device 现有字段）；缺失字段自动隐藏，不渲染 Sky view / Constellations | 遵守任务卡禁止伪造数据与 P5 延后边界 |
| Overview 定位精度与标签 | 顶栏/卡片示例为 `RTK FIXED`、`0.012 m` | 沿用 `v2-design-system.md` §2.2 标签 `FIXED` 与 FM-12 阈值（`<1000 mm` 显示 `mm`，`≥1000 mm` 显示 `m`） | 保持 FM-12 契约与现有 E-03 测试一致 |
| Correction 链路卡与 Live 卡 | 4 张链路卡（含 Wi-Fi client、UHF radio 灰态卡）；Live 含龄期/流量/速率/重连数；Mountpoint 为下拉框 | 仅展示 4G NTRIP 与 Handheld app 两张链路卡；Live 仅展示协议现有字段（NTRIP/Phase/Mountpoint/Source mode/GGA interval/IP）；Mountpoint 保留文本输入 + Fetch mountpoints 按钮及六态源表选择器 | Wi-Fi/radio 等 C1 caps，实时字节/龄期等后端遥测；保留手工输入与源表六态能力 |
| Data Output 预设与保存 | 预设示例为 Standard / Low bandwidth；无 Save to device 按钮 | 保留现有 4 个预设（NMEA 页签：Rover 1 Hz / Survey 5 Hz / Minimal NMEA；RTCM 页签：Base RTCM3）与标题栏右侧 `Save to device`（`cmd save`）按钮 | 不改变 `src/services/output-presets.ts` 与 FM-23–46 行为 |
| 控件边框色 | 设计稿输入框/按钮使用 `#DCE3DE` | 控件边框沿用 `--c-border-control`（浅 `#7D8C83` / 深 `#6A7A70`） | 满足 WCAG 2.2 非文本对比度 ≥3:1 与 `check:contrast` 门禁 |

## 6. 未完成项

无阻塞未完成项。所有延后项（Sky view / Constellations、VACC/DOP/差分龄期、Wi-Fi/UHF 链路卡）均按任务书明确边界留待 C1 / P5 阶段接入真实设备字段。

FINISHED
