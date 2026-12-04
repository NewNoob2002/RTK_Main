# N5 只读复审报告（14e81ac 相对 0cb7425）

**Verdict:** Request changes（1 High，2 Low）

**范围：** `git diff 0cb7425..14e81ac`（分支 `hil/n5`，34 个文件，+499 / -84），对照任务卡 `RTK_main/docs/tasks/N5-gnss-sats-base-msgs.md` 与实现报告 `RTK_main/docs/reports/N5-gnss-sats-base-msgs.md`。未修改代码，未运行目标板 HIL / 烧录 / 串口连接，仅执行只读静态检查与 `sha256sum -c docs/frozen.sha256` 校验。

---

## 按严重度列出问题

### High

1. **`GnssLatestCache::snapshot()` 循环上界未扩大，新增两类统计恒为 0 且 `sys bufs` 漏打**（`RTK_main/main/data/GnssOutput.cpp:468`，联动 `RTK_main/main/modules/system/SystemBufferPeaks.cpp:174`，已确认）
   - **失败场景：** 本提交已将 `GnssLatestCache::snapshot()` 返回数组扩大至 `kGnssLatestTypeCount`（9，含 `kBaseInfo=7`、`kNavSat=8`），并在 `SystemBufferPeaks.cpp:174` 改为 `if (i < latest.size() && latest[i].cap != 0U)` 以跳过 `GSV(6)` 并打印 `BASEINFOA(7)` 与 `NAV-SAT(8)` 的 `latest_max`/`latest_oversize`/`query_oversize`。但 `GnssOutput.cpp:468` 循环仍写 `for (size_t i = 0; i < kGnssAppMsgCount; ++i)`（仅 0..5），导致 `snapshot()[7]` 与 `snapshot()[8]` 的 `len`/`cap`/`updates`/`oversizeDrops`/`queryOversize` 始终为 0。每次收到或超长丢弃 `BASEINFOA` / `NAV-SAT` 后，调用 `snapshot()` 读不到真实统计，且 `sys bufs` 恒跳过两者的 `latest_*` 诊断行。`GnssOutputCheck.cpp::testLatestCacheAndQueryCaps()` 未覆盖下标 6/7/8，故未被主机测试拦截。
   - **建议：** 将 `RTK_main/main/data/GnssOutput.cpp:468` 改为 `for (size_t i = 0; i < kGnssLatestTypeCount; ++i)`（`GnssCmdsStatus.cpp:168` 自身按 `kGnssAppMsgCount` 遍历，不受影响）；在 `GnssOutputCheck.cpp::testLatestCacheAndQueryCaps()` 增加 `kGsv(6)` 拒绝、`kBaseInfo(7)`（256 B / 257 B 超限）与 `kNavSat(8)`（3076 B / 3077 B 超限 / 读缓冲不足 `queryOversize`）及 `snapshot()` 断言。

### Low

2. **`UnicoreReceiver::catalog(Model::kUm982)` 在家族基类实例上落回 `kUm981Catalog`**（`RTK_main/components/gnss/src/drivers/UnicoreReceiver.cpp:376`，已确认）
   - **失败场景：** 未经 `forModel(Model::kUm982)` 直接在基类 `UnicoreReceiver` 上调用 `catalog(Model::kUm982)`（或 `outputMask(Model::kUm982)`、`buildOutput(OutputMsg::kBaseInfo, ..., Model::kUm982, ...)`）时，因基类 `caps(kUm982)` 不带 `cap::kHeading`，第 376 行 `model == Model::kUm980 ? kUm980Catalog : kUm981Catalog` 会返回 `kUm981Catalog`（缺 `BASEINFOA` 且 `SATSINFOA` 默认 0），与 `UnicoreReceiver::caps(kUm982)` 按 UM980 家族视角处理及变更前行为不一致。当前生产调用点（`Controller.cpp:201`、`GnssOutput.cpp:214`）均先调用 `forModel()`，不影响运行期。
   - **建议：** 将第 376 行改为 `(model == Model::kUm980 || model == Model::kUm982) ? std::span<const MsgDesc>{kUm980Catalog} : std::span<const MsgDesc>{kUm981Catalog}`，仅让 `UM981` 及未知型号走 `kUm981Catalog`。

