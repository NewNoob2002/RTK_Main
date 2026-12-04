# N8 复审：Nav LTE 会话预热 + 0x09 首查等待 2400 ms

- 复审对象：`git diff 8901269..HEAD`（单提交 `3eeec8a`，10 文件 +464/−5）
- 对照依据：`docs/tasks/N8-nav-lte-prewarm.md`、`docs/reports/N8-nav-lte-prewarm.md`、`docs/protocol/phone_protocol.md`、`docs/adr/ADR-0021-cellular-ec600u.md`
- 方式：只读静态审查 + 在本机重跑既有构建产物与主机测试；未修改源码、未提交、未接触硬件
- **结论：Approve**（0 High / 0 Medium / 4 Low / 3 Nit，均不阻塞合并）

## 1. 本次实际执行的验证

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 冻结接口 | `sha256sum -c docs/frozen.sha256` | 168 项全部 OK |
| 空白/冲突标记 | `git diff --check 8901269..HEAD` | 无输出 |
| 格式 | `clang-format --style=file --dry-run --Werror`（5 个改动 C/C++ 文件） | 无输出 |
| 函数契约 | `python3 -I tools/doc_check/doc_check.py --base 8901269` | 改动函数 4 个，不合格 0 个 |
| 固件体积 | `xtensa-esp-elf-size builds/n8-baseline/rtk_main.elf` vs `builds/n8-host-idf/rtk_main.elf` | text 1324517→1324737（+220）、data 372257 不变、bss 45328 不变 |
| 服务层主机测试 | `./builds/n8-host-services/test_phone_compat` | 10 tests / 0 failures（含 `testGsmProbeWaitWindow`） |
| 主机构建检查（并发策略） | `main_concurrent nav_lte_prewarm` | PASS |
| 主机构建检查（抢占策略） | `main_preempt nav_lte_prewarm` | PASS |

体积数据独立印证了实现报告「+220 B flash / +0 静态 DRAM」：`navPrewarmed` 落在 `SessionEntry` 既有对齐填充内（`main/modules/bt_link/BtLinkModule.hpp:286`）。

**未复核**（需重新编译全量或硬件，报告结论与我复核部分不矛盾）：45 套主机测试全量、ASan/UBSan、10 个 IDF 变体零告警、HIL-1..6（报告已如实标记 NOT_RUN，任务卡说明 HIL 另行派发）。

## 2. 发现

### Low

**L1 门控条件重复实现，存在漂移风险**
`main/modules/bt_link/BtLinkModule.cpp:296` 与 `main/modules/bt_link/BtLinkSessions.cpp:221-222` 各自逐字实现同一组四条件（`cfg.available && !cfg.enable && cfg.navProbeAllowed && net.present()`）。
失败场景：后续若 0x09 路径新增门控（例如 NTRIP 在途时禁止预热），改动者只改一处，预热与 0x09 行为分叉，且这种分叉只会在真机上表现为「偶发上电」或「偶发不预热」。
建议：抽一个 `bool BtLinkModule::navProbeGated(const NetConfigView &cfg) const noexcept`，两处共用。

**L2 `navPrewarmed` 在门控之前置位，且置位即终态**
`main/modules/bt_link/BtLinkSessions.cpp:219` 先置 `navPrewarmed = true`，再在 `220-222` 判断门控；请求若被 kNet 的静默窗或断电冷却（`rt.fsm.canProbe()` 为假）合并丢弃，本次会话不再重试。
失败场景：Nav 在待机窗口到期、模块正在 QPOWD 的约 2 s 内连上，首帧预热请求被 `NetModule.cpp:706` 的 `canProbe` 拒绝；此后即使模块已冷却、用户再打开 LTE 页，本会话也不会预热，首屏仍会错一次。
建议：至少把「置位即终态」写进注释；若想消掉该窗口，可改成仅在门控通过后置位，或允许在 `requestNavProbe` 未被 kNet 消费时由下一次 Nav 帧重试（需要邮箱回执，成本较高，可留 TODO）。

