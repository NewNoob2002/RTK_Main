# N3 拉表后 NTRIP 串流恢复

基线 `50c762f`，工作分支 `fix/n3-ntrip-table-reopen`。目标为 ESP32 / ESP-IDF v6.1。

先接通逐槽诊断，再修改状态机和 NTRIP 槽位分配。N2b 的互斥语义继续生效。拉表先暂停串流，单个 `NtripClient` 随后为槽 1 解析源表。源表完成、失败或超时后释放槽 1，允许串流时重开槽 0。槽 1 的迟到通知不能结算槽 0 的打开操作，也不能通过 NetModule 回调改变串流解析器或释放槽 0 的发送缓冲。两个槽位共用原有 AT 命令队列。

## 改动文件和冻结清单

| 文件 | 改动 |
| --- | --- |
| `components/cellular/src/LinkFsm.cpp` | 逐槽诊断、打开失败后的清理顺序、迟到成功处理和期限复位。 |
| `components/cellular/include/cellular/LinkFsm.hpp` | 冻结公共头。追加可选诊断回调并调整私有故障记录所需声明。既有公开方法及回调签名沿用原契约。 |
| `components/cellular/include/cellular/Types.hpp` | 冻结公共头。追加诊断原因、数字码和计数，供线程安全快照传到控制台。 |
| `docs/frozen.sha256` | 按任务卡追加上述两个公共头的哈希。 |
| `main/modules/net/NetModule.cpp`、`NetModule.hpp` | 警告日志、源表槽 1 / 串流槽 0、回调归属和空闲槽位恢复。 |
| `main/modules/net/NetCmds.cpp` | `net status` 逐槽输出 `last_err` 和 `qiopen_dropped`。 |
| `test/cellular/TestLinkFsm.cpp` | 回归打开失败、旧关闭、迟到成功、L2 期限复位。 |
| `tools/main_host_check/MainHostCheck.cpp`、`CMakeLists.txt` | 在两种蓝牙策略的主机组合根运行真实 kNet 回归。 |
| `tools/main_host_check/GnssStreamCheck.cpp` | 调度方授权的范围例外。仅合并 `initTestApp` 函数签名的两行，修正基线遗留格式。 |
| `docs/reports/N3-ntrip-table-reopen.md` | 本报告。 |

异常日志示例为 `net: conn2 op=QIOPEN reason=qiopen_err code=563 fails=1 backoff_ms=2000`。诊断还覆盖 `cmd_error`、`closed_while_opening`、`qiopen_timeout`、`stale_qiopen_result_dropped`、`qiclose_fail`、远端关闭和应用层重试。数字码来自 QIOPEN、CME 或 CMS 应答，无数字码时显示 0。快照保留最近一次诊断，迟到 QIOPEN 结果按槽累计并在计数上限饱和。

## 状态转移

| 触发 | 修改前 | 修改后 |
| --- | --- | --- |
| 收到源表请求 | 停串流，源表复用槽 0。 | 停串流，源表用槽 1，仍由同一个解析器处理。 |
| 源表终止 | 关闭槽 0，重开同槽。旧源表的 `closed,0` 可撞上串流的 `kOpening`。 | 关闭槽 1，串流重开槽 0。迟到的 `closed,1` 只涉及槽 1。 |
| `kOpening` 命令失败、QIOPEN 非零、收到 `closed` 或等待结果超时 | 均进入 L1，只有结果超时要求先 QICLOSE。命令终结行与旧关闭可能分别计一次失败。 | 统一标记 `closeFirst` 后进入 L1。已被 URC 结算的打开不会被命令终结行重复计数。退避期满先 QICLOSE，再 QIOPEN。 |
| `kBackoff`、`kWantOpen` 或 `kIdle` 收到迟到 QIOPEN 成功 | 丢弃结果，模块侧可能保留已打开的 socket。 | 计数、记录并保留 `closeFirst`，下一次打开前释放槽位。 |
| 重开前的 QICLOSE 失败 | 进入 L2。 | 先记录 `qiclose_fail` 和数字码，再进入原有 L2。 |
| 承载恢复撤销正在打开的连接 | 转 `kWantOpen` 后仍显示旧的结果等待期限，进入 Ready 才重置。 | 转 `kWantOpen` 时清期限。进入 Ready 后仍在 AT 队列可用时立即提交。 |
| NTRIP `kError` 且 FSM 槽位已空闲 | 等待 FSM 通知，可能一直没有打开请求。 | 重试仍允许时用 `openConn` 重新登记。FSM 保留对在途打开和退避的控制，达到认证失败限制后停止重试。 |

