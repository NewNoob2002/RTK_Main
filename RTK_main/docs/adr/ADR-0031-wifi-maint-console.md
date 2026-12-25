# ADR-0031 Wi-Fi 维护通道与无线终端控制台（`/ws/console`）

- 状态：已实施（2026-12-21，合入 `18ee7dfa` PR #20；配套 `DeviceTool` 合入 `018c50e` PR #1）
- 日期：2026-12-20
- 范围：`components/cli`（非冻结扩展）、`main/modules/web`、`main/app/Console*`、`main/modules/*/*Cmds.cpp`、`main/Kconfig.projbuild`、门禁 `tools/ci/`、上位机工具 `DeviceTool`
- 关联：[ADR-0009](ADR-0009-trace-console.md)、[ADR-0016](ADR-0016-console-profiles.md)、[ADR-0017](ADR-0017-wifi-web-config.md)、[ADR-0019](ADR-0019-web-ota.md)、[ws-protocol.md](../web/ws-protocol.md)、[ws-console.md](../web/ws-console.md)

## 背景

1. **硬件不可达串口**：P2 v1.41 的 Type-C 经 USB2514 仅接至 GNSS 的 CH340（COM2），ESP32 的 UART0 未引出到外壳（仅板内调试焊盘）。设备交付后现场或远程排障无法插串口线。
2. **忘记 Web 密码的死锁**：PR #4 引入 `WebAuth`（`/login` + `rtk_sid` Cookie）后，客户修改并忘记 Web 登录密码时，无法进入 Web 配参或 OTA；现有手段只能依赖物理串口或 `freset` 清空全部配置，代价过高。
3. **`PRODUCTION` 档命令裁剪**：按 ADR-0016，`PRODUCTION` 档此前在编译期裁掉了绝大多数写/排障命令（如 `gnss`、`rtcm`、`power`、`oled`、`radio`、`ota`、`alarm` 及 `net`/`ca`/`fence`/`bt`/`ind`/`config` 的写动词）。因串口不对外引出，现场管理员反而缺少完整的无线诊断与维护能力。
4. **蓝牙与 Wi-Fi 互斥前提不变**：沿用 ADR-0017，蓝牙与 Wi-Fi 按启动互斥。本通道运行在 Wi-Fi 配置模式（SoftAP `192.168.10.12`）下，期间 GNSS / 4G / NTRIP / MQTT / Fence / OLED 照常运行；纯蓝牙 SPP 底层问题仍须通过板载 UART0 排查。
5. **与现有工具协同**：用户长期维护的桌面/CLI 工具 `DeviceTool`（Go + Wails v3 + Svelte）已内置 `github.com/coder/websocket` 以及成熟的 ECDSA P-256 管理员挑战-应答与离线签名流程（`core/protocol/fwup/admin.go`）。

## 决定

### 1. 构建开关与全版本默认策略

在 `main/Kconfig.projbuild` 新增配置项：

- `CONFIG_RTK_WS_CONSOLE`（`bool`，依赖 `RTK_WIFI_CONFIG_ENABLE && !RTK_CONSOLE_PROFILE_NONE`，**默认 `y`**）：
  - 在 `DEV` 与 `PRODUCTION` 两档**默认编译开启**；
  - 在 `NONE` 档（`configs/console-none.defaults`、`configs/none-wifi.defaults`）自动关闭，保持 ADR-0016 与 `G7c-no-cli-deps`（零 CLI 依赖）不变量不变。
- `CONFIG_RTK_MAINT_PUBKEY_HEX`（`string`，130 字符未压缩 ECDSA P-256 公钥 `04<X64><Y64>`，默认留空）：
  - 固件只内置 **65 字节管理员公钥**，绝不包含私钥；
  - **构建期与运行期安全红线（fail-closed）**：
    - `main/CMakeLists.txt` 对非空 `CONFIG_RTK_MAINT_PUBKEY_HEX` 做强校验（长度 = 130、前缀 `04`、纯 hex），且在 `PRODUCTION` 档禁止编入仓库公开 DEV 测试公钥——**任何违规直接 `FATAL_ERROR` 中止构建（不是 warning）**；
    - 运行期加载公钥时调用 `mbedtls_ecp_check_pubkey()` 校验点在 NIST P-256 曲线上；非法点或空公钥均视作维护认证关闭（返回 `DISABLED` / Close `4403`）；
    - 当 `CONFIG_RTK_MAINT_PUBKEY_HEX` 为空时，全量代码仍照常编译并通过 CI 门禁（`G3` / `G3d` / `G7b` / `G7d`）；发布生产固件时通过本地叠加文件注入正式管理员公钥，不入库。

