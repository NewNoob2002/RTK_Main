# MT1–MT3 真机 HIL 验收报告（ADR-0031 Wi-Fi 维护终端 `/ws/console` & `rtkcon`）

分支 / 提交：
- 固件：`RTK_Main` 分支 `feat/mt2-ws-console`，HIL 测试基于 `1ee65fbf` + 本次 HIL 修复（`CONFIG_MBEDTLS_ECP_NIST_OPTIM=y`、`WebConsoleRuntime::kOutputBytes` 2 KiB→4 KiB、`WebModule.cpp` `kOta` 重启前发 Close `1001`）；基线：`main@49c0298a`
- 上位机：`DeviceTool` 分支 `feat/mt3-rtkcon-cli`，提交 `a53be8f`（`core/rtkconsole` + `cmd/rtkcon`）

依据：[ADR-0031](../adr/ADR-0031-wifi-maint-console.md)、[ws-console.md](../web/ws-console.md)、[MT-ws-maint-console.md](../tasks/MT-ws-maint-console.md)、[hil.md](../dev/hil.md)。

## 1. 测试台架与镜像

- **硬件**：P2 v1.41 整机，SN `1825L0001`，BT MAC `C4:D8:D5:AB:62:86`，UM980 GNSS（460800 baud），EC600U 4G（在网，MQTT/NTRIP 正常）。
- **连接方式**：
  - 串口：`/dev/ttyACM0`（CH343，2 Mbaud）；
  - Wi-Fi SoftAP：`P2-1825L0001`（`192.168.10.12`），由主机 `wlan0` 连接（配置 `ipv4.never-default yes`，有线默认路由保持不变）；
  - 蓝牙切 Wi-Fi：通过 `tools/hil/spp_sv3_phone.py C4:D8:D5:AB:62:86 --wifi` 发送协议 `0x28` 指令。
- **测试密钥**：本次 HIL 使用本地临时生成的 ECDSA P-256 密钥对（仅通过本地叠加文件注入测试镜像，不入库、已隔离在会话 scratch 目录）。
- **实测镜像**：
  - 基线镜像（升级前）：`V3.1.4 git=f649150 elf=8485611c`（DEV，`app0 valid`）；
  - `hil-dev-key`（DEV + 临时公钥 + `NIST_OPTIM=y` + 4 KiB `O` 环 + `kOta 1001`）：`rtk_main.bin` 1,778,128 B（`0x1b21d0`，余量 `0x2de30` / 10%），`elf=65f5847b`；
  - `hil-prod-key`（PRODUCTION + 临时公钥 + `NIST_OPTIM=y`）：`rtk_main.bin` 1,754,608 B（余量 211,472 B / 10.8%），`elf=3ee0b0b9`；
  - `mt2g-idf`（默认 DEV，空公钥 `CONFIG_RTK_MAINT_PUBKEY_HEX=""` + `NIST_OPTIM=y` + 4 KiB `O` 环 + `kOta 1001`）：`rtk_main.bin` 1,778,000 B（`0x1b2150`，余量 `0x2deb0` / 10%），`elf=ef5ee987`。

## 2. HIL 验收矩阵