## 主机回归

- 打开期间注入旧 `closed`，再给 AT 命令终结错误。验证只记一次失败，下一次 QIOPEN 前先 QICLOSE，并在首轮 L1 退避结束后打开成功。
- 先完成远端关闭后的清理，再在 Backoff 注入 `+QIOPEN: 0,0`。验证丢弃计数、诊断原因和重开前的第二次 QICLOSE。
- 注入 QIOPEN 563，验证数字码及 QICLOSE → QIOPEN 顺序。打开中触发 L2 时逐槽 `remain_ms` 立即归零。
- 经真实 kNet 回调、AT 引擎和 NTRIP 解析器执行串流 → 拉表 → 串流。分别在另一槽位打开时注入旧连接的关闭通知。两种主机链路策略均在源表完成后 2,000 模拟毫秒内恢复串流，恢复计数保持为零。同时验证空闲槽重开和认证失败停止重试。

把组合根回归移到仅含 `50c762f` 固件代码的隔离副本后，基线在打开槽 1、拉表完成和恢复串流的断言处失败。见 `builds/n3-logs/regression-baseline.log`。

## ELF 与 BootArena

基线和 N3 使用同一 ESP-IDF v6.1 / Xtensa GCC 15.2 及各自独立的 sdkconfig。ELF 段来自 `xtensa-esp-elf-size -A`。`net.block` 的申请值为 `sizeof(NetBlock)`，从 `BootBuffers.cpp.obj` 的 DWARF 取得。原始数据在 `builds/n3-logs/*.sections.log` 与 `*.net-block.log`。

| 段或产物，单位 B | DEV 基线 → N3（变化） | Production 基线 → N3（变化） |
| --- | ---: | ---: |
| `.dram0.data` | 53,499 → 53,515 (+16) | 53,115 → 53,147 (+32) |
| `.dram0.bss` | 45,192 → 45,192 (0) | 45,160 → 45,160 (0) |
| 静态 DRAM 小计 | 98,691 → 98,707 (+16) | 98,275 → 98,307 (+32) |
| IRAM vectors + text | 116,139 → 116,139 (0) | 116,139 → 116,139 (0) |
| `.flash.rodata` | 287,308 → 287,548 (+240) | 268,828 → 269,084 (+256) |
| `.flash.text` | 1,226,992 → 1,228,204 (+1,212) | 1,190,572 → 1,191,520 (+948) |
| `rtk_main.bin` | 1,684,368 → 1,685,840 (+1,472) | 1,629,088 → 1,630,320 (+1,232) |
| BootArena `net.block` | 3,820 → 3,852 (+32) | 3,820 → 3,852 (+32) |

蜂窝板正常启动的 BootArena 申请总量增加 32 B，申请块数和 kNet 栈配额相同。整机实际堆水位留待 HIL 测量。

## 验证记录

| 命令或检查 | 结果 | 证据 |
| --- | --- | --- |
| `ctest --test-dir builds/n3-cellular --output-on-failure` | **PASS** | 先验证仅有诊断的版本，再验证修复版本，均 5 套通过。 |
| `ctest --test-dir builds/n3-main_host_check -R ntrip_table --output-on-failure` | **PASS** | 两种蓝牙链路策略的原拉表用例与新回归共 4 项通过。 |
| `ctest --test-dir builds/n3-regression-baseline -R '^main_concurrent_ntrip_table_reopen$' --output-on-failure` | **FAIL（预期）** | 基线回归验证，只换测试，固件代码仍为 `50c762f`。 |
| DEV / Production 独立 sdkconfig 构建 | **PASS** | 门禁分别使用 `builds/n3-idf/sdkconfig` 和 `builds/n3-production/sdkconfig`。独立基线构建日志见 `builds/n3-logs/baseline-{dev,production}.log`。 |
| `sha256sum -c --quiet docs/frozen.sha256`、`git diff --check` | **PASS** | 冻结哈希与改动空白检查通过。 |
| `python3 -I tools/doc_check/doc_check.py --base 50c762f` | **PASS** | 检查 26 个改动函数，0 处不合格。使用本机已有的 lizard 1.26.1。 |
| 沙箱内 cellular ASan/UBSan 定向运行 | **FAIL（环境）** | LeakSanitizer 无法附加进程。完整门禁获准在沙箱外运行，保留原 sanitizer 参数。 |
| 修正基线格式前的完整门禁 | **FAIL（基线）** | 两轮均为 45 项通过、1 项失败。唯一失败为 `G5-format`，在 `50c762f` 独立源码副本上复现。 |
| `clang-format --style=file --dry-run --Werror tools/main_host_check/GnssStreamCheck.cpp` | **PASS** | 经调度方授权，将基线遗留的第 241 行函数签名合为一行。逐字节比对确认只有该处换行和缩进发生变化。 |
| `tools/ci/run_gates.sh --base 50c762f --prefix n3` | **PASS** | 46 项通过、0 项失败。普通及 ASan/UBSan 各 15 套主机门禁全部通过，组合根各 236 项通过。七个主固件配置、ESP32/ESP32-C3 纯组件测试固件、clang-tidy（174 个文件，0 条发现）、堆白名单与 CLI 隔离均通过。 |

