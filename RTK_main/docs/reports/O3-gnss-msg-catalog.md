# O3 GNSS 报文目录与输出配置

在 `feat/o3-gnss-catalog` 实施，功能基线为 `50c762f`，包含 O1/O2 合并提交 `7131787`。门禁的差异基线按任务卡固定为 `60b2218`。目标为 ESP32 / ESP-IDF 6.1。

## 交付

- GNSS 驱动声明 Flash 常量目录。UM980/UM981、UM982、CM680、ZED-F9P 及既有 K803 使用各自的目录，LG290P 提供只读占位。`outputMask()` 和 `outputPeriodsMs()` 由目录生成，保留原命令选择器与能力位编号。App 原帧路由及周期快照按目录的 `appType` 映射。
- UM980/CM680 的表内默认值为 GGA、GST、RMC、GSA 0.5 s，GSV 1 s，BESTPOSB 0.5 s。SATSINFOA、HEADINGA 仅在支持型号列出，默认关闭。ZED-F9P 的 GGA、GST、RMC、GSA 为 1 导航历元，GSV 为 4 导航历元。目录中的 GLL、VTG、ZDA 默认关闭。
- 基站在对应工作模式应用 RTCM 表。1005 和四星座 MSM4 默认 1 s，支持 1033 的机型默认 10 s。既有基站 RTCM/MSM 配置仍可使用，`gnss.out` 的显式覆盖优先，运行中的基站通过输出阶段下发变更。ZED-F9P 现有 HPG 1.32 MSGOUT 映射支持 1230，未提供 1006、1033 键。
- `gnss out` 和 `gnss status` 显示配置值、型号默认值、已应用值及选项。设置入口为 `config set gnss.out.<name> <秒|0|default>` 和 `gnss out <name> <秒|0|default>`，名称大小写均可。`gnss out defaults` 清除输出覆盖并恢复目录默认与适用的基站配置。`gnss rate` 继续以 Hz 设置导航频率。旧 `gnss out` 参数曾用 Hz，旧网页输出键曾用 ms，O3 两个入口统一为秒。
- WebSocket `{"t":"cmd","id":1,"name":"gnss.catalog"}` 返回 `model`、`ignored`、`periods` 和 `rows`。周期单位为毫秒，行格式为 `[用户覆盖, 型号默认, 已应用, 选项位图]`。用户覆盖为 `-1` 表示继承，选项位图索引 `periods`。网页从该响应生成控件，写入仍用 WebSocket `set`。共用周期字典使目录装入原有的 1 KiB 帧。
- SPP worker 仅在源发布可读事件后拉取。收到新订阅或匹配环写入会唤醒 worker，基站 RTCM 同样发布可读事件。长帧在预算不足时归还租约，后续等足够的在途额度。手机 0x04 保留会话级订阅和 O2 降采样，订阅本身不写 NVS，也不改变模块速率。

**CM680 GSA 差异**　驱动既有实机证据与主机回归记录表明 CM680 会拒绝亚秒 GSA，厂商接口协议 V1.2.8 §6.2.4 的示例使用 1 s。O3 保留 0.5 s 的目录目标，实际默认下发 1 s。控制台和网页都显示该差异，显式设置 0.5 s 会被拒绝。其余 CM680 默认周期按任务卡下发。

## NVS 迁移与回滚矩阵

`gnss/out` v2 为 `[版本 2, 项数, 项数组, CRC32]`。每项为 4 B 小端字，低 12 位为稳定 ID，高 20 位为毫秒，最多 23 项。显式 `0` 表示关闭，缺项使用默认。校验长度、CRC、ID、重复项及周期范围后才接收整个列表。

