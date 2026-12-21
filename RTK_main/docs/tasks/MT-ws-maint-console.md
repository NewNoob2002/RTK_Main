# 任务卡 MT1–MT3 — Wi-Fi 维护通道与无线终端控制台（`/ws/console`）

状态：MT1–MT3 代码实现、全量自动门禁与 P2 v1.41 真机 HIL 完成（2026-12-21，报告见 [HIL-MT-ws-maint-console.md](../reports/HIL-MT-ws-maint-console.md)），待授权合入
分支：设计分支 `docs/adr-0031-ws-console`；实施分阶段开独立特性分支 `feat/mt1-maint-auth`、`feat/mt2-ws-console`、`feat/mt3-rtkcon-cli`

## 目标

为全版本固件（`DEV` 与 `PRODUCTION` 默认开启；`NONE` 随 CLI 关闭）提供独立于 `WebAuth` 的 **ECDSA P-256 强认证 Wi-Fi 维护终端通道**（`ws://192.168.10.12/ws/console`），解决 P2 外壳无 ESP32 UART0 串口时的远程排障与客户忘记 Web 密码恢复问题，并在 `DeviceTool` 仓库配套交付轻量 Go CLI 上位机工具 `rtkcon`。

完成后可观察行为：
1. 客户忘记 Web 密码无法登录网页时，维护人员通过 `rtkcon`（本地私钥自动登录或远程离线签名）连入 `/ws/console`，执行 `factory web-reset` 即可恢复默认 Web 密码且保留全部业务配置。
2. 在 `PRODUCTION` 量产固件上，未认证的本地 UART0 保持原有只读限制，而经 ECDSA-P256 认证通过的 `/ws/console` 会话可执行当前串口终端实现的全部命令，并自动享有 `factory` 维护权限（会话结束即失效）。
3. 协议层采用 Binary 帧与 `O`（命令输出）/ `L`（后台异步日志）双通道分流；`rtkcon` 支持交互 REPL、日志实时追踪/一键静音、单条命令脚本化执行（精准退出码）与离线签名辅助。

## 授权

- 上板 / 串口 HIL：MT1 纯主机与编译检查不需上板；MT2/MT3 验收需 P2 v1.41 台架 HIL（DEV 与 PRODUCTION 双镜像），执行前由用户确认。
- 外部账户与测试服务器：无。
- 跨工程：允许在 `/home/gtc/Desktop/workspace/Tools/DeviceTool` 新增独立的 `core/rtkconsole` 与 `cmd/rtkcon`（不改动其 `FWUP`/`DBG1` 核心与桌面端现有页面）；不改动 `ExternalSpeak/` 与 `server/fence-test/`。
- 冻结文件：不修改 `docs/frozen.sha256` 中任何文件（`components/cli/include/cli/Console.hpp` 保持字节不变；其注释语义扩展已登记于 `ADR-0031` §5）。
- 组件依赖表、预算阈值、版本号：不修改 `ALLOWED_COMPONENT_DEPS`（`main` 已 `REQUIRES cli`）；不放宽 `G3d`/`G7d` 预算阈值；暂不改版本号。
- 第三方依赖：固件侧**零新增**（复用 IDF `esp_http_server` 与已链入的 `mbedTLS` P-256/SHA-256）；`DeviceTool` 侧优先复用 `go.mod` 既有的 `github.com/coder/websocket` 与 `golang.org/x/term`（若需引入 `github.com/reeflective/readline`，引入前单独报备）。

## 范围与设计

设计依据：[ADR-0031](../adr/ADR-0031-wifi-maint-console.md) 与线路协议 [ws-console.md](../web/ws-console.md)。分 4 张子卡递进落地：

### MT1 — 鉴权核心、协议编解码与全量命令权限门控（纯主机可测）
- **Kconfig 与安全守卫**：
  - `main/Kconfig.projbuild` 新增 `CONFIG_RTK_WS_CONSOLE`（默认 `y`，依赖 `RTK_WIFI_CONFIG_ENABLE && !RTK_CONSOLE_PROFILE_NONE`）与 `CONFIG_RTK_MAINT_PUBKEY_HEX`（默认空）；
  - `main/CMakeLists.txt` 对非空 `CONFIG_RTK_MAINT_PUBKEY_HEX` 执行 fail-closed 强校验（长度=130、`04` 前缀、纯 hex），且 `PRODUCTION` 档禁止编入 DEV 测试公钥（违规直接 `FATAL_ERROR`）；`G3c` 校验 `NONE` 档 `CONFIG_RTK_WS_CONSOLE=n`。
