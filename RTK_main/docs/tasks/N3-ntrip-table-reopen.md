# N3：拉表后 NTRIP 串流重开卡死约 200 s（4G 槽位复用竞态 + 恢复诊断）

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-n3，分支 `fix/n3-ntrip-table-reopen`，基线 `main` `50c762f`（含 N2、M1 系列、O1、O2）。
- 并行任务：O3（`feat/o3-gnss-catalog`）同时在改 GNSS/设置/网页；本任务只动 `components/cellular`、`main/modules/net` 及对应测试，避免触碰 GNSS、设置键、网页，减少合并冲突。
- 门禁：`tools/ci/run_gates.sh --base 50c762f --prefix n3`。
- **冻结文件**：只追加；确需修改冻结文件时在报告中逐条说明理由并更新 `docs/frozen.sha256`。不改 ADR、PROGRESS。
- 报告：docs/reports/N3-ntrip-table-reopen.md，最后单独一行输出完成标记 N3 加连字符加 FINISHED。
- **不要上板、不要 OTA、不要占用串口**；HIL 由调度方执行。
- 构建用独立 sdkconfig：`idf.py -B builds/n3-idf -DSDKCONFIG=builds/n3-idf/sdkconfig build`（DEV 与 Production 各一次）。

## 现象（HIL 2026-11-30，P2 整机，4G 串流 mount 1624L0029）
```
[1960.646] ntrip: state streaming->idle
[1960.661] idle->connecting    [1960.831] connecting->requesting   [1961.031] requesting->table
[1961.257] ntrip: table done mounts=66
[1961.257] table->idle         [1961.282] idle->connecting
[1961.357] ntrip: state connecting->error error=link
... 22 s 后 ntrip status: state error / error link
[2113.928] net: phase ready->pdp_up ... L2      [2124.007] pdp_up->ready L0   [2124.543] ready L1
[2154.605] net: phase ready->pdp_up ... L2      [2164.683] pdp_up->ready L0
[2164.951] ntrip: state error->requesting      [2165.648] requesting->streaming
net status（约 2160）：recovery level=L2 count=25；conn0 state=want_open fails=0 remain_ms=144243；recv_dropped 1
```
- 一次 `ntrip table` 让差分中断约 204 s，经历两次 L2；第一次 L2（QIDEACT+重建 PDP）后 0 号槽位仍连续失败 5 次（2+4+8+16 s ≈ 2124→2154）才再次 L2。
- 固件不记录 QIOPEN 失败原因，失败根因未定。

## 现状（关键位置）
- `main/modules/net/NetModule.cpp`：`finishTable` :898 → `stopNtrip` :813（`closeConn(0)`、`ntripSlot=false`、`ntrip.stop()`）；`pollNtrip` :939 下一 tick 若 `wantStream` 立即 `openConn(0)`；错误时只有 `fsm.connOpen(0)` 才 `retryConn`，否则等 LinkFsm 的 `onOpened(true)`。`connOpened` :222 / `connClosed` :238。拉表与串流共用槽位 0。
- `components/cellular/src/LinkFsm.cpp`：`pollConns` :1580（QICLOSE / kCloseStale / QIOPEN / kOpening 超时设 `closeFirst`）；`onConnDone` :1678；`connFailed` :1747（kOpening 时回调 `onOpened(false)`，L1 退避 2 s→60 s，`l1FailToL2=5`）；`connLost` :1775；`openConn` :1791（仅 kIdle）；`closeConn` :1820；URC `+QIOPEN:` :1934（非 kOpening 时丢弃结果）；`+QIURC: "closed"` 在 kOpening 时走 `connLost`（:~1972）；`notifyAllClosed` :620（kOpening→kWantOpen 但不清 `dueMs`，导致 `net status` 显示 remain_ms≈150 s 的残留截止，`enterReady` :831 才重置）；`enterL2` :787。
- `components/cellular/src/NtripClient.cpp`：`connect` :161、`opened` :188、`closed` :200（Idle/Error 时忽略）。
- 控制台：`main/modules/net/NetCmds.cpp`（`net status`、`ntrip table|connect|disconnect|status`）。
- 测试：`test/cellular/TestLinkFsm.cpp`、`test/cellular/TestNtripClient.cpp`、`tools/main_host_check/MainHostCheck.cpp`（`phoneNtripTable` :4076 附近）。

