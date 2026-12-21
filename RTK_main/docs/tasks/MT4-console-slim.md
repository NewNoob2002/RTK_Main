# 任务卡 MT4 — 控制台精简、冗余剔除与 PRODUCTION 串口去交互（ADR-0016 / ADR-0031）

状态：代码实现、P2 真机 `/ws/console` HIL 与全量自动门禁完成（2026-12-21，报告见 [HIL-MT-ws-maint-console.md](../reports/HIL-MT-ws-maint-console.md) §7），待授权合入
分支：基于 `feat/mt2-ws-console` 继续推进（或独立子工作树合并回 `feat/mt2-ws-console`）

## 目标

面向 P2 当前硬件版本（UART0 不对外引出）完成三项控制台演进：
1. **`PRODUCTION` 档关闭 UART0 串口交互，仅保留被动日志输出，交互完全切入 Web Shell（`/ws/console`）**：保持 `CONFIG_RTK_TRACE_ENABLE=n`，新增 `CONFIG_RTK_CONSOLE_UART_REPL`（`DEV` 默认 `y`，`configs/production.defaults` 设为 `n`）；关闭 UART0 REPL 后不创建 `console` REPL 任务、不初始化 `linenoise` / `esp_console_new_repl_uart`，仅保留 1 KB UART0 TX 环形缓冲驱动 + `uartSink` + `esp_log_set_vprintf` + `directLogSink` 被动吐日志（同时经 `OutTap` 镜像至 `/ws/console` `L` 通道）。
2. **剔除 `PRODUCTION` 不使用、不可达与纯测试命令，同时开放 `sys coredump`**：
   - 剔除在 Wi-Fi `/ws/console` 模式下 100% 不可达的蓝牙运行态命令与动词（`alarm`、`rtcm`、`status link`、`status rtcm`、`bt status|pair open/close/accept/reject|trust|untrust`、`factory wl-add|wl-del|wl-clear|pair|alarm-set|alarm-clear`）；
   - 剔除 `PRODUCTION` 无 UART 交互后冗余的 `factory unlock` / `factory lock`；
   - 剔除 `PRODUCTION` 纯测试/研发/联调命令：`http` 整组（后续另做业务功能）、`power simbat|i2c|charger`、`oled bench|alarm`、`ind play|stop|test|custom`、`fence test`、`sys bufs|boot|mem`；
   - **向 `PRODUCTION` 认证 `/ws/console` 开放 `sys coredump [info|dump|erase yes]`**（便于排查上次崩溃并导出给 Agent 协助分析），并确保 `CoreDumpCmds.cpp` 在 `PRODUCTION` + `CONFIG_RTK_WS_CONSOLE` 下编入且 `streamDump()` 通过适当行间让出节拍避免撑爆 4 KiB `O` 环；
   - 全版本清理历史冗余代码：`SystemCmds.cpp` 过时的 M1 `printBuildConfigFingerprint()`、`obs_ring reserved=... not allocated` 占位行、`mqtt status` 写死的 `tls_error: n/a` 与重复的 `printRecovery()`；`sys tasks` 过滤所有 `not running` 行、移除默认全 `n/a` 的 `ca_*` 探针行，并补入 `ws_cli` 任务栈 HWM。
3. **直接精简各状态命令输出篇幅（不保留多余 `detail` 分支）**：
   - 各核心状态命令收敛至 **≤ 8–12 行**（同类字段合并为紧凑行、全零/未启用统计默认隐藏）；
   - `gnss status` 去掉与 `gnss out` 重复的报文目录表及 9 行 `sub[...]` 展开（仅保留核心 8 行左右摘要）；
   - `status sys` 合并 `exec_*` / `io_*` 为 2 行；`status overview` 在 Wi-Fi 模式下省略 `link`/`rtcm` 不可用占位段；
   - `net status`、`mqtt status`、`ntrip status`、`oled status`、`power status` 按紧凑摘要输出；`config` 无参时在 `PRODUCTION` 下跳过已编译禁用的 `debug` 节；
   - **`DEV` 档保持 UART0 交互与既有 `tools/hil/*.py` 脚本正则行兼容**（如 `rtcm:`、`stats:`、`uptime ... ms`、`heap_free`、`heap_min`、`fence list/get/status` 等）。

## 授权

- 冻结文件：严禁修改 `docs/frozen.sha256` 中任何文件（`components/cli/include/cli/Console.hpp` 一字节不改）。
- 组件依赖表 / 预算阈值 / 版本号：不修改 `ALLOWED_COMPONENT_DEPS`、不放宽 `G3d`/`G7d` 阈值、暂不改版本号。
- 跨工程：不改动 `ExternalSpeak/` 与 `server/fence-test/`。
- `git push` / 开 PR：未授权，仅本地提交。