- **`maint_auth` 与帧协议逻辑**（`main/modules/web/WebConsoleProto.*` + `WebConsoleAuth.*`，主机可测）：
  - 实现 130 字符未压缩 P-256 公钥解析、`mbedtls_ecp_check_pubkey()` 曲线点校验与指纹计算、域分隔摘要 `SHA-256("RTK-MAINT-WS-V1" || u8(len(SN)) || SN || challenge[32])`、canonical `r||s` 64 B 验签（拒绝零值/越界/high-S）、在线 15 s 挑战 + 离线 300 s 单槽挑战与 5 次失败 / 30 s 限速状态机；
  - 实现 Binary 帧（`A`/`R`/`C`/`S`/`H` 上行与 `N`/`K`/`O`/`L`/`E`/`D`/`B` 下行）编解码与边界单测。
- **全量命令编入与运行期执行上下文权限门控**：
  - 更新 `main/app/ConsoleRegistration.hpp`、`ConsoleSetup.cpp`、`FactoryCmds.cpp` 与各 `*Cmds.cpp`：当 `CONFIG_RTK_WS_CONSOLE=y` 时，`PRODUCTION` 档编入当前串口终端全量命令表（除依赖 `FW_TRACE_ENABLED` 的 `debug` 与 DEV-only 物理故障注入），并将权限判断统一收口到单条命令执行上下文（`ExecPrivilege`，受命令互斥锁保护、随命令结束复位）：`DEV` 档恒为 `kAdmin`，`PRODUCTION` 档仅经 ECDSA 认证的 WS 维护会话为 `kAdmin`，**本地 UART0 仍读独立全局 `s_unlocked` 并维持只读限制，严禁通过全局标志模拟会话权限**；
  - `factory` 新增 `factory web-reset`：Wi-Fi 模式下经 `httpd_queue_work()` 投递至 `httpd` 线程同步执行（超时 2 s、失败保持原凭据不动，成功后吊销全部 `rtk_sid` 会话并回传结果后才发 `E` 帧）；蓝牙模式下直接擦除 NVS `auth/web`。
  - 更新 `tools/main_host_check/ConsoleProfileCheck.cpp` 覆盖新权限矩阵。

### MT2a — `cli` 输出分流 Tap 与 `/ws/console` 日志流（固件 MVP）
- **非冻结 `cli/Out.hpp` 扩展**：新增 `cli::setOutTap()`，在 `Out.cpp` 统一输出提交点挂接 Tap（覆盖 `s_sink`、stdout 与超长格式化回落路径），将重入检测升级为任务句柄识别并在 `httpd` 排空期屏蔽反馈环。
- **非冻结 `cli/Exec.hpp` 新增**：实现 `cli::execLine()`（静态缓冲 + `esp_console_split_argv` + 查 `s_entries` 走现有 `trampoline`）与 `trampoline` 静态命令互斥锁，保证 UART0 与 WS 命令严格串行。
- **Wi-Fi 专属运行态与端点注册**（`main/modules/web/WebConsole.cpp` + `WebServer.cpp`）：
  - `O`（4 KiB）与 `L`（4 KiB）双环形缓冲、命令队列与 `ws_cli` 静态任务（`rtos::BootTask` / `xTaskCreateStaticPinnedToCore`，core 0、prio 2、4096 B 栈）全部仅在 `kWifiConfig` 模式下从 `BootArena` 分配（蓝牙模式静态 DRAM 增量近似 0 B）；
  - 注册 `/ws/console` URI 处理器，`kMaxHttpSockets` 在开启时 3→4；
  - 单次 `onTxDrainWork` 限帧发送（严格优先 `O`，仅当 `O` 环形缓冲彻底读空后才发送携带 `o_truncated` 标志的 `'E'` 帧，再解除单在途锁），满时丢弃并 1 Hz 节流上报 `D` 帧；
  - 联动 `WebOta`（OTA 期间自动暂停 `L` 流发 `B(5)`，失败恢复）、重启/退出冲刷 `E` 帧（≤100 ms）与 `powerPauseRequested` 优雅关断。

### MT2b — 门禁、体积与栈预算验证（全档位）
- 运行完整 `tools/ci/run_gates.sh`（覆盖 `DEV` / `PRODUCTION` / `console-none` / `none-wifi` 全档位 0 warning、`G3d` 体积预算、`G7b` 无堆/异常/RTTI、`G7c` 无 CLI 依赖、`G7d` 静态调用栈预算、主机普通/ASan 单测、`doc_sync`）。
- 若 `PRODUCTION` 档因编入全量命令导致 Flash 逼近 `G3d` 红线，在 MT2b 阶段定位优化长帮助文本或重复格式化，确保不放宽红线。