### 2. 独立于 `WebAuth` 的强认证（ECDSA P-256 挑战-应答）

`/ws/console` **不依赖 `WebAuth` 的 `rtk_sid` Cookie**（否则客户忘记 Web 密码时维护通道同步失效），也不使用固定口令或对称密钥（防止固件 dump 泄露）。

- **密码学原语**：直接复用 `sdkconfig.defaults` 已默认链入的 `mbedTLS`（`MBEDTLS_ECDSA_C` + `SECP256R1` + `SHA-256`）与硬件 TRNG `esp_fill_random()`，**零新增第三方库，密码库 Flash 增量近似为 0**。
- **握手流程（区分在线自动与离线协助，详见 [ws-console.md](../web/ws-console.md)）**：
  1. 客户端建立 `ws://192.168.10.12/ws/console` 连接（无需 Cookie，仅做标准 Host 规范化校验）；
  2. 设备生成 32 字节随机在线 `challenge`（单次有效，**15 s** 握手超时，缩短未认证占坑窗口），发送精简 `'N'` 帧（仅含协议版本、公钥可用标志、`SN` 与 `challenge`，与公开 SoftAP SSID `P2-<SN>` 一致；**构建档位与公钥指纹延后到认证成功后的 `'K'` 帧返回**）；
  3. 客户端计算域分隔摘要：
     `digest = SHA-256("RTK-MAINT-WS-V1" || uint8(len(SN)) || SN || challenge)`
     用 ECDSA P-256 私钥签出 64 字节大端 `r||s` 原始签名回传（强制校验 `1 <= r < n`、`1 <= s < n`，客户端规范化为 low-S）；
  4. 设备验签：通过后进入 `AUTHENTICATED` 状态并返回 `'K'` 帧（含 `profile` 与 `pubkey_fp`），**挑战立即作废防重放**；失败则递增全局失败计数并应用退避冷却（连续失败 5 次冷却 30 s）。
- **未认证前不泄露运行信息**：进入 `AUTHENTICATED` 前，设备拒绝所有命令帧与日志订阅帧，不暴露构建档位、配置、运行状态，且**绝不推送任何异步日志**。
- **远程协助（离线签名，不长期占槽）**：客户端可发 `'R'` 帧申请 **5 分钟有效（300 s）的离线挑战**（设备仅维护 1 个独立离线挑战槽，申请后立即断开 WS 释放连接槽，避免 60 s 人工转发不够用或长期占坑 DoS）；现场人员把 `SN + challenge` 发给工程师 → 工程师离线签出 128 字符 hex 签文发回 → 现场重连 WS 发送携带离线标志的 `'A'` 帧即可一次性解锁（提交一次即作废）。

### 3. 全量命令集与运行时权限门控（更新 ADR-0016 运行期语义）

P2 串口未引出到 Type-C，而经 ECDSA P-256 认证的维护会话具备强身份保证：

