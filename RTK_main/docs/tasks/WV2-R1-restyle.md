# WV2-R1 全站视觉重构（按已确认设计稿）

分支 `wv2/r1-restyle`（基于 `feat/webui-v2` f55ddd4），worktree `/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-wv2-r1`。
前端源码：`RTK_main/main/web/app`。用户已确认设计稿，要求"按这个风格全面改"。

## 设计稿（唯一视觉依据）

`docs/tasks/WV2-R1-mockups/` 下的 `.dc.html` 是设计画布导出的静态稿（内联 style，`renderVals()` 里是示例数据，只作视觉参考，**不是可直接复制的实现**，不要引入其中的 `support.js`/`DCLogic`）：

| 文件 | 内容 |
|---|---|
| `Sidebar.dc.html` | 232px 常暗侧栏（两种主题都暗），分组 Monitor / Configure / System，底部设备名·固件 + "Exit to Bluetooth" |
| `Main.dc.html` / `Overview-dark.dc.html` | Overview 浅/深：顶栏 56px（连接点+IP、状态胶囊、主题/语言按钮），solution strip，Sky view，Constellations，Correction/4G/Device 键值卡 |
| `Correction.dc.html` | 差分源页：标题右侧分段 Auto/Handheld app/NTRIP，链路卡网格，NTRIP client 表单 + 底部保存条（未保存计数/Discard/Save），右侧 Live 键值卡 |
| `Output-dark.dc.html` | Data output：下划线 Tabs（带计数）NMEA/RTCM/GGA gate，批量进度条，preset 按钮行，表格 Message/Period/Default/Applied/Status（状态点+文字） |
| `Mobile.dc.html` | 390 宽：顶栏 logo + 定位胶囊 + 连接点，2×2 指标卡，卡片列表，底部 5 tab |

## 必须做

1. **Tokens**（`src/styles/tokens.css`）：采用设计稿的浅/深色值（见稿中颜色：bg/surface/header/border/divider/text/muted/primary/fixed pill/警告 #D99C3F/错误 #DC6262 等），新增侧栏常暗 token 组、星座色 token（GPS/BDS/GLO/GAL 浅深两套）、状态点 token。业务 CSS 不得硬编码颜色。`check:contrast` 同步更新并通过（正文 ≥4.5:1）。
2. **Shell**（`src/ui/shell.ts`、`src/ui/components/navigation.ts`、`src/styles/layout.css`）：
   - 桌面：232px 常暗侧栏 + 分组 + 底部设备信息与 Exit to Bluetooth（复用现有退出配置模式的命令与确认对话框，不新增协议）；顶栏 56px：连接状态点+文字+IP（无 IP 数据则省略），右侧状态胶囊（定位状态、卫星数、H 精度、差分状态——仅显示设备实际提供的字段），主题按钮（Light/Dark/System 循环或菜单）、语言按钮。
   - 移动（<768px）：顶栏 logo + 定位胶囊 + 连接点；底部 5 tab：Overview、GNSS、Output、Correction、More（More 打开现有 drawer/其余页面）。保证不遮挡内容（底部留白），修复之前 fullPage 截图底栏覆盖问题。
   - 导航中 "NTRIP" 改名为 **Correction**（路由保持 `#/ntrip` 兼容，可新增 `#/correction` 别名指向同页）。
