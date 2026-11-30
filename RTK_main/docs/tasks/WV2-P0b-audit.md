# WV2-P0b — 现有 WebUI 审计、功能矩阵与资源基线

先读 `AGENTS.md`、`docs/tasks/WV2-webui-v2.md`。不改任何源码。产出：
`docs/reports/WV2-P0b-baseline.md`、`docs/reports/WV2-P0b-feature-matrix.md`、`docs/reports/WV2-P0b-telemetry-matrix.md`、截图到 `builds/web-artifacts/screenshots/before/`。

## 必读

`main/web/ui/*`（全部）、`docs/web/ws-protocol.md`、`docs/adr/ADR-0017-wifi-web-config.md`、`main/modules/web/*.cpp|hpp`（HTTP/WS/OTA/DNS）、`components/web_proto/`、`components/settings/`、`main/app/SettingsBackend.cpp`、GNSS caps/catalog（`main/modules/gnss/`、`components/gnss/include/gnss/Types.hpp`）、4G/NTRIP（`components/cellular/`、相关 main 模块）、`main/app/RadioMode.cpp`、`main/CMakeLists.txt`、`partitions.csv`、`tools/web_mock/*`、`tools/hil/web_load.py`、`tools/ci/run_gates.sh`、`docs/PROGRESS.md` 中 W*/N*/O*/MW1 行及相关 `docs/reports/`。

## 1 功能矩阵（feature-matrix）

现有每个可用功能一行：名称；当前 UI 入口（app.js 函数:行号）；协议消息/HTTP API；配置键；caps 键；类型与范围；生效方式（即时/保存/重启）；持久化（NVS/模块 flash/会话）；正常流程；错误处理（err 码与 UI 表现）；V2 目标页面（Overview/GNSS/Satellites/Position/Data Output/Network/NTRIP/Bluetooth/Diagnostics/Firmware/System/Factory）；验收测试编号 `FM-xx`。另列 mock 已覆盖与未覆盖的行为。

## 2 核实清单（逐条给证据 文件:行号，结论 属实/不属实/部分）

- app.js 声明 ES2017 与实际语法（`??`、`?.` 等）是否一致；列全部 ES2018+ 语法位置。
- 现有超时常量：普通 ACK、GNSS 输出配置、NTRIP 源表（代码 33000 vs 协议文档 31 s）、OTA stall/total、重连退避；1024 B 限制在两方向的实际执行位置（设备端解析与发送）。
- `status` 组替换语义（组内缺字段=不可用）在 app.js 与设备端的实现。
- 主题：现状仅跟随系统还是可手动切换。
- 存储：localStorage 使用点及降级；是否保存凭证。
- 安全：innerHTML/XSS 面；WS Origin 检查；HTTP 认证；factory 解锁会话生命周期；OTA 前端头检查与设备端校验（非签名）。记录风险，不修。

## 3 资源与性能基线（baseline）

实测（写明命令）：各源文件字节、`python3 tools/web_mock/pack.py` raw/gzip、HTTP 请求数（单页 + /ws + /ota/info）；`idf.py -B builds/wv2-p0-ref build` + `size` 得到固件大小、app 分区（0x1E0000）余量、DRAM/IRAM（按 AGENTS.md §5 设置 IDF 环境）。WS 帧大小：起 mock 抓 hello/caps/config/status 的实际字节数与 status 频率。
浏览器：用 Playwright（`npm i -D playwright` 安装到 `builds/web-artifacts/tools/` 下的临时目录，已授权联网；不得在源码树留下 node_modules/package.json）对 mock 页面测首次加载时间、DOM 节点数、JS 堆，并截图 V1：视口 390×844 与 1440×900，浅色/深色（emulateMedia colorScheme）各一张，至少整页滚动截图。
硬件指标（Free/Min/Largest heap、真机加载时间）：只引用 `docs/reports/` 已有实测记录并注明出处与日期，否则 `NOT VERIFIED`。

## 4 遥测数据矩阵（telemetry-matrix）

对 Skyplot（SVID/星座/方位/仰角）、信号强度（SVID/频点/C/N₀/Used）、精度趋势（HACC/VACC/时间戳）、DOP（HDOP/VDOP/PDOP）、位置散点（Lat/Lon/高程）、NTRIP 统计（龄期/字节/报文数）、网络统计（RSSI/CSQ/RX/TX/重连次数）、电池：每字段标 AVAILABLE（已经 WS 下发）/ DERIVABLE（设备内已有，可加入协议，给出数据结构:行号）/ REQUIRES BACKEND（需新解析）/ UNSUPPORTED，并对 DERIVABLE 项估算编码后字节数（如 63 颗卫星）、建议帧格式草案（满足 ≤1024 B、整数、无浮点）。

每份报告末尾列实际执行命令及 PASS/FAIL/NOT_RUN。最后一行写 `WV2-P0b FINISHED`。