## 范围与设计细节

1. **Kconfig 与不变量**：
   - `components/cli/Kconfig` 新增 `config RTK_CONSOLE_UART_REPL`（`bool`，默认 `y`）；
   - `configs/production.defaults` 追加 `CONFIG_RTK_CONSOLE_UART_REPL=n`；
   - `tools/ci/check_kconfig_invariants.py` 的 `PRODUCTION` 检查追加 `CONFIG_RTK_CONSOLE_UART_REPL == "n"` 断言。
2. **`components/cli` 非冻结实现**：
   - `ConsoleUart.cpp`：当 `CONFIG_RTK_CONSOLE_UART_REPL=n` 时提供独立初始化函数（不依赖 `esp_console_new_repl_uart` 先装驱动，直接按 `CONFIG_RTK_CONSOLE_UART_BAUD` + `CONFIG_RTK_CONSOLE_UART_TX_BUF` 安装 UART0 TX 驱动并挂 `installUartSink()` + `esp_log_set_vprintf`）；
   - `Console.cpp`：当 `CONFIG_RTK_CONSOLE_UART_REPL=n` 时，`cli::init()` 仅配置 UART 被动输出并填充静态 `s_help_entry` / `s_entries[]`（零堆、不调 `esp_console_new_repl_uart` / `esp_console_cmd_register`），`cli::run()` 直接返回 `ESP_OK`；`cli::execLine()` 照常工作；
   - 注意主机测试 `G2-cli` / `G2b-cli-asan` 兼容（`CONFIG_RTK_CONSOLE_UART_REPL` 未定义时默认视为开启或主机路径照常编译通过）。
3. **命令裁剪与权限矩阵**：
   - 更新 `main/app/ConsoleRegistration.hpp`、`main/app/ConsoleSetup.cpp`、`main/CMakeLists.txt`（`CoreDumpCmds.cpp` 改为 `(CONFIG_RTK_CONSOLE_PROFILE_DEV OR (CONFIG_RTK_CONSOLE_PROFILE_PRODUCTION AND CONFIG_RTK_WS_CONSOLE)) AND CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH`）、以及 `SystemCmds.cpp`、`SystemStatusCmds.cpp`、`CoreDumpCmds.cpp`、`FactoryCmds.cpp`、`BtLinkCmds.cpp`、`GnssCmdsStatus.cpp`、`NetCmds.cpp`、`OledCmds.cpp`、`PowerCmds.cpp`、`IndicatorCmds.cpp`、`FenceCmds.cpp`、`ConfigCmds.cpp`；
   - 更新 `tools/main_host_check/ConsoleProfileCheck.cpp` 断言新的 `PRODUCTION + WS_CONSOLE` 命令与动词组清单。
4. **`sys coredump dump` 适配 `/ws/console`**：
   - `CoreDumpCmds.cpp` 的 `streamDump()` 行间让出适当节拍（例如 `pdMS_TO_TICKS(5)`，约 45 KB/s，12 KB 转储仅 ~0.35 s），避免在 Wi-Fi `httpd` 发送期触发 4 KiB `O` 环背压截断，保证 `rtkcon exec "sys coredump dump"` 输出完整且 SHA-256 校验通过。

## 验收

- `RTK_main/tools/ci/run_gates.sh --base main` 全量 PASS（含 `G1-frozen`、全部主机/ASan/TSan、`G3` 全档位、`G3c-kconfig-production`、`G3d`、`G5-format`、`G5b-tidy`、`G6`/`G6b`/`G6i`、`G7b`/`G7c`/`G7d`）；
- P2 v1.41 真机 HIL：
  1. `PRODUCTION` 镜像下 UART0 正常输出启动与运行日志，无 `console> ` 提示符，敲入任意命令无响应；
  2. 对比 `PRODUCTION` 的 Flash 与 BT/Wi-Fi `heap_free` / `heap_min` 收益；
  3. `/ws/console` 下执行 `help`、`status`、`status sys`、`sys info`、`sys tasks`（含 `ws_cli`）、`sys coredump info` / `dump`、`gnss status`、`net status`、`mqtt status`、`ntrip status`、`oled status`、`power status`、`config`、`factory web-reset` 均简洁一屏可读且全部 PASS。

## 文档影响

- 新增：`RTK_main/docs/tasks/MT4-console-slim.md`
- 同步：`RTK_main/docs/adr/ADR-0016-console-profiles.md`、`RTK_main/docs/adr/ADR-0031-wifi-maint-console.md`（及按 `doc-map.md` 同步涉及模块的文档或规范声明 `Doc-Impact`）