- **命令编入**：当 `CONFIG_RTK_WS_CONSOLE=y` 且 `kConsoleProfile != kNone` 时，`PRODUCTION` 档与 `DEV` 档一样编入当前串口终端实现的全部命令表与动词组（注：`debug` 依赖 `FW_TRACE_ENABLED`，在 `RTK_TRACE_ENABLE=n` 时仍自然不编入；危险物理注入类如 `FenceFault` / `RTK_BOOT_FAULT_STEP` 保持仅 `DEV` 生效）。
- **运行时两级权限（单条命令执行上下文，绝不借全局标志模拟会话权限）**：
  - 在命令执行互斥锁保护下维护当前执行上下文 `ExecPrivilege`（`kRestricted` / `kAdmin`）：UART0 REPL 执行期始终为 `DEV ? kAdmin : kRestricted`，已认证 WS 维护通道执行单条命令期置为 `kAdmin` 并在退出 `trampoline` 时无条件复位；
  - **受限态（`PRODUCTION` 档本地 UART0 REPL）**：保持 ADR-0016 原有约束——仅放行 `PRODUCTION` 只读诊断、`factory`（需独立 `factory unlock`，读全局 `s_unlocked`）与 `freset`；写/调试动词返回 `ERR unavailable in production`。
  - **管理员态（`DEV` 档，或 `PRODUCTION` 档经 ECDSA P-256 认证通过的 `/ws/console` 会话）**：
    - 放行当前串口终端实现的全部命令与动词；
    - `FactoryCmds` 与全部受保护命令统一查询 `isFactoryAuthorized()`（`s_unlocked || currentExecIsMaintAdmin()`），**绝不修改全局 `s_unlocked`**，避免 UART0 串权，且 WS 会话断开后权限自动消失。
- **新增 Web 密码重置命令（严格遵守 `httpd` 线程归属）**：在 `factory` 动词表新增 `factory web-reset`：
  - `WebAuth` 的 `credential` / `defaultPassword` / `authSessions` 与 `closeRevokedSockets()` 归 `httpd` 线程独占；
  - Wi-Fi 模式下，`factory web-reset` 通过 `httpd_queue_work()` 将重置请求投递到 `httpd` 线程并阻塞等待完成信号量（超时 2 s）：由 `httpd` 线程原子执行「擦除 NVS `auth/web` → 失败则保持原内存凭据不动并回报错误 → 成功则恢复默认密码并吊销全部 `rtk_sid` 会话（触发旧 WebSocket `4401` 关闭，不影响 `/ws/console`）」；命令收到 `httpd` 成功回执后才输出 `OK` 并发送 `'E'` 帧；
  - 蓝牙模式下（`httpd` 未运行）直接擦除 NVS `auth/web`，下次切入 Wi-Fi 即恢复默认密码；
  - **保留所有用户业务配置**（GNSS / 4G / NTRIP / MQTT / CA / 围栏 / 白名单均不受影响）。

### 4. 独立端点、Binary 分流协议与 Socket 配额

- **独立端点 `ws://192.168.10.12/ws/console`**：不复用业务 `/ws`，避免破坏 [ws-protocol.md](../web/ws-protocol.md) 的 1 KiB JSON 契约或冲垮业务邮箱。仅允许 **1 个**并发维护客户端（新连接按“已有活跃连接则拒绝 `BUSY`”处理，防止误踢当前排障会话；旧连接断开或心跳超时后释放）。
- **Socket 与 URI 配额**：在 `CONFIG_RTK_WS_CONSOLE=y` 时，`WebServer.cpp` 中 `kBaseUriHandlers` +1，`kMaxHttpSockets` 由 `3U` 调至 `4U`（仅 Wi-Fi 模式生效，确保同时打开浏览器 WebUI 与 `/ws/console` 时不被 `lru_purge_enable` 互挤）。
- **Binary 帧 + 首字节标签 + 输出分流**（详见 [ws-console.md](../web/ws-console.md)）：
  - 使用 WebSocket Binary 帧，彻底规避非 UTF-8 原始字节触发 RFC 6455 1007 断链；
  - 明确区分两路下行流：
    - **`O`（Command Output）**：当前 WS 命令执行期间由该命令任务产生的全部回显与 `OK`/`ERR` 回执；
    - **`L`（Async Log）**：其他任务产生的 `FW_LOG*` / `ESP_LOG` 异步日志流（认证后可通过 `S` 帧按需开启/关闭，默认开启）；
  - 命令结束发送 **`E`（`seq + rc`）**，便于上位机脚本与自动化工具精准判断命令边界和退出码；
  - 缓冲满绝不阻塞任何业务任务或 UART，直接丢弃并下发 **`D`（累计丢弃字节数）**。