3. **`UbloxReceiver::classifyFrame()` 边界条件与 RTCM 槽后移后的非零读回缺少直接单测**（`RTK_main/test/gnss/TestGnssClassify.cpp:156-159`、`RTK_main/tools/main_host_check/GnssOutputCheck.cpp:95-107`，已确认）
   - **失败场景：** `UbloxReceiver::classifyFrame()` 的短帧（`<16 B`）、0 星帧（`16 B`）、超长帧（`>3076 B`）、错误解码器及其他 UBX class/id 拒绝分支在 `test/gnss/` 独立测试中未覆盖（仅在 `GnssResetCheck.cpp:2354` 端到端验证了 3076 B 单例）；`UnicoreReceiver::classifyFrame()` 非 `unicore_hash` 解码器拒绝 `#BASEINFOA,` 同样未测。另外 `GnssOutputCheck.cpp:106` 仅对 `catalogPlanPeriod(cmPlan, catalogSlot(1005U)) == 0U` 做零值断言，未向 `extraPeriodMs[slot - kOutputMsgCount]` 写入非零 RTCM 周期并经 `catalogPlanPeriod` 校验首末槽（`1005U` 槽 13、`1127U` 槽 24），若后续槽位偏移改错不易立刻暴露。
   - **建议：** 在 `TestGnssClassify.cpp::testVendorFrames()` 补充 `UbloxReceiver::classifyFrame` 与 `UnicoreReceiver::classifyFrame` 的正/反/边界用例；在 `GnssOutputCheck.cpp::testOutputPlan()` 补充 `1005U`/`1127U` 非零周期写入 `extraPeriodMs` 后通过 `catalogPlanPeriod` 读回的断言。

---

## 重点项逐项核查

1. **目录 ID 与槽位：** `kBaseInfoId=12`、`kNavSatId=13`、`kCatalogNonRtcmCount=13`、`kLegacyOutputMsgCount=7` 与 `OutputMsg` 追加 `kBaseInfo=7`、`kNavSat=8` 映射互逆无冲突；`catalogPlanPeriod`、`makeOutputPlan`（`extraPeriodMs[0..3]` 对应槽 7..10）与 `GnssModule::makePlan`（`extraPeriodMs[4..15]` 对应 RTCM 槽 13..24）换算一致；`ControllerConfigure.cpp` 的 `catalogManaged` 与非 `catalogManaged` 两条路径及 CM680 `BESTPOSB`（`bestpos::kOutputBit = 1U << 7`）无回归；`GnssModule.cpp:598-605` 与 `BtLinkGnss.cpp:124-168` 保证 `0x05` 及原有六条手机消息行为不变，不会向手机误推 `kBaseInfo`/`kNavSat`。
2. **型号适用性：** UM980/UM982 的 `SATSINFOA` 3 s / `BASEINFOA` 5 s、UM981 保持 `SATSINFOA` 默认 0 且无 `BASEINFOA`、CM680 维持原状、ZED-F9P 新增 `NAV-SAT` 1 s（`defaultOutputPeriod` 不随 `rateHz` 缩放，1/2/5 Hz 分别下发 1/2/5 历元；`0x20910016` UART1 / `0x20910017` UART2 与 u-blox F9 HPG 文档一致）；`ControllerConfigure.cpp:310-318` 冷启动显式关闭 `NAV-SAT` 逻辑正确且由 `GnssResetCheck.cpp:2260-2265` 验证（见 Low #2）。
3. **帧分类与缓冲：** `BASEINFOA`（`kBaseInfoMaxFrame=256`）与 `NAV-SAT`（`kNavSatMaxFrame=3076`）均有 `static_assert` 约束不超过 `demux` 的 `4096 B` 上限；`GnssLatestCache` 槽偏移无重叠（总计 `4868 B`，新增 `3332 B`），App 环 `3072 -> 4096 B`（`+1024 B`，启动期合计 `+4356 B`）合理；超长帧按现有整帧丢弃并计数处理。存在 High #1 导致 `snapshot()` / `sys bufs` 统计遗漏。
4. **NVS / Web / mock / 测试：** `gnss/out` v2 保持版本与编码格式不变（`kBlobBytes = 106 B <= kMaxBlobKeyBytes = 128 B`，`sizeof(GnssOutConfig) = 100 B <= kMaxSlotBytes = 512 B`），旧 v2 读回与 v1 迁移兼容；Web `protocol.ts`/`settings.ts` 放行 `-`，`web_proto/Request.cpp` 接受 `gnss.out.nav-sat`，UM982 最坏全非默认基站目录帧实算 837 B（`< 1024 B`），`app.js`/`index.html.gz`（67720 B）与 `web_mock.py` 已同步；测试缺口见 High #1 与 Low #3。
5. **四个冻结头：** `sha256sum -c docs/frozen.sha256` 仅命中 `gnss/Types.hpp`、`Catalog.hpp`、`Receiver.hpp`、`drivers/UbloxReceiver.hpp` 四项，`docs/frozen.sha256` 未改动；四处变更均最小且为本任务必需。

FINISHED