| 输入或操作 | O3 行为 | 主机证据 |
| --- | --- | --- |
| 有效 v1 | 转换六条旧 interval，旧 GSA `-3` 为 3,000 ms。旧 GGA/GST/RMC 的随定位频率值按已存的 `gnss/rate` 展开。卫星间隔与旧 `gnss/gsv` 合并为独立 GSV ID。首次识别接收机时写 v2。 | `gnss_output` 验证转换、P2 模拟启动、写回 v2 与应用周期 |
| 无记录 | 使用当前型号默认值。 | `gnss_output` 验证默认计划 |
| 截断、CRC 损坏、无效 v1、未知版本 | 读取失败，使用型号默认值。未知版本原记录保留至显式保存。 | `gnss_output` 验证拒绝与不部分赋值 |
| 型号切换 | 当前目录不认识的覆盖 ID 跳过并计数。保留原覆盖。适配整历元或周期限制时只对模块计划使用不快于请求的可用周期。 | UM980/CM680 互换计划、CM680 忽略 ID 计数、F9P 跨历元变更和冷启动 |
| 下发或写盘失败 | 执行器恢复已确认的配置和模块计划，NVS 保留旧值。 | F9P VALSET NAK、NVS 写失败注入及冷启动 |
| 回滚至 O2 | O2 只接收 8 B v1。读到 v2 时使用旧固件的输出默认配置。其 `gnss/rate`、`gnss/gsv` 仍可独立读取。O2 若保存输出配置会把该键写成 v1，再升级时重新迁移。 | v2 编码长度、版本与 O2 入口条件对照 |

## 冻结文件

| 文件 | 变更理由 |
| --- | --- |
| `components/gnss/include/gnss/Catalog.hpp` | 新公共目录契约，追加到冻结清单。 |
| `components/gnss/include/gnss/Receiver.hpp` | 追加目录、输出命令入口与计划槽位。RTCM ID 表前移以计算计划容量。 |
| `components/gnss/include/gnss/drivers/UnicoreReceiver.hpp` | 声明型号目录和目录命令。撤销已有输出掩码及周期域的重复覆写，改用基类派生。 |
| `components/gnss/include/gnss/drivers/UbloxReceiver.hpp` | 声明 F9P 目录和额外命令。旧掩码和周期域改用目录派生。 |
| `components/gnss/include/gnss/drivers/ComnavReceiver.hpp` | 既有 K803 输出能力也通过目录提供，移除重复掩码覆写。 |
| `components/settings/include/settings/Types.hpp` | 追加运行时 GNSS 设置键回调。 |
| `components/settings/include/settings/Service.hpp` | 目录后端启用时，遍历排除相同前缀的旧静态键。 |
| `components/spp_server/include/SppServer.h` | 更新对可读通知与预算不足时返回整条长度的约定。 |
| `main/def/GnssDef.hpp` | 追加已应用周期、忽略 ID 计数和定位频率，修正 App 周期字段说明。 |
| `docs/frozen.sha256` | 按任务卡更新上述文件的对应条目。 |

## ELF 与 BootArena

基线与 O3 都使用独立的 DEV 和 Production sdkconfig 构建。单位为 B。

| 段或产物 | DEV 基线 → O3（变化） | Production 基线 → O3（变化） |
| --- | ---: | ---: |
| `.dram0.data` | 53,499 → 53,851 (+352) | 53,115 → 53,467 (+352) |
| `.dram0.bss` | 45,192 → 45,192 (0) | 45,160 → 45,160 (0) |
| 静态 DRAM 小计 | 98,691 → 99,043 (+352) | 98,275 → 98,627 (+352) |
| IRAM vectors + text | 116,139 → 116,139 (0) | 116,139 → 116,139 (0) |
| `.flash.rodata` | 287,308 → 290,092 (+2,784) | 268,828 → 271,804 (+2,976) |
| `.flash.text` | 1,226,992 → 1,231,040 (+4,048) | 1,190,572 → 1,195,716 (+5,144) |
| `rtk_main.bin` | 1,684,368 → 1,691,552 (+7,184) | 1,629,088 → 1,637,552 (+8,464) |