### 5. 与 `components/cli` 集成（不修改冻结头文件）

核实 `docs/frozen.sha256`：`components/cli/include/cli/Console.hpp` 冻结，`components/cli/include/cli/Out.hpp` 与 `components/cli/src/*` **未冻结**；`main/CMakeLists.txt` 已 `REQUIRES cli`，无需修改 `ALLOWED_COMPONENT_DEPS`。

1. **输出分流 Tap（`cli/Out.hpp` 非冻结扩展）**：
   - 新增 `cli::OutTap` 回调注册接口 `setOutTap(OutTap tap, void *ctx)`；
   - 在 `Out.cpp` 统一输出提交点挂接 Tap（**覆盖 `s_sink != nullptr`、`s_sink == nullptr` stdout 路径以及超过 `kOutLineMax` 的超长格式化回落路径**，避免测试与长回显漏流）；
   - 将 `Out.cpp` 的重入检测从单全局 `s_busy` 升级为记录当前持锁任务句柄（`TaskHandle_t`），消除无锁退化或跨任务误判，同时在 `httpd` 线程排空发送 WS 帧期间设置任务屏蔽标记，彻底阻断发送日志回流进 `OutTap` 的正反馈环；
   - **缓冲与内存归属**：`O` 通道（4 KiB，覆盖 `gnss status` 等 ~3.1 KiB 突发输出不截断）与 `L` 通道（4 KiB）环形缓冲及命令队列均放入 `WebModule::Runtime`（由 `BootArena` **仅在 `kWifiConfig` 模式下分配**），**蓝牙模式静态 DRAM 增量 = 0 B**；
   - **严格 `O... → E` 成序屏障**：命令执行完成后，`ws_cli` 仅发布待发送的 `(seq, rc, o_truncated)` 结束屏障并唤醒 `httpd_queue_work`；`httpd` 排空逻辑在确认 **`O` 环形缓冲彻底读空后** 才发送 `'E'` 帧（若本次命令期间 `O` 发生过丢弃，则置位 `'E'` 帧的 `o_truncated` 标志），随后才解除单在途锁。
2. **命令串行执行（`cli/Exec.hpp` 非冻结新增）**：
   - 新增非冻结头 `components/cli/include/cli/Exec.hpp`，提供 `cli::execLine(std::string_view line, ExecPrivilege priv, int &rc)`：
     - 使用静态参数缓冲 + `esp_console_split_argv` 拆参（不调用非并发安全的 `esp_console_run`）；
     - 查找 `s_entries` 走同一 `trampoline`，自动复用 `ConsoleSetup.cpp` 的启动阶段门控与 `OK`/`ERR` 统一回执；
   - 在 `trampoline` 内加一把静态命令互斥锁，保证 **UART0 REPL 与 WS 维护通道严格串行执行**，保护 `ReplyState` 与当前权限上下文；
   - **执行载体**：仅在 `kWifiConfig` 模式下通过 `rtos::BootTask`（底层 `xTaskCreateStaticPinnedToCore`，core 0、优先级 2、5120 B 栈，栈与 TCB 由 `BootArena` 分配）创建 1 个静态绑核任务 `ws_cli` 消费命令队列。符合 `arch_lint` A14 静态绑核规范，无需加入 `DYNAMIC_TASK_ALLOWLIST`。
   - **冻结头文件语义说明**：`Console.hpp` 文件一字节不改、哈希不变；原注释“handler 在 console 任务串行执行”在开启 WS 维护通道时扩展为“handler 在 `cli` 管理的控制台任务（UART REPL 或 `ws_cli`）中由互斥锁保护严格串行执行”。

### 6. 上位机架构（`DeviceTool` 仓库独立 CLI 先行）