| # | 测试项 | 镜像档位 | 结果 | 关键实测证据 |
| :-: | --- | :---: | :---: | --- |
| 1 | 未认证握手、`C`/`S` 拒绝、零日志泄露 | DEV | **PASS** | 无 `WebAuth` Cookie 直连 `/ws/console` 收到 `N(proto=1, sn=P2-1825L0001, ttl=15s, ready=1, offline=0)`；认证前发 `C`/`S` 均回 `B(4 UNAUTH)`，静默观察 1.2 s 收到 0 B `L` 帧 |
| 2 | 5 次错签触发 30 s 冷却（`4429`）与冷却后恢复 | DEV | **PASS** | 第 1–4 次错签回 `K(1 BAD_SIG)` + Close `4401`；第 5 次回 `K(3 THROTTLED, retry=30s)` + Close `4429`；冷却期内第 6 次建连立即回 `K(3, retry=28s)` + `4429`；等待冷却结束后恢复正常认证 |
| 3 | 在线重放攻击拦截 | DEV | **PASS** | 对旧挑战签出的合法签名提交至新连接，被拒回 `K(1 BAD_SIG)` + Close `4401` |
| 4 | 空公钥默认镜像拒连（`4403`） | DEV（默认空公钥） | **PASS** | `mt2g-idf`（`app0 valid`, `elf=ef5ee987`）收到 `N(flags=0, pubkey_ready=0, challenge=32x00)` 后立即 Close `4403` |
| 5 | 在线自动登录 + `O` 通道纯净度 | DEV / PROD | **PASS** | `rtkcon exec "status sys"` 返回 `rc=0`，stdout 仅含 `O` 回显（无 `[SYS]`/`[GNSS]` 异步日志混入） |
| 6 | 离线挑战（`R`→300 s）+ `rtkcon sign` + `--sig` 登录 + 一次性防重放 | DEV / PROD | **PASS** | `rtkcon challenge` 获取 `TTL=300s` 并断开释放槽位；`rtkcon sign` 离线签出 128 hex 签文后 `rtkcon exec --sig ... "ota status"` 返回 `rc=0`；复用同一签文第二次执行被拒（`challenge expired`） |
| 7 | 单槽并发互斥（`4409`）与严格 `O... → E` 屏障 | DEV | **PASS** | 会话 1 在线时，会话 2 建连立即收到 `B(1 SESSION_BUSY)` + Close `4409`；会话 1 存活不受影响，`status overview` 收到 `O=654 B` 后收到 `E(seq=7, rc=0, o_truncated=0)` |
| 8 | 忘记 Web 密码恢复闭环（`factory web-reset`） | **PRODUCTION** | **PASS** | 修改 Web 管理员密码为新密码并确认默认密码返回 `401`；保持一条活跃 WebUI `/ws` 连接；**不携带 Cookie** 走离线 `rtkcon challenge` → `sign` → `exec --sig ... "factory web-reset"` 返回 `Web password reset to default / OK (rc=0)`；旧 WebUI `/ws` 立即收到 Close **`4401`** 被踢下线；默认密码恢复登录（`HTTP 200, default_pw:true`）；重置前后 `config gnss` 与 `config link` 输出逐字节一致 |
| 9 | PRODUCTION 全量命令集与自动 `factory` 权限 | **PRODUCTION** | **PASS** | 经 P-256 认证的 `/ws/console` 成功执行 `gnss status`、`net status`、`mqtt status`、`ntrip status`、`fence status`、`power status`、`radio status`、`ota status`、`factory`、`help`（22 行）全量命令，无 `locked` / `unavailable in production` 限制 |
| 10 | PRODUCTION 本地 UART0 只读隔离与并发无串权 | **PRODUCTION** | **PASS** | 板载 `/dev/ttyACM0` 上执行 `factory web-reset` 返回 `ERR locked (factory unlock <key>)`，`ota status`/`gnss status`/`radio wifi` 返回 `ERR unavailable in production`；与 `/ws/console` 5 次并发执行 `gnss status`（`kAdmin`）同时从 UART0 并发执行 3 次 `factory web-reset` + 2 次 `status sys`，UART0 的 3 次 `factory web-reset` 全部保持 `ERR locked`（零串权），2 次 `status sys` 全部 `OK`，无崩溃或乱序 |
| 11 | `L` 通道异步日志实时推送与无反馈环 | **PRODUCTION** | **PASS** | `rtkcon tail` 实时接收到真实 `ESP_LOG` 警告帧（`W (...) httpd_txrx: ...`），未触发发送→打日志→再发送的正反馈环 |
| 12 | 大输出 `gnss status` 背压截断标志与 4 KiB 零截断修复 | DEV / PROD | **PASS** | 2 KiB `O` 环时验证 `o_truncated=1` 正常上报且不死锁；扩容至 4 KiB 后在 `hil-dev-key`（`elf=65f5847b`）连续 3 次执行 `rtkcon exec "gnss status"`：耗时 `0.643 s / 0.606 s / 0.799 s`，完整输出 `2,947–2,950 B`（53 行，末尾 `OK`），`stderr` 为空（`o_truncated=0`） |
| 13 | Web OTA 联动：`B(5 OTA_PAUSED)` + 失败恢复 + `kOta` Close `1001` | DEV | **PASS** | ① 恶意 1 KiB OTA 触发 `HTTP 400 bad_image`，`/ws/console` 收到 `B(5 OTA_PAUSED)` 且会话存活可继续执行命令；② 真机 Wi-Fi OTA 升级至 `mt2g-idf`（38.91 s，`HTTP 200`）期间，`/ws/console` 依次收到 `B(5 OTA_PAUSED)` 与优雅关闭 Close **`1001`**，重启后自动确认 `app0 state=valid` |
| 14 | WebUI `/ws` 1 Hz 推流与 `/ws/console` 共存 | DEV / PROD | **PASS** | ① DEV：`web_load.py --stage status --duration 25` 与 `rtkcon shell --log-file` 并发，`/ws` 25/25 帧零缺失（`max_gap_ms=1130.6`、`uptime_jumps=0`），`rtkcon shell` 5/5 命令 `OK`；② PROD（开启 `NIST_OPTIM=y` 后）：`web_load.py --duration 20` 期间连续发起 3 次 `/ws/console` P-256 认证登录，`/ws` 20/20 帧零缺失（`max_gap_ms=1114.3`、`uptime_jumps=0`） |
| 15 | 30 分钟长稳共存拷机 | — | **NOT_RUN** | 本轮完成 25 s（DEV）与 20 s（PROD 含 3 次并发 P-256 登录）共存验证无互挤丢帧，未执行连续 30 min 长稳测试 |
| 16 | `ws_cli` 运行期栈 HWM 实测 | DEV | **NOT_RUN** | `sys tasks` 静态任务列表未收录 `ws_cli`；已由静态门禁 `G7d-stack-budget` 覆盖调用栈预算，实测 `httpd` 运行期 `stack_hwm=3,208 B`（5,120 B 栈，余量充裕） |

