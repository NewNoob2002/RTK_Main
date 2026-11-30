# O3：GNSS 报文目录 + 每型号默认输出表 + 控制台/网页同步（ADR-0023 G1/G2、§3.10）

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-o3，分支 `feat/o3-gnss-catalog`，基线 `main`（含合并提交 `7131787`：N2、M1 系列、O1、O2）。
- 依据：docs/adr/ADR-0023-gnss-output-layering.md §3.1–3.2（G1 模块配置速率、G2 驱动报文目录）、§3.6（读者侧 interval）、§3.10（控制台/网页）、§5 O3、§6 风险；参照实现 SparkFun RTK Everywhere（`~/Desktop/workspace/ESP32_PROJ/SparkFun_RTK_Everywhere_Firmware/Firmware/RTK_Everywhere`：`GNSS_UM980.h` umMessagesNMEA/RTCM 表、`settings.h` 各模块 MessageRates 数组与 254 = 应用默认值的约定）。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix o3`。
- **冻结文件**：只追加；若确需修改某个冻结文件，在报告中逐条说明理由，并在 `docs/frozen.sha256` 更新对应条目。不改 ADR、PROGRESS。
- 报告：docs/reports/O3-gnss-msg-catalog.md，最后单独一行输出完成标记 O3 加连字符加 FINISHED。
- **不要上板、不要 OTA、不要占用串口**；HIL 由调度方执行。
- 构建用独立 sdkconfig：`idf.py -B builds/o3-idf -DSDKCONFIG=builds/o3-idf/sdkconfig build`（DEV 与 Production 各一次）。

## 现状（关键位置）
- 驱动接口 `components/gnss/include/gnss/Receiver.hpp`：`navRatesHz(Model)` :174、`outputPeriodsMs(OutputMsg, …)` :177、`outputMask(Model)` :208、`buildOutput(OutputMsg, periodMs, Model, …)` :210；`OutputMsg` 固定枚举在 `components/gnss/include/gnss/Types.hpp`（GGA、SatsInfo、Heading、GST、RMC、GSA、GSV）。驱动在 `components/gnss/src/drivers/`（Unicore UM980/CM680、Ublox F9P、Comnav）。
- 输出配置 `main/data/GnssOutput.hpp`：`struct GnssOutConfig` :52，默认 intervals `{1, kDefaultSatsRate, 1, 1, 1, kDefaultGsaRate}` :70（`kDefaultGsaRate = -3` 即 3 s）。NVS `gnss/rate`、`gnss/gsv`、`gnss/out`。
- 设置键 `main/app/SettingsBackend.cpp`：`gnss.rate`、`gnss.out.*`（约 :379 / :420），字段固定。
- 网页 `main/web/ui/app.js:244-253`：`outField(n)` 硬编码报文列表与 `gnss.rate`。
- 控制台 `main/modules/gnss/GnssCmds.cpp`：`gnss rate`、`gnss out <msg> <rate>`（合法值 1/2/5/10/20 或 1/n）。
- O2 已完成：多读者 GNSS 输出环 `components/app_fw/include/fw/PriorityFanoutRing.hpp`，读者侧按周期跳过，`Pm` 取已应用 OutputPlan 的周期；spp_worker 直接拉取（`components/spp_server/SppServerTx.c`）。

## 要做
1. **驱动报文目录（G2，ADR §3.2）**：新增 `MsgDesc {id, name, cls (kNmea/kAsciiLog/kBinary/kRtcm), defaultPeriodMs, periodsMs (span), maxFrame, appType, sinks}` 与 `virtual std::span<const MsgDesc> catalog(Model) const noexcept`。UM980、CM680、F9P 三型号实现；目录为 constexpr 表，放在各驱动内，不含产品头。`outputMask`/`outputPeriodsMs` 改为由目录派生（保持对外行为，或给出迁移说明）；App 类型映射（GGA/RMC/GSA/GST/GSV/SATSINFOA/HEADINGA → app_ring 类型）由 `appType` 决定，不再依赖固定 `OutputMsg` 位置。
2. **每型号默认输出表（G1）**：照 ADR §3.2 的表：
   - UM980/CM680（秒）：GGA/RMC/GSA/GST 0.5，GSV 1，其余 0（关）；内部 BESTPOSB 0.5；基站 RTCM 1005/MSM4 1，1033 10。
   - F9P（ZED，按历元计）：GGA/RMC/GSA/GST 1，GSV 4。
   - LG290P 只留目录占位与默认 1，不要求驱动。
   模块速率是主要限速手段，固件不提高模块速率（§3.6）。
3. **NVS v2（§6 风险项）**：`gnss/out` 改为带版本的 `{id, periodMs}` 列表；首次读到旧格式时迁移（旧 intervals → 对应 id 的 periodMs，旧 GSA -3 → 3000 ms 等），迁移后写 v2；无记录或损坏回退到型号默认表。不同型号切换时，不在新目录中的 id 忽略并计数。主机测试覆盖：旧格式迁移、损坏、版本未知、型号切换、回滚（旧固件读 v2 的行为说明写在报告里）。
4. **设置键/控制台/网页由目录生成（§3.10）**：
   - 设置键 `gnss.out.<name>`（值为秒，0 = 关，`default` = 型号默认），列表来自当前型号目录。
   - 控制台：`gnss out` 列出当前型号目录（名称、当前周期、默认、可选周期）；`gnss out <name> <period|0|default>`；`gnss out defaults` 全部恢复默认。保留现有 `gnss rate`。
   - 网页：新增目录查询 API（返回当前型号的报文列表、可选周期、当前值、默认值），`app.js` 按返回动态生成行，删除硬编码 `outField` 列表；更新 web mock 让主机/离线预览可用。
   - 手机 0x04 订阅仍是会话级，不写 NVS；行为按 O2 现状。
5. **O2 遗留（小项，一并做）**：PHONE 读者订阅掩码为 0 时 spp_worker 不应反复调用拉取回调（HIL 实测空订阅 10 min 9,354 次、0 字节）。订阅从空变非空时由环写 notify 或订阅变更唤醒。加主机测试。
6. **可观测性**：`gnss status` 输出当前目录与已应用周期；`sys bufs` 不变。

## 验收
- 门禁全绿（DEV + Production）；报告给 ELF/BootArena 前后对比（目录为 flash 常量，DRAM 增量应接近 0，若有增量逐项说明）、冻结文件清单、NVS 迁移矩阵、HIL 复测命令清单。
- HIL（调度方执行，P2/CM680）：升级后旧 NVS 正确迁移（`config get gnss.out.*` 前后对比）；`gnss out` 列表与网页一致；默认 GGA/RMC/GSA/GST 0.5 s、GSV 1 s 下 Nav 显示正常；修改一项后重启保持；`gnss out defaults` 恢复；Nav 卫星页 10 min 最低堆 ≥ 40,960 B，drops/no_space 全 0；空订阅时 `spp.tx.pull calls` 不再持续增长。
