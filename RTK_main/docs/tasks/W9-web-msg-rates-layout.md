# W9：网页排版修复 + 报文速率区重构（参照 SparkFun 结构）

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-w9，分支 `feat/w9-web-layout`，基线 `main`（`c3bb3c3`，含 O3 目录 API `gnss.catalog`）。
- 依据：用户 2026-11-30 在 P2 整机网页截图上指出排版问题，要求参考 SparkFun 的报文设置、布局和样式；用户同意下文方案（含“流动站模式不显示 RTCM”）。ADR-0023 §3.10（控制台/网页由目录生成）。
- 参照：SparkFun RTK Everywhere `~/Desktop/workspace/ESP32_PROJ/SparkFun_RTK_Everywhere_Firmware/Firmware/RTK_Everywhere/AP-Config/`（`index.html:686-790` “Message Rates” 折叠区与预设按钮 `resetToSurveyingDefaults`/`resetToLoggingDefaults`；`index.html:1425` 基站 RTCM 区 `getMessageListBase`；`src/main.js:692-714` 行结构 label + 定宽输入 + 提示；`main.js:1959` `resetToRTCMDefaults`、`:2004` `resetToRTCMLowBandwidth`）。只借鉴**结构**（分组、折叠、预设、定宽对齐），视觉沿用我们现有的设计语言（颜色变量、卡片、开关、seg），不要引入 Bootstrap 或任何外部库/CDN。
- 门禁：`tools/ci/run_gates.sh --base c3bb3c3 --prefix w9`（新工作树先 `mkdir -p builds`）。用默认 Python 环境跑门禁，不要设置 `IDF_PYTHON_ENV_PATH`。
- 报告：`docs/reports/W9-web-msg-rates-layout.md`，最后单独一行输出完成标记 W9 加连字符加 FINISHED。
- **不要上板、不要 OTA、不要占用串口**；HIL 和截图由调度方执行。不改 ADR、PROGRESS。冻结文件只追加；确需修改时在报告中逐条说明并更新 `docs/frozen.sha256`。

## 现状（关键位置）
- 网页源：`main/web/ui/index.html`、`app.js`（约 55 KB）、`app.css`（约 10.7 KB）；构建时 `tools/web_mock/pack.py` 打包进固件（`main/CMakeLists.txt:39`）；离线预览 `tools/web_mock/web_mock.py`，OTA 端到端 `tools/web_mock/e2e_ota_ui.mjs`。
- 卡片定义 `app.js` 中 `SCHEMA`（约 :249）；GNSS 卡项 `{ type: "catalog" }` 由 `W.catalog`（约 :352）渲染，数据来自 `refreshGnssCatalog()` → 请求 `{t:"cmd", name:"gnss.catalog"}`。
- 目录应答 `main/modules/web/WebLogic.cpp` `buildGnssCatalogFrame`：`model`、`ignored`、`rows{ name: {configured, default, applied, periods[]} }`（以源码为准）。设置键 `gnss.out.<name>`（秒，0=关，`default`=型号默认）。
- 4G/NTRIP 表单 `app.js:585` 附近字段表（`ntrip.gga_interval`、`rtcm.source` 等）。
- CSS：`.row{display:flex;justify-content:space-between}`（`app.css:82`）——标签没有最小宽度，输入框把标签压成 1–2 个字符（截图中 APN、Caster host、Port、Mountpoint、User、Password、GGA interval 全部被截断）；`.cols` 两列网格（`app.css:90`）用于报文行，下拉框宽度随文本变化导致右缘不齐。
- 控制台已有 `gnss out defaults`（恢复型号默认）；基站 RTCM 预设逻辑见 `gnss.base` 设置组（`rtcm_out`、`msm`）与控制台 `gnss out rtcm`。