目录、周期域和 LG290P 占位均为只读常量。目标 ELF 中四份已链接的型号目录共 2,268 B，位于 `.flash.rodata`。两档的静态 DRAM 都增加 352 B，约为基线的 0.36%。

- `DataCenter` 增加 184 B，其中配置 Slot 增加 84 B，状态 Slot 增加 96 B，余量为结构对齐。
- `GnssModule` 增加 152 B，其中控制器增加 72 B，当前输出覆盖增加 84 B，复用已确认 Slot 作为回滚来源省去旧副本 8 B，余量为结构对齐。
- 设置服务新增三个后端函数指针，共 12 B。其余 4 B 是组合根对齐。SPP 私有状态增加 4 B，由 BSS 段对齐吸收，段总量维持不变。

BootArena 台账来自基线与 O3 的 `boot_alloc_on`、`boot_alloc_trace_off` 主机用例。申请方、块数和大小一致。

| 主机配置 | 基线与 O3 申请字节 | 基线与 O3 实际字节 | 块数 |
| --- | ---: | ---: | ---: |
| Trace 开 | 37,440 | 37,680 | 15 |
| Trace 关 | 28,736 | 28,928 | 12 |

## 验证

| 命令或检查 | 结果 | 证据 |
| --- | --- | --- |
| `tools/ci/run_gates.sh --base 60b2218 --prefix o3` | **PASS** | 46 项通过，0 项失败。完整汇总在 `builds/o3-gates-complete.log`，逐项日志在 `builds/o3-logs/`。 |
| DEV 独立 sdkconfig | **PASS** | `idf.py -B builds/o3-idf -DSDKCONFIG=builds/o3-idf/sdkconfig build`，构建告警门禁通过。 |
| Production 独立 sdkconfig | **PASS** | `idf.py -B builds/o3-production -DSDKCONFIG=builds/o3-production/sdkconfig '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;configs/production.defaults' build`，构建告警门禁通过。 |
| 普通及 ASan/UBSan 主机套件 | **PASS** | 组合根各 234 项，SPP 各 48 项。包括 `pull_idle`、长帧预算与回复优先、GNSS v1/v2、写盘失败回滚和 Web 目录最大帧。 |
| 冻结哈希、格式、Doxygen、clang-tidy、运行时符号、NONE + Wi-Fi CLI 隔离 | **PASS** | clang-tidy 174 个翻译单元，0 条发现。 |
| `python3 tools/web_mock/web_mock.py --selftest`，另加 `--caps-cm680` 复跑 | **PASS** | 两档均覆盖目录查询、秒写入和恢复默认。 |
| `js140 --compileonly main/web/ui/app.js` | **PASS** | 网页脚本语法检查。 |
| 基线与 O3 `boot_alloc_on`、`boot_alloc_trace_off` 及目标 ELF 分析 | **PASS** | 基线和 O3 台账在 `builds/o3-baseline-boot-ctest.log`、`builds/o3-focused-ctest.log`，四档段表在各构建目录的 `elf-sections.txt`。 |

沙箱内首轮 LeakSanitizer 附加和网页 mock 回环套接字受限，最终验证在沙箱外按原参数执行。

## 调度方 HIL 复测

设备、OTA、串口及 HIL 均为 **NOT_RUN**。以下 P2 / CM680 操作由调度方执行。