## 3. 资源与性能实测

### 3.1 堆内存与栈高水位（P2 v1.41，SN `1825L0001`）

| 场景 | 无线模式 | `heap_free` | `heap_min` | 说明 |
| --- | :---: | ---: | ---: | --- |
| 升级前基线（DEV `f649150`） | BT | 65,340 B (63.8 KB) | 57,888 B (56.5 KB) | 基线参照 |
| `hil-dev-key`（DEV） | BT | 64,552 B (63.0 KB) | 57,096 B (55.7 KB) | 相对基线仅 -792 B；`WebConsoleRuntime` 在 BT 模式 0 B |
| `hil-prod-key`（PRODUCTION） | BT | 71,944 B (70.2 KB) | 64,524 B (63.0 KB) | — |
| `hil-prod-key`（PRODUCTION，2 KiB `O` 环） | Wi-Fi | 76,852 B (75.0 KB) | 75,240 B (73.4 KB) | 远高于 40 KiB 要求 |
| `hil-dev-key`（DEV，4 KiB `O` 环 + `NIST_OPTIM=y`） | Wi-Fi | 68,980 B (67.3 KB) | 64,368 B (62.8 KB) | 远高于 40 KiB 要求 |
| `mt2g-idf`（默认 DEV，4 KiB `O` 环 + `NIST_OPTIM=y`） | Wi-Fi | 70,512 B (68.8 KB) | 65,488 B (63.9 KB) | `httpd stack_hwm=3,208 B`，`console stack_hwm=792 B`，`overruns=0` |

### 3.2 HIL 发现与修复（3 项）

1. **ESP32 上 ECDSA P-256 验签耗时 5.5 s 逼近 CPU0 TWDT**：
   - **现象**：冻结的 `sdkconfig.defaults`（FLASH2 精简）关闭了 `CONFIG_MBEDTLS_ECP_NIST_OPTIM`，实测 `psa_verify_hash` 单次耗时 **5.486 s**，在 `httpd` 线程触发 `E task_wdt: CPU 0: httpd`。
   - **修复**：在非冻结的 `RTK_main/sdkconfig.defaults.esp32` 中追加 `CONFIG_MBEDTLS_ECP_NIST_OPTIM=y`（其余 FLASH2 精简裁剪项全部保持关闭）。
   - **复测**：单次 P-256 验签降至 **0.428 s**（提速 **12.8×**，`connect=52 ms, recvN=3 ms, sign=3 ms, verify=428 ms, exec=79 ms`），Flash 仅增 **+1,920 B**（IRAM/DRAM +0 B）；连续 3 次并发登录期间 `/ws` 1 Hz 推流 0 丢帧、0 看门狗告警。
2. **`kOta` 重启未向 `/ws/console` 发送 Close `1001`**：
   - **现象**：`WebModule.cpp` 在 `onRebootRequested` 中对 `RebootKind::kOta` 提前 `return`，导致 OTA 重启时 `/ws/console` 表现为异常断链 `1006`。
   - **修复**：将 `scheduleConsoleGoingAway()` 移至 `if (kind == RebootKind::kOta) return;` 之前。
   - **复测**：真实 OTA 升级（38.91 s）期间 `/ws/console` 先收 `B(5 OTA_PAUSED)`，重启前收到优雅 Close **`1001`**。
3. **`gnss status`（~2.95 KB）突发输出在 2 KiB `O` 环触发截断**：
   - **现象**：2 KiB `O` 环执行 `gnss status` 稳定触发 `E(o_truncated=1)` 与客户端截断提示。
   - **修复**：将 `WebConsoleRuntime::kOutputBytes` 由 `2048U` 调整为 `4096U`（仅 Wi-Fi 模式 `BootArena` +2 KiB，BT 模式 0 B）。
   - **复测**：连续 3 次 `rtkcon exec "gnss status"` 全部完整输出 53 行（2,947–2,950 B，末尾 `OK`），0 截断。

## 4. 自动化门禁与单测

