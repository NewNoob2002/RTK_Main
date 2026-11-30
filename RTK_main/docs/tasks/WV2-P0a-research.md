# WV2-P0a — 开源参考调研

先读 `AGENTS.md`、`docs/tasks/WV2-webui-v2.md`。只读分析，唯一产出 `docs/reports/WV2-P0a-research.md`。

## 步骤

1. `git clone --depth 1` 以下仓库到 `builds/web-research/<name>/`（已授权联网；克隆失败/不存在/已归档如实记录，不编造）：
   - https://github.com/septentrio-gnss/WebUi （主要行业参考）
   - https://github.com/sparkfun/SparkFun_RTK_Everywhere_Firmware （重点看其 web 配置页源码与 OTA；文档 https://docs.sparkfun.com/SparkFun_RTK_Everywhere_Firmware/ 可用 curl 读）
   - https://github.com/Stefal/rtkbase
   - https://github.com/WebGNSS/webgnss
   - https://github.com/Averyy/onodiy-esp32-ntrip-server
   - https://github.com/LarryKarhu/esp32-rtk-gateway
   - https://github.com/flyingsurveyor/RTKino
   - https://github.com/tabler/tabler （只看 core CSS 变量、sidebar/card/form/table/status 组件）
   - https://github.com/shadcn-ui/ui （只看 button/input/select/switch/dialog/tabs/alert/toast/sidebar 的交互状态与主题 token 设计）
   - https://github.com/lucide-icons/lucide （只看许可证与单个 SVG 图标的引入方式）
   - https://github.com/leeoniya/uPlot （只评估体积与是否需要）
2. 每个仓库**必须读实际前端源码**（列出读过的文件路径），不能只读 README。记录 `git rev-parse HEAD`。
3. 本产品约束对照：ESP32 SoftAP、单文件 gzip ≤64 KiB、离线、WS 单帧 ≤1024 B、最多 3 个 HTTP socket、手机门户窗口、非 HTTPS。

## 报告每个仓库一节，包含

链接；commit SHA；实际阅读的文件/目录；架构；UI 设计特点；可借鉴功能；可复用代码（含许可证是否允许商用闭源复用、需何种署名）；不适合本产品的设计及原因；静态资源与依赖成本（实测文件大小/依赖数）；最终采用/不采用及理由。

末尾汇总：
- 天空图（方位/仰角投影、星座配色）、C/N₀ 条形图、精度趋势、ENU 散点各自最值得借鉴的实现与其算法要点（给出源码文件:行号）。
- 图表方案结论：原生 SVG/Canvas vs uPlot（gzip 体积实测）。
- 图标方案：需要的 Lucide 图标清单（约 20 个）及内联 SVG path 的估算体积；Lucide 许可证（ISC）署名要求。
- 禁止直接复制其他产品的完整视觉设计、品牌资产或未授权代码；只记录可借鉴的思路。

最后一行写 `WV2-P0a FINISHED`。