1. 升级前记录 `gnss status`、`gnss out` 及 `config get gnss.out.gga`、`gnss.out.rmc`、`gnss.out.gsa`、`gnss.out.gst`、`gnss.out.gsv` 的值。升级后复查相同键和 `ignored_ids`。旧默认 GSA `-3` 对应 3 s，旧卫星开关和间隔共同决定迁移后的 GSV。
2. 打开网页配置页，对照 `gnss out` 的报文、已应用值、默认与选项。执行 `gnss out gsv 5`，重启后执行 `config get gnss.out.gsv`，应为 5。执行 `gnss out gsv default` 及 `gnss out defaults`，以 `gnss status` 核对 0.5 s 的 GGA/RMC/GST/BESTPOSB、1 s 的 GSV 和 CM680 已知限制下的 1 s GSA。
3. 连接 Nav 并打开卫星页 10 分钟。用 `gnss sats` 核对卫星页，通过 `sys heap`、`sys tasks`、`sys bufs` 记录最低堆、栈余量和队列计数。最低内部堆验收线为 40,960 B，`drops/no_space` 验收值为 0。
4. 保持 PHONE 已连接，关闭默认推送并取消全部会话订阅。通过 `gnss status` 确认掩码为 0，连续两次 `sys bufs` 取样确认 `spp.tx.pull calls` 停止增长。重新订阅 GGA，确认首条后续原句送达，`config get gnss.out.gga` 保持原值。

O3-FINISHED

## Neon 复审修复

复审见 `builds/o3-neon-review.md`。codex 修复中途额度用尽，调度方核对未提交 diff 后补齐并提交。

| 编号 | 处理 |
|---|---|
| R01 | `resolveOutputPeriod` 覆盖周期慢于目标型号全部合法周期时回退到最慢合法非零周期，不再返回 0 关闭语句；补 `GnssOutputCheck` 用例。 |
| R02 | 新增 `PendingApply::kOutRollback`：超时回滚时 Controller 仍在 kOutput，挂起到 kRunning 后再下发；补 `GnssResetCheck` 用例。 |
| R03 | UM98x 目录 BESTPOSB 默认关闭（可选保留）；BESTPOS 解码仅 CM680 默认启用；`OutputPlan.unlogBestPos` 仅在曾请求过时下发 UNLOG。UM98x 上的 BESTPOSB 语法与二进制解码待 HIL 验证。 |
| R06 | CM680 GSA 默认改为 1 s（CM680 只接受整秒），可写回 NVS。 |
| R09 | `catalogSlot` 调用点（状态命令、`fillCatalogStatus`、Web、按型号恢复）增加越界保护。 |
| R04 | 不处理：`writeBaseConfig` 置 `base_loaded_mask_` 是基站配置的预期行为，仅影响 legacy 迁移判定，HIL 时观察。 |
| R05 | 不处理：Web 乐观更新闪烁属 UI 体验，留 O3 后续 Web 打磨。 |
| R07 | 不处理：`kSetOut` 二进制命令沿用 v1 子集；完整 v2 表经控制台/Web 配置，后续协议扩展再议。 |
| R08 | 记入风险：状态结构增长带来的栈峰值在 HIL 时用 `sys bufs` 栈余量确认。 |
| R10 | 部分处理：R01/R02/R03 已补用例，其余覆盖缺口留后续。 |
| R11 | nit，不处理（LG290P 目录未在本产品使用）。 |

## HIL（2026-11-30，P2 整机 CM680，合并分支 hil/n3-o3-uirq）

- 首个合并镜像发现 `gnss out <name> <val>` 使 console_repl（3 KiB）栈溢出（打印 RTCM 行时 `stack overflow in task console_repl`，reset panic）：该路径同时持有两份 GnssStatus 与目录打印帧（`cmdGnssOut` 单帧 1,120 B）。修复：show/set/defaults 拆为 noinline 小帧，只传 applySeq/model；该链路栈估算 ~1,860 → ~900 B。
- 终版镜像：`gnss out GSA 2` / `default` / `gnss save` 循环 5 次无重启，console stack_hwm 792 B；NVS 迁移为 blob v2（34 B）；`gnss out` 目录与网页 Receiver output 逐项一致（GSV 覆盖 5 s、RTCM 流动站 applied=0）。
- 15 次设置写入期间 `uart.gnss fifo_ovf=0`（配合 CONFIG_UART_ISR_IN_IRAM），最低堆 48,648 B。
- 网页排版问题（NTRIP 标签截断、输出行宽度不齐、流动站显示 RTCM）转 W1 卡。