**L3 `sessionRecord` 命中陈旧条目时不复位 `navPrewarmed`**
`main/modules/bt_link/BtLinkSessions.cpp:177` 在 `sessionFind(handle)` 命中时直接返回，只有 `sessionForget()`（`:169`）和新建条目（`:190`）会清标志。
失败场景：SPP 的 CLOSE 事件丢失（`stats.evtDropped` 计数存在），SDK 复用同一数字句柄重连 → 陈旧条目被复用、`navPrewarmed` 仍为 true，重连后不再预热；同一路径下 `addr`、`sink->bind`、`demux` 也都未重置，本会话可能整段无响应。这是 N8 之前就存在的条目复用风险，N8 只是让它多了一个可观测后果。
建议：`sessionRecord` 命中既有条目时校验 `addr` 是否一致，不一致则先 `sessionForget(handle)` 再登记。

**L4 待机窗口起点由「打开 LTE 页」变为「BT 连接」**
`maybePrewarmNavLte` 在首帧即请求待机，`kNavStandbyMs`（5 min）从连接时刻起算（`NetModule.cpp:708`）。
失败场景：连接 6 min 后才打开 LTE 页，模块已回到断电态，`canProbe` 处于冷却/需重新上电，首屏拿到的是未采样快照。该场景在 N2f 下同样失败（5 s 等待也等不到采样），**不是回归**，但与文档里「已知剩余情况：连接后约 6 s 内」的表述不完全等价，容易让后来者误判。
建议：在 `phone_protocol.md` 的「已知剩余情况」补一句「待机窗口自 PHONE 会话建立时起算，超过 5 min 后再打开页面仍需重新上电，首屏可能错一次」。

### Nit

**N1 N2f 报告仍写「最多 5 秒」**
`docs/reports/N2f-lte-nav-standby.md:7` 与新的 2400 ms 冲突。任务卡明确要求不改 N2f 历史，故仅作提示：可在 N8 报告或 `phone_protocol.md` 里显式标注「N2f 报告中的 5 s 已被 N8 取代」，避免读者按旧值排查。

**N2 `kGsmProbeWaitMs` 注释只解释了上界来源**
`components/link_core/services/PhoneCompatService.cpp:351` 的注释解释了「短于 2.57 s 重发间隔」，未写明「到点后按 `kSnapshot` 应答」这一语义，而后者才是「等待不可能超过 2400 ms」的依据（`:358`）。建议补半句。

**N3 命名与调用点不完全对应**
`maybePrewarmNavLte` 在 `SessionSink::onFrame` 对所有产品帧无条件调用（`:69`），过滤在函数内部完成。若强调「首帧」语义，可命名为 `maybePrewarmNavLteOnFirstFrame`；纯口味，可不改。

## 3. 重点问题逐项答复