全绿汇总见 `builds/n3-gates-final.log`。修正格式前的汇总日志为 `builds/n3-gates.log` 和 `builds/n3-gates-before-format.log`，原始格式错误见 `builds/n3-logs/G5-format.baseline-failure.log`。逐项日志在 `builds/n3-logs/`。

## HIL

**NOT_RUN**。调度方在 P2 完成连续五次拉表后每次 10 s 内恢复、无 L2、Nav App 源表刷新，以及现场 `last_err` 与 `remain_ms` 检查。工作树内的验证使用本地主机和目标编译，未上板、未执行 OTA、未连接串口。原始 HIL 日志缺少 QIOPEN 的结果码，现场 204 s 停顿的触发顺序仍待新日志确认。

N3-FINISHED

## Neon 复审修复（调度方）

复审见 `builds/n3-neon-review.md`，调度方逐条核实后修复：

| 编号 | 处理 |
|---|---|
| R1 | 主动关闭且远端 FIN、recv 未读时仍发 QICLOSE；`wantClose` 下 QIRD 收尾不再走 `connLost`。拉表结束不再记一次 L1。 |
| R2 | 主动 QICLOSE 失败保留 `closeFirst`，下次打开前重试 QICLOSE。 |
| R3 | 已取消（`wantClose`）的打开失败不计 `fails`、不进 L1/L2，转 kWantOpen + closeFirst 由下一轮 QICLOSE 收尾。 |
| R4 | `pollNtrip` 在 NTRIP kConnecting 且槽位被 FSM 静默回收为 Idle 时允许重新登记 `openConn`。 |
| R5 | 新增 `closeNotify`：仅 kOpen 槽位的主动关闭完成后通知 `onClosed`，避免重复通知。 |
| R6 | QISEND 失败先记诊断再回调 `onSendDone`。 |
| R7 | `recordConnIssue` 同槽同原因 1 s 内只上报一次日志，快照与计数照常更新。 |
| R8 | `notifyAllClosed` 清零各槽 `fails`。 |
| R10 | 主动关闭路径清 `dueMs`；拉表期间不受串流认证失败上限约束。 |
| R9 | 新增主机用例 `testActiveCloseWithRemoteFinSkipsL1`、`testActiveCloseFailureKeepsCloseFirst`、`testCancelledOpenFailureNotCounted`；前两项在 4229d9b 上失败，修复后通过（第三项为防回归）。 |

验证：`test_link_fsm` 80/80；完整门禁 46/46（`builds/n3-gates-r4.log`）。`LinkFsm.hpp` 为冻结文件，已同步 `docs/frozen.sha256`。HIL 见下节。

## HIL（2026-11-30，P2 整机，合并分支 hil/n3-o3-uirq）

- `ntrip table` 连续 8 次（新镜像 5 次 + 终版镜像 3 次）：每次拉表 63–65 个挂载点，约 0.5 s 内 `table->connecting->requesting->streaming`；结束时 `recovery level=L0 count=0`，`conn0 fails=0`。修复前（旧固件）同操作出现 `connecting->error error=link`、L1→L2。
- 观测一次 `conn0 op=QIRD reason=cmd_error code=0`（串流中），之后 60 s 未复现，RTCM 正常累计；未进入 L1。