- `RTK_main/tools/ci/run_gates.sh --prefix mt2h --base main`（ESP-IDF v6.1.1）：**72 passed, 0 failed**（含 `G1-frozen`、全量主机/ASan/TSan、`G5-format`、`G5b-tidy`、`G6-doc_check`、`G6b-arch_lint`、`G6i-doc_sync`、DEV/PRODUCTION/NONE/ComNav/ExternalSpeak 全档位编译、`G3d-size-budget` / `G3d-size-budget-production`、`G7b`/`G7c`/`G7d`）；DEV `rtk_main.bin` 1,778,000 B（余量 10%）。
- `DeviceTool`（`feat/mt3-rtkcon-cli@a53be8f`）：`go test -race ./core/rtkconsole/... ./cmd/rtkcon/...`、`go test ./...`、`go vet ./...`、`go build ./cmd/rtkcon` 全部 **PASS**。

## 5. 白名单与预算变更

- 无新增 `heap`/`stack`/`volatile`/动态任务/`virtual` 白名单条目；未修改 `docs/frozen.sha256`、`ALLOWED_COMPONENT_DEPS` 与任何 `G3d`/`G7d` 预算阈值。

## 6. 收尾状态与遗留

- 设备当前运行默认空公钥 DEV 镜像 `mt2g-idf`（`app0 state=valid`, `elf=ef5ee987`），`app1` 保留 `hil-dev-key`（`state=valid`, `elf=65f5847b`），WebAuth 密码已恢复默认，业务 GNSS/4G/MQTT/NTRIP 配置完好。
- 遗留未覆盖项（`NOT_RUN`）：30 分钟长稳共存拷机、MT4 串口无交互物理线端实测（测试时主机未接 USB 串口适配器；已通过 `sys tasks` 实测确认无 `console` 任务且 `CONFIG_RTK_CONSOLE_UART_REPL=n`）。

## 7. MT4 增量真机验收（控制台精简、PRODUCTION 串口去交互与 coredump 开放）

实测镜像：`hil-prod-key`（`PRODUCTION` + `CONFIG_RTK_CONSOLE_UART_REPL=n` + `NIST_OPTIM=y` + 4 KiB `O` 环 + 临时测试公钥），`app0 state=valid`，`git=529b83e`，`elf=97c72930`；默认空公钥 PRODUCTION 构建 `mt4-prod` 镜像大小 **`1,741,968 B`**（较 MT4 前 `1,754,608 B` 在新增 `sys coredump` 的情况下净减 **`-12,640 B / -12.3 KB`** Flash，余量 `224,112 B`）。

| # | MT4 验收项 | 结果 | 关键实测证据 |
| :-: | --- | :---: | --- |
| M1 | `PRODUCTION` 关闭 UART0 REPL 任务 + `ws_cli` 运行期栈 HWM | **PASS** | `sys tasks` 仅列出 13 个活跃任务（无 `console` 任务、无 `not running` 行），实测 `ws_cli core=0 prio=2 stack_hwm=688 B`、`httpd stack_hwm=2,292 B`；Wi-Fi 模式 `heap_free=73,948 B (72.2 KB)`、`heap_min=72,252 B (70.5 KB)` |
| M2 | `PRODUCTION` `/ws/console` 开放 `sys coredump info` 与 `dump` | **PASS** | `sys coredump info` 输出现存 11,584 B 崩溃摘要（`task=main` + 5 级 backtrace）；`sys coredump dump` 导出 15,636 B Base64（65 行），`stderr=''` 零截断，解码后 11,584 B 与尾部 SHA-256（`7b0366e9aece5f61...`）逐字节一致 |
| M3 | 12 项裁剪命令在 `PRODUCTION` 全部拦截 | **PASS** | `alarm`、`rtcm stats`、`http status` 返回 `ERR unknown command`；`oled bench 1`、`power simbat 50`、`sys bufs`、`sys mem`、`factory unlock 1234`、`factory wl-clear`、`fence test 31.2 121.4`、`ind test led 100`、`bt status` 均返回 `rc=1` 与 `usage:` 拒绝 |
| M4 | 核心状态命令单屏精简输出 | **PASS** | 实测 `gnss status` 7 行、`net status` 5 行、`mqtt status` 4 行、`ntrip status` 3 行、`oled status` 3 行、`power status` 5 行、`status sys` 8 行，`config` 自动跳过已禁用 `debug` 节，`bt alarm tone` / `bt pair policy` / `factory` 均正常返回 `OK` |
| M5 | 物理 UART0 串口无提示符/无回显线端实测 | **NOT_RUN** | 本轮测试时主机未连接 USB 串口适配器（`/dev/ttyACM*` 无设备），待后续接上串口线补测 |