## 怀疑机制（待日志证实）
caster 发完源表后主动断开；旧 socket 的 `+QIURC: "closed",0` 或模块侧尚未释放的槽位，在 25 ms 内同号槽位重开的 QIOPEN 期间到达 → 新连接被判失败（onOpened(false) → NTRIP kLink）；退避重开时第一次 QIOPEN 可能仍在模块里进行，其 `+QIOPEN: 0,0` 在 kBackoff 被丢弃，后续 QIOPEN 得到 563（socket 已占用）等错误，且该路径不设 `closeFirst`，不会先 QICLOSE。但第一次 L2 后仍失败 5 次，说明可能还有其它原因 —— 必须先补诊断。

## 要做
1. **诊断日志（先做）**：LinkFsm 每条连接失败/关闭路径打一条 `FW_LOGW`（走现有日志机制，cellular 组件若无日志接口则经 ConnEvents/回调或快照计数上报给 NetModule 打印），内容：槽位、操作、原因（`cmd_error` / `qiopen_err=<n>` / `closed_while_opening` / `qiopen_timeout` / `stale_qiopen_result_dropped` / `qiclose_fail`）、当前 fails 与退避 ms。被丢弃的 `+QIOPEN` 结果（状态非 kOpening）也要计数并记录。`net status` 每槽位增加 `last_err`（原因+码）。
2. **槽位隔离**：源表请求不再复用串流槽位 0，改用独立槽位（例如 1，`kConnSlots=3`），串流保持在槽位 0；或者若槽位方案不可行，拉表结束后等待槽位回到 kIdle 且静默 ≥1 s 再重开串流。在报告中说明选择与理由，同时保证拉表期间串流行为（ADR/N2 现状：拉表时是否暂停串流）有明确说明且不回退已有约定。
3. **`closeFirst` 统一**：任何在 kOpening 状态下的失败（QIOPEN 命令 ERROR、`+QIOPEN` 非零码、kOpening 收到 closed URC）都设置 `closeFirst`，重开前先 QICLOSE；QICLOSE 失败维持现有升级 L2 逻辑。
4. **迟到结果**：对于槽位处于 kBackoff/kWantOpen 时到达的 `+QIOPEN: id,0`（模块侧实际已连上），不得静默丢弃造成模块侧占用：至少标记该槽位 `closeFirst`，使下次重开先关闭。
5. **截止残留**：`notifyAllClosed` 把槽位退回 kWantOpen 时清 `dueMs`（或置为 nowMs），使 `net status` 的 remain_ms 正确，并确认不改变 `enterReady` 之后的重开时机。
6. **NetModule 恢复路径**：NTRIP 处于 kError 且 LinkFsm 槽位既不 open 也无在途打开（例如已回到 kIdle）时，`pollNtrip` 应能重新发起连接，不能依赖 L2 兜底；保持认证失败（`retry()` 为 false）时不重试的现有语义。
7. **主机测试**：
   - TestLinkFsm：kOpening 期间收到旧 socket 的 closed URC → 下一次重开前先 QICLOSE，并在一次退避内恢复 kOpen；kBackoff 期间到达的 `+QIOPEN: 0,0` → 标记 closeFirst；QIOPEN 返回 563 → closeFirst；notifyAllClosed 后 remain_ms 不残留。
   - MainHostCheck / NetModule 级：串流中触发拉表 → 拉表完成 → 注入迟到 closed URC → 串流在 ≤ 一次 L1 退避（约 2 s 模拟时间）内回到 streaming，不进入 L2；拉表使用独立槽位时，验证两个槽位互不影响。
   - 现有 cellular / NTRIP 测试全部保持通过。

## 验收
- 门禁全绿（DEV + Production）；报告给 ELF/BootArena 前后对比、冻结文件清单、改动的状态转移表（前/后）。
- HIL（调度方执行，P2 整机 /dev/ttyUSB0，OTA）：4G 串流中连续 5 次 `ntrip table`，每次 ≤10 s 回到 streaming、不出现 L2；若仍失败，日志中可直接读到失败原因与 AT 错误码；`net status` 显示 `last_err` 与正确 remain_ms；Nav App 拉挂载点列表一次后串流恢复正常。