## 要做
1. **设置行排版（全站）**：`.row` 标签给最小宽度且不收缩（如 `flex:0 0 auto; min-width: ~9em`，以实际最长标签为准），输入控件 `flex:1 1 auto; min-width:0`；窄屏（≤ 480 px）标签换到输入上方。修复 4G/NTRIP 卡所有截断，以及 “Authentication (0–3)” 三行折行；Device、GGA quality gate 等卡同样检查。
2. **报文速率区**：GNSS 卡内的 “Receiver output” 改为可折叠的 **Message rates** 区（默认折叠，标题行显示摘要，例如“9 NMEA · 2 overridden”）。
   - 分组：**NMEA**（目录中 NMEA 与 ASCII/二进制日志类，如 BESTPOSB）与 **RTCM**。分组依据优先用目录应答里的类别字段；若应答里没有，给 `buildGnssCatalogFrame` 每行加 `cls`（`nmea`/`log`/`rtcm`），同步主机测试与 web mock。不要靠名称前缀猜。
   - **RTCM 组只在基站/智能基站模式显示**；流动站模式完全隐藏（用户已确认）。模式来源：现有状态里若有 GNSS 工作模式就用；没有则在 `status` 或目录应答里加 `mode` 字段（rover/base/smartbase），并同步 mock 与测试。
   - 每条报文一行：名称 | **定宽**下拉框（所有行同宽、右缘对齐） | 右侧 “Applied: …”；配置值不等于默认时在名称旁显示一个小圆点“已覆盖”标记（带 title 提示）。单列布局即可（宽屏可两列，但列内必须对齐）；不要再把 NMEA 和 RTCM 混在一个网格里。
   - **预设按钮**放在区头：NMEA 组 “Restore defaults”（等价 `gnss out defaults`；若网页还没有对应命令，新增 `{t:"cmd", name:"gnss.out.defaults"}`，在固件侧复用控制台已有的提交路径，不另写一套）；RTCM 组 “Standard / Low bandwidth” 两个预设（参照 SparkFun 的 RTCM Defaults / Low Bandwidth；具体每条周期在报告里列出并说明依据，写入走已有 `gnss.out.<name>` 或 `gnss.base.rtcm_out`，择与现有实现一致的一条路径）。破坏性预设用现有 `confirmBtn` 二次确认。
3. **其余卡片对齐**：4G/NTRIP、Device 的 kv 与表单行风格统一；按钮行（Save 4G/NTRIP、Fetch mountpoints）间距统一。
4. **Web mock**：`web_mock.py` 支持 rover/base 两种模式与新增字段，便于离线截图；在报告里附桌面（≥ 1100 px）与手机（390 px）两种宽度、rover 与 base 两种模式的截图（用 mock + 无头浏览器生成，存 `docs/reports/w9/`，PNG 总量控制在 1 MB 内）。
5. **体积**：报告给出打包后网页资源大小前后对比与固件 bin 大小前后对比；网页资源增量控制在 +4 KB（gzip 后）以内，超出须说明。

## 约束
- 只改网页前端与为其提供数据的 web 应答/命令（`main/web/ui/*`、`main/modules/web/*`、`tools/web_mock/*`、相关主机测试）；不改 GNSS 驱动、设置语义、NVS 格式。
- 不引入外部依赖、字体、CDN；保持无障碍（`aria-label`、键盘可操作、对比度）与现有暗色模式（若有）。
- 保持现有 WebSocket 协议向后兼容：旧字段不删，只加字段。

## 验收
- 门禁全绿（DEV + Production）。
- 报告含：问题清单与对应修改、截图（4 张）、体积对比、新增/修改的协议字段、预设的具体周期表与依据。
- HIL（调度方执行，P2/CM680）：网页 4G/NTRIP 标签全部完整可读；Message rates 折叠/展开、流动站不显示 RTCM；修改一条（如 GSA 2 s）后控制台 `gnss out` 一致；Restore defaults 后恢复默认；最低堆 ≥ 40,960 B。
