# N8 Nav LTE 页首查预热与缩短首等

## 背景

- 出厂状态（4G 关闭，`navProbeAllowed=true`）下进入 Nav LTE 页，首屏显示 SIM「Not Insert」、信号 0；点 Next 再返回后正常。
- 0x09 现状（N2f，`3bbb617`）：Nav QUERY → `GsmReadMode::kProbe` → `NetModule::requestNavProbe()` 上电进入待机采样；未采样时延迟应答，`kGsmProbeWaitMs = 5000U`（`components/link_core/services/PhoneCompatService.cpp:351`）到时回当前快照。判断逻辑在 `BtLinkModule::onReadGsm`（`main/modules/bt_link/BtLinkModule.cpp:~286`），采样完成标志 `standbySampled` 由 `LinkFsm` 在 kStandby 下 `Op::kRegCsq` 成功后置位（`components/cellular/src/LinkFsm.cpp:521`）。
- 台架实测（SN 1826M0056，EC600U 冷启动）：PWREN 后约 5.6 s SIM ready，约 7.6 s 首个有效 CSQ；待机首个 CSQ 可能为 99。
- adb 实测 Nav（com.singularxyz.singularnav v2.0.0）：LTE 页打开发一次 0x09，约 2.57–3.06 s 后重发一次，之后页面停留期间不再查询；5.67 s 才到的应答被忽略。即 Nav 对首查的耐心约 2.5 s（重发前）到 5 s。现固件对重发立即回快照（sim unknown→0，csq 99→0），所以显示 Not Insert / 0。
- 已预热（待机已采样）时 LTE 页立即显示 READY / 23。

## 方案（用户选定：B + 缩短首等）

1. **会话预热**：PHONE 会话收到第一帧 Nav 帧（`appKindFromSender(sender) == AppKind::kNav`，`components/link_core/include/core/Types.hpp:50`，冻结，只读不改）时，若满足与 0x09 相同的条件（`cfg.available && !cfg.enable && cfg.navProbeAllowed && net.present()`），调用 `requestNavProbe()`。每个会话只触发一次；Survey 会话、报警器会话不触发。触发点由实现选择（LinkService 分发入口 / PhoneCompatService / BtLinkModule 回调），须不改冻结接口，或在报告中说明需 Architect 批准的冻结改动。
2. **缩短首等**：`kGsmProbeWaitMs` 改为 **2400 ms**（短于 Nav 约 2.57 s 的重发间隔，Nav 能收下首查应答）。到时仍未采样则回快照（现有行为）。
3. 待机时长与静默规则不变：`kNavStandbyMs = 5 min`、`kNavProbeQuietMs = 5000`（`main/modules/net/NetModule.cpp:54-55`）；预热走同一个 `requestNavProbe` → `postNavProbe` 合并路径，不新增上电路径。主动关闭 4G（`navProbeAllowed=false`）、DEV `net power off`、电源策略不允许时不得上电。
4. 已知剩余情况（写入报告与协议说明，不在本卡解决）：连上后约 6 s 内就打开 LTE 页仍会首屏错一次。

## 要求

- 不改 0x09 线上格式；不改 Survey 行为。
- 预热在 kLink 内只做非阻塞投递；会话断开/重连按新会话再触发一次（受 `kNavProbeQuietMs` 合并）。
- 4G 开启（`cfg.enable`）时预热为空操作。
- 同步文档：`docs/reports/N2f-lte-nav-standby.md` 不改历史，改在 `docs/protocol/phone_protocol.md` 0x09 说明、相关 ADR（ADR-0021 Nav 待机段）写新行为；冻结文件改动须重算 `docs/frozen.sha256` 并在报告中列出（由 Architect 复核）。

## 测试

- 主机：Nav 首帧触发一次预热（非 0x09 命令也触发）；同会话第二帧不再触发；Survey sender 不触发；4G 开启 / `navProbeAllowed=false` / 未在位不触发；新会话再次触发；0x09 首查在 2400 ms 前采样完成则带值应答，超时回快照。常规 + ASan/UBSan（`tools/ci/run_gates.sh`）。
- Web 测试（若涉及）、`idf.py build` 零告警、冻结校验；记录 app/DRAM 变化。

## HIL（单独派发）

台架 `/dev/ttyACM0`（SN 1826M0056，先 `sys info` 核对；`/dev/ttyUSB0` 不是台架，禁止访问）；手机 adb 驱动 Nav（AN6B025327000816）。

1. 出厂状态（`freset yes` 或 net.enable=0 且 navProbeAllowed=true）：Nav 连接后等 ≥ 10 s 再进 LTE 页 → 首屏 SIM READY、信号非 0；串口日志确认连接时已上电待机。
2. 连接后立即（≤ 3 s）进 LTE 页：记录首屏结果与 0x09 应答时刻（预期 2.4 s 内回快照或带值；记录 Nav 是否收下）。
3. Survey App 或 sender≠0 连接：不上电。
4. 4G 主动关闭（navProbeAllowed=false）：Nav 连接不上电。
5. 待机 5 min 后自动断电；再次连接重新预热。
6. 堆/栈：BT 空闲与 PHONE 会话低水位与 main 对照。

测试结束恢复台架：net.enable=1、可用 APN、NTRIP 关闭或按测试前状态。

报告：`docs/reports/N8-nav-lte-prewarm.md`（实现）、`docs/reports/HIL-n8.md`（HIL），最后一行 `FINISHED`。