3. **组件**（`src/ui/components/*`、`src/styles/components.css`）：统一成稿中样式——卡片（标题行 + 右侧 meta + 分隔线）、键值列表 `dl`（左 muted 右对齐、行分隔）、分段控件（radiogroup）、状态胶囊、状态点+文字、下划线 Tabs 带计数、表格、保存条、进度横幅、链路卡、按钮（主/次/幽灵）、输入/选择 38px 高、焦点环。图标用现有 `src/ui/icons.ts` 的 Lucide 线性 SVG，按需补充（只加用到的）。
4. **页面**：全部 10 个现有页面 + gallery 按新组件改版：
   - **Overview**：solution strip（定位状态徽章、卫星数、H 精度 est.、更新率、差分状态）。设备当前未提供的字段（VACC、DOP、差分龄期、在视卫星数等）**不显示**，不得写死或推测；Sky view / Constellations 卡在没有卫星数据前不渲染（P5 再做）。下方 Correction / 4G / Device 键值卡用现有 status/config 数据。
   - **Correction（原 NTRIP 页）**：标题右侧分段控件绑定现有 `rtcm.source`（auto/phone/ntrip，沿用现有 set 流程与 ACK/回滚）；链路卡：4G NTRIP、Handheld app（Bluetooth）两张，状态取现有数据（cellular.ntrip 等），拿不到就显示 "Unknown"；Wi-Fi/radio 卡**本任务不加**（等 C1 caps）。NTRIP 表单改为稿中两列网格 + 底部保存条；源表 Fetch 按钮与状态（loading/empty/timeout/error/retry）保留；右侧 Live 卡显示现有可用字段。
   - **Data Output**：Tabs NMEA/RTCM/GGA gate，表格列 Message/Period/Default/Applied/Status，override 标记，批量进度横幅显示 applied/failed/waiting 计数，preset 行。保留现有 catalog/revision/base 限制/部分失败逻辑不变。
   - 其他页面（GNSS、Network、Bluetooth、Diagnostics、Firmware、System、Factory）：套用卡片/键值/表单/保存条风格；危险操作对话框保持现有内容与流程。
5. **文案精简**：删除页面上的说明性段落与长提示，只保留：字段标签、单位、状态文字、必要的错误/危险操作说明。删除的 i18n 键在 en/zh 同步移除；新增文字同步加中英文。中文长文本在 390 宽下不溢出。
6. **测试与产物**：更新受影响的 unit/E2E 选择器与断言（不得删减覆盖的行为，只能改选择器/结构）；新增 E2E：移动底栏 5 tab 可达所有页、主题切换后侧栏仍暗且正文 token 切换、Overview 在缺字段时不显示占位数值。`npm run build:ui` 更新 `main/web/ui`。

## 禁止

- 不改 `src/core/**`（protocol/store/transport/request-queue 等）、`src/services/**` 的协议行为、`tools/web_mock/**`、任何 C/C++ 固件代码——这些正被并行任务 C1 修改，避免冲突。如确需改 core 的导出类型，先在报告里说明，不要改。
- 不引入新依赖、不引入 CSS 框架、不用外部字体/CDN。
- 不伪造数据，缺失字段不显示为 0 或 "--" 数值。
- 不放宽任何 gate、不跳过测试。

## 验收（在 `RTK_main/main/web/app` 下全部通过）

```
export PW_CHROMIUM=/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-wv2/RTK_main/builds/web-artifacts/tools/chromium-extracted/chrome-linux/chrome
export WV2_MOCK_PORT=8805 WV2_GALLERY_PORT=8806
npm run typecheck && npm run lint && npm run lint:css && npm run check:cycles && npm run check:contrast && npm run check:fm && npm test && npm run e2e && npm run build:ui && npm run check:dist
```

- gzip 总量（check:dist）≤ 65,536 B 硬上限；目标不超过当前 50,827 B + 4 KiB，超出需在报告说明来源。
- 截图：桌面 1440×900 浅/深 各页面 + 移动 390×844 浅/深 Overview/Correction/Output/More，存 `RTK_main/builds/web-artifacts/r1/`（用 mock `--scenario fixed`），与设计稿对比的差异列在报告里。

## 交付

- 小步提交到 `wv2/r1-restyle`（中文或英文提交信息均可，末尾不加署名），不 push、不 merge。
- 报告 `RTK_main/docs/reports/WV2-R1-restyle.md`：改动清单、gate 结果原文摘要、gzip 前后、截图路径、未完成项与原因、与设计稿差异。
- 报告最后一行写 `FINISHED`。