1. **预热触发条件是否与 0x09 一致** — 一致。`BtLinkSessions.cpp:221-222` 的四条件与 `BtLinkModule.cpp:296` 逐字相同；差异只在时机（首帧 vs 用户打开页面时），这正是任务卡的目标。
2. **每会话仅一次、复位是否正确** — 是。`sessionForget()`（`:169`）与新建条目（`:190`）都复位；`SessionEntry` 按句柄查找（`sessionFind`），关闭后 `handle=0`，因此句柄复用不会串标志。主机用例 `nav_lte_prewarm` 第 6 项（关闭句柄 1 后重开同一句柄）实证了该路径。残余风险见 L3。
3. **`kPending`→`kPhone` 转换时首帧是否漏/重** — 不存在该转换。`LinkManager.cpp` 中 `kPending` 只出现在 `:235`（进入）、`:316`（非 HELLO 帧直接 kick）、`:341`（超时），没有任何 `kPending → kPhone` 迁移；`kPhone` 在 `onOpen` 当场确定（无在线手机时的第一条规则）。预热在 `onFrame` 内、`linkService().onData()` 之前执行（`:69-70`），此时角色已就绪，故首帧既不漏也不重复。`kPending` 会话被 `:216` 的角色判断挡掉，不会误触发。
4. **Survey / 报警器是否触发** — 不触发。`core::appKindFromSender` 仅把 `0x00` 判为 `kNav`（`components/link_core/include/core/Types.hpp:50`）；报警器会话角色为 `kAlarm`，被 `:215` 挡掉；Survey 首帧（`sender == 0x02`）由主机用例第 1 项覆盖。
5. **kLink 线程安全与非阻塞** — 满足。`requestNavProbe()` 只置一个原子位（`main/modules/net/NetMailbox.hpp:130-136`，单 `exchange` 消费）；`netConfig.read()` 是互斥保护的定长拷贝，与既有 `onReadGsm`（`BtLinkModule.cpp:291`）完全同一模式；调用点位于 kLink 的 `drainRx → drainSession → feedOne → demux feed`（`BtLinkSessions.cpp:385/368/330`）路径，帧已通过 demux 的 CRC/长度校验；无堆分配、无等待、无跨任务共享状态。
6. **requestNavProbe 与静默窗/待机交互（是否重复上电或延长待机）** — 都不会。预热与随后的 0x09 `kProbe` 落到同一个原子位，同一轮 `poll` 只 `take` 一次（`NetModule.cpp:694`），只产生一次待机决策；已处于待机时，`freshProbe` 为假只刷新 `lastNavProbeMs`，`standbyUntilMs` 不被改写（`:706-708`），因此既不延长窗口也不重复上电。4G 开启、`devOff`、低电禁止、`navProbeAllowed=false` 时 `:701` 直接把 `standby` 置 false，与「主动关闭不唤醒」一致。
7. **2400 ms 首等与已延迟查询（`gsmProbeWaiting`）** — 正确。`pollGsmProbe` 到点切 `kSnapshot`（`PhoneCompatService.cpp:358`），而 `kSnapshot` 恒有 payload，故等待不可能超过 2400 ms；等待期间的重发查询走 `kSnapshot` 立即应答，且不重置 `gsmProbeSinceMs`（`:393-399`）；断开时 `cancelGsmProbe` 清标志（`:372-375`）；延迟应答保留应答额度（`holdCredit = true`，`:399`）。
8. **主机测试是否真正覆盖** — 是。服务层 `testGsmProbeWaitWindow` 覆盖 0 / 2399 / 2400 ms 边界、32 位回绕、等待中重发、SET 打断；`nav_lte_prewarm` 覆盖 9 类场景（Survey 首帧、报警器、`kPending`、4G 开启、`navProbeAllowed=false`、`available=false`、`present=false`、非 0x09 首帧、第二帧不重复、新会话再触发、静默窗合并、2399/2400 边界），且 `CMakeLists.txt` 的 `foreach(policy concurrent preempt)` 使两种策略都注册并执行——我已分别跑通。
9. **`frozen.sha256` 仅 `phone_protocol.md` 变化是否合理** — 合理。冻结清单（168 项）只含 ADR-0002..0014，ADR-0021 不在其中，故修改 ADR-0021 无需重算；`phone_protocol.md` 在清单内且哈希已同步更新，`sha256sum -c` 全通过。未新增/删除冻结条目。
10. **文档一致性** — `phone_protocol.md`（N2f/N8 小节）与 ADR-0021 §2.5 的表述与实现一致：5 s 静默窗、5 min 窗口不延长、2400 ms、每会话一次、Survey/报警器排除、已知剩余情况。N2f 报告按任务卡要求保留历史（见 N1）。

## 4. 建议的 HIL 补充项（不阻塞合并）

- 每次 Nav 连接都会让模块上电最多 5 min，实现报告未量化功耗与 PWRKEY 次数影响；建议 HIL-5 同时记录一个连接周期的电流积分与上电次数。
- 连接超过 5 min 后再打开 LTE 页的首屏行为（L4）。
- 连续快速断开/重连 3 次，确认静默窗合并后只发生一次上电。

## 5. 结论

**Approve**。改动面小且集中（一个标志位 + 一处回调 + 一个常量），预热门控与既有 0x09 路径完全一致，会话复位点齐全，`kLink` 侧严格非阻塞，主机测试对两种链路策略都真实执行且通过；Low/Nit 均为可维护性与边界语义问题，建议在后续清理中处理 L1/L2，并在文档中补记 L3/L4。

FINISHED