### MT3 — `DeviceTool` Go CLI 客户端（`core/rtkconsole` + `cmd/rtkcon`）
- 在 `/home/gtc/Desktop/workspace/Tools/DeviceTool` 新增：
  - `core/rtkconsole`：Binary 协议编解码、ECDSA-P256 挑战验签/签名（复用 `fwup.ParseAdminKeyPEM` 风格）、`O`/`L` 分流回调、15 s 心跳保活、断线退避重连；
  - `cmd/rtkcon`：支持 `shell`（交互终端 + `:log on|off` 切换 + `--log-file` 落盘）、`exec "<cmd>"`（仅吐 `O` 到 stdout 并返回 `rc` 退出码）、`tail`（纯追日志）、`sign`（离线签名辅助），同时支持 `--key <admin.pem>` 自动登录与 `--offline` 粘贴离线签名。
- 配套 Go 单元测试（协议向量与固件侧主机单测保持字节级一致、模拟 WS 服务端端到端测试）。

## 验收

### 门禁与主机测试
- `RTK_main/tools/ci/run_gates.sh` 全量 PASS（无 NOT_RUN，含 `G1` 冻结校验、`G3d` 体积预算、`G7b`/`G7c`/`G7d`、`G6i` 文档同步）。
- 新增主机单测（普通 + ASan）：ECDSA P-256 验签正反例（错签/跨 SN/过期/重放/5 次失败冷却 30 s/空公钥拒绝）、Binary 帧编解码、`O`/`L` 环形缓冲满丢弃计数、`cli::execLine` 并发串行互斥与 `ConsoleProfileCheck`。
- `DeviceTool`：`go test ./...` 全部 PASS，含协议交叉测试向量与离线签名测试。

### 真机 HIL 矩阵（P2 v1.41，DEV 与 PRODUCTION 双镜像）
1. **认证与安全**：
   - 无 `WebAuth` Cookie 直连 `/ws/console` 可收到 `'N'` 挑战；未认证发 `'C'`/`'S'` 被拒且 0 字节日志泄露；
   - 错误签名连续 5 次触发 `THROTTLED`（30 s 冷却）；重放旧签名失败；空公钥镜像返回 `DISABLED`（`4403`）；
   - 本地私钥自动登录与离线签名粘贴登录均 PASS。
2. **忘记密码恢复闭环（PRODUCTION 镜像）**：
   - 先在 Web 修改管理员密码为未知新密码，确认无法 `/login`；
   - 通过 `rtkcon` 认证连入 `/ws/console`，执行 `factory web-reset`；
   - 验证旧 Web 会话被 `4401` 踢出、用默认密码可重新登录 Web 并进入 OTA 页，且原 GNSS/4G/MQTT/围栏配置完好无损。
3. **全量命令与并发安全（PRODUCTION 镜像）**：
   - 核实板载 UART0 仍维持 `PRODUCTION` 只读限制；
   - 核实认证后的 `/ws/console` 可执行全量命令（`gnss`/`net`/`mqtt`/`ntrip`/`fence`/`power`/`radio`/`factory`）；
   - UART0 与 `/ws/console` 并发发命令严格串行、无崩溃或乱序回执。
4. **输出分流、稳定性与资源**：
   - `rtkcon exec "status sys"` 仅输出 `O` 且退出码为 0；后台高频日志不污染 `O`；
   - 同时打开浏览器 WebUI（`/ws` 1 Hz 推流）与 `rtkcon shell` 持续 30 min 无互挤掉线；
   - Wi-Fi 模式下 Web OTA 全流程期间 `L` 日志自动暂停、OTA 顺利完成且重启后自动重连；
   - 蓝牙模式实测 `status sys` 确认最小空闲堆与基线持平（+0 B 退化）；Wi-Fi 模式确认最低堆 ≥ 40 KiB、`ws_cli` 与 `httpd` 栈 HWM 充裕。

## 文档影响

- 新增：`RTK_main/docs/adr/ADR-0031-wifi-maint-console.md`、`RTK_main/docs/web/ws-console.md`、`RTK_main/docs/tasks/MT-ws-maint-console.md`
- 同步：`RTK_main/docs/dev/doc-map.md`、`RTK_main/docs/adr/ADR-0016-console-profiles.md`（MT1 实施时补充与 ADR-0031 的运行期权限关系）、`RTK_main/docs/adr/ADR-0017-wifi-web-config.md`、`README.md`
- 合入后：`RTK_main/docs/PROGRESS.md`