- **形态（阶段 A）**：在 `/home/gtc/Desktop/workspace/HC32_PROJ/DeviceTool` 仓库内新增轻量 Go CLI（`cmd/rtkcon`）与纯协议/传输包（`core/rtkconsole`），不侵入其 `FWUP`/`DBG1` 的 `core/product` 与 `core/session` 状态机。
- **复用的现有能力**：
  - 复用 `github.com/coder/websocket`（已在 `go.mod`）与 `golang.org/x/term` / `github.com/reeflective/readline`；
  - 复用 `DeviceTool` 既有 ECDSA-P256 私钥 PEM 解析与签名工具（支持 `--key <admin.pem>` 自动登录与 `--offline-sign` 交互粘贴离线签名两种模式）。
- **核心交互模式**：
  - `rtkcon shell`：交互式 REPL，默认混显 `O`/`L`（按前缀/颜色区分），支持快捷键或本地命令 `:log off|on` 瞬切日志显示、自动心跳、断线重连、日志落盘 `--log-file`；
  - `rtkcon exec "<cmd>"`：执行单条命令，只把 `O` 输出写 `stdout`、将 `rc` 映射为进程退出码（适合脚本与自动化 HIL）；
  - `rtkcon tail`：纯日志追踪模式，可配合 `grep`/`tee`；
  - `rtkcon sign --sn <SN> --challenge <hex> --key <admin.pem>`：离线签名辅助命令（供远程协助客户使用）。
- **后续演进（阶段 B，按需）**：同一 `core/rtkconsole` 包可直接接入 `DeviceTool` 桌面端（Wails v3 + Svelte + `@xterm/xterm` 分栏视图 + 一键重置 Web 密码按钮）或 TUI 模式，固件协议零改动。

### 7. 运行期联动与边界保护

- **OTA 期间自动暂停 `L` 日志流**：`WebOta` 开始接收镜像时暂停 `L` 推流（保留 `O`/`E` 控制通道），OTA 结束或失败后恢复，避免抢占 `httpd` 单线程与 Wi-Fi 带宽。
- **重启/关机前冲刷**：执行 `sys reboot` / `radio bt` / `freset` 前冲刷当前命令 `O` 与 `E` 帧（最长 100 ms 有界等待）；`powerPauseRequested` 时主动发送 Close 帧并关闭 `/ws/console`。
- **防 `httpd` 饥饿**：单次 `onTxDrainWork` 限制最多发送 3 帧（≤3 KiB），保证常规 HTTP 与 `/ws` 响应不被日志洪流饿死。
- **心跳与会话保活**：客户端每 15 s 发送 `H` 帧，设备 45 s 无上行活动（非命令阻塞期）主动断开释放唯一槽位。

## 备选与取舍

1. **鉴权复用 `WebAuth` Cookie vs 独立 ECDSA-P256 挑战-应答**：
   - 复用 `WebAuth` 无法解决“客户忘记 Web 密码”的刚需；独立对称口令会在量产固件被提取后全线失效。选用 ECDSA-P256 非对称挑战-应答 + 离线签名，与 `DeviceTool` 现有体系一致且密码库零新增。
2. **复用业务 `/ws` vs 独立 `/ws/console`**：
   - 复用 `/ws` 会破坏 `ws-protocol.md` 的 1 KiB JSON 契约，且日志流会挤占控制帧邮箱。独立端点隔离最干净。
3. **引入社区开源组件（`esp_iris` / `esp-libtelnet` / `ESP32_tinyConsole`）vs 基于 IDF 原生组件自研薄桥接**：
   - 社区组件均不满足 `G7b` 无堆约束、现有 `cli` 复用及生产级非对称鉴权要求；自研薄桥接仅 ~500 行 C++ 且完全可控。
4. **重写 UART REPL 合并单任务 vs 新增 Wi-Fi 态 `ws_cli` 静态任务**：
   - 重写 REPL 会丢失 `linenoise` 且改动面大；仅在 Wi-Fi 模式经 `BootArena` 分配 `ws_cli`（4 KiB 栈），蓝牙态零内存开销，风险最低。

## 影响（内存、Flash、兼容性、HIL）

- **蓝牙模式（主工作模式）**：静态 DRAM 增量接近 `0 B`（仅命令互斥锁、Tap 指针与状态标志约 ~120 B）；`ws_cli` 栈与 `O`/`L` 环形缓冲全在 `BootArena` 仅 Wi-Fi 模式分配。
- **Wi-Fi 模式**：`BootArena` 预估新增约 `12.5 KiB`（`ws_cli` 4 KiB 栈 + 4 KiB `O` 环 + 4 KiB `L` 环 + 命令队列与帧缓冲），`kMaxHttpSockets` 3→4；**MT2b 必须以真机与全档位 `G3d` / `G7d` 实测为准，不得以估算替代准入证据**。
- **Flash 预算（`PRODUCTION` 档）**：编入全量 `*Cmds` + `maint_auth` + `WebConsole` 预估增加约 `25–35 KiB` Flash；**必须通过 `G3d-size-budget-production` 与 `G7d-stack-budget-production` 实测准入**，必要时精简冗余帮助文本，绝不放宽预算红线。
- **兼容性**：不改变 `/ws`、手机蓝牙、MQTT、报警器任何既有协议；`console-none` / `none-wifi` 构建不受影响。
- **HIL 必测项与实测结果**：见 [HIL-MT-ws-maint-console.md](../reports/HIL-MT-ws-maint-console.md)（原任务卡已归档：`git show 18ee7dfa:RTK_main/docs/tasks/MT-ws-maint-console.md`）。

## 修订记录

- 2026-12-20：重新立项起草 ADR-0031（全版本默认开启、ECDSA-P256 非对称挑战-应答、`PRODUCTION` 认证后全量命令 + `factory web-reset`、Binary `O`/`L` 输出分流、`DeviceTool` Go CLI 先行）。
- 2026-12-21：完成 MT1–MT3 实现并固化关键并发细节：`cli::execLine()` 在静态命令互斥锁 `s_exec_lock` 内经 `beforeHandler`/`afterHandler` 钩子绑定与复位 `ScopedExecPrivilege`（确保 UART0 REPL 绝不可观测到 WS 会话提权）；`cli::setOutTapMutedTask()` 走无锁原子操作避免排空阻塞于串口锁；`WebConsoleRuntime` 整体内嵌于 Wi-Fi 专属 `WebModule::Runtime`（`BootArena` 分配，蓝牙模式静态 DRAM 增量 0 B）。
- 2026-12-21：完成 P2 v1.41（SN `1825L0001`）DEV/PRODUCTION 双镜像真机 HIL 验收（[HIL-MT-ws-maint-console.md](../reports/HIL-MT-ws-maint-console.md)），按实测落地三项优化：在 `sdkconfig.defaults.esp32` 开启 `CONFIG_MBEDTLS_ECP_NIST_OPTIM=y`（P-256 验签由 5.486 s 降至 0.428 s，+1.9 KB Flash / +0 B RAM）、将 `O` 通道环由 2 KiB 增至 4 KiB（`gnss status` ~2.95 KB 零截断）、并在 `kOta` 重启路径前发送 Close `1001`。
- 2026-12-21（MT4）：`PRODUCTION` 档通过 `CONFIG_RTK_CONSOLE_UART_REPL=n` 彻底关闭 UART0 交互 REPL（仅保留 UART0 TX 环被动日志），`/ws/console` 成为 `PRODUCTION` 唯一交互入口；相应裁剪 `PRODUCTION` 中在 Wi-Fi 模式下不可达的 BT 运行态命令、`http` 及纯台架/研发测试动词，向认证 `/ws/console` 开放 `sys coredump`，并将各状态命令输出直接精简为单屏紧凑摘要（原任务卡已归档：`git show 18ee7dfa:RTK_main/docs/tasks/MT4-console-slim.md`，实测见 [HIL-MT-ws-maint-console.md](../reports/HIL-MT-ws-maint-console.md) §7）。
- 2026-12-22：将 `ws_cli` 任务栈由 4096 B 扩至 5120 B（仅 Wi-Fi 模式 `BootArena` +1 KiB，BT 模式 +0 B），提升 `sys coredump dump` 与 NVS 写命令期间的栈安全余量（原 HWM 688 B）。
