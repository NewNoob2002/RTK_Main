# M1b：蓝牙模式堆 HIL 实测与 M1 预计的差距排查

分支 `feat/m1b-heap`，基线 `cf02711`（`feat/n2-ntrip` HEAD，已含 M1 合并 `b9c562e`），目标板 P2 v1.41。任务卡 `docs/tasks/M1b-bt-heap-hil-gap.md`。**本任务未上板、未触碰 `/dev/ttyUSB0`、未 OTA**；所有运行期数字均来自任务卡转述的 HIL（2026-11-28）或推算，已逐项标注。

> **口径**：文中"静态实测"= 本工作树构建产物（ELF/`sdkconfig.h`/`idf.py size`）或源码可直接读出的事实；"运行期推算"= 由静态事实推理得出、需调度方上板验证的数值；"HIL（任务卡转述）"= 任务卡给出的整机读数。**没有任何推算被写成实测。**

## 1. 结论摘要

1. M1 报告对 DEV 的预计增益为 **+20,624 B**（预计 free ≈ 40.1 KB）；HIL 实际 free 由 18.5 → 27.2 KB，只增 **+8.7 KB**，缺口 ≈ **11.9 KB**。
2. M1 的全部削减项都是**静态分配**（BootArena 块、任务栈、驱动缓冲、sdkconfig 栈），其增益与场景（4G / NTRIP / Nav）无关，在 before/after 同场景对比里会相互抵消。因此"M1 推算漏掉 4G/NTRIP/Nav 运行期消耗"**不能**解释增益缺口（它只能解释绝对值与 M1 基线 19.5 KB 的 ≈1 KB 偏差）。已核实 BT 模式下 4G 走 AT 通道，没有 lwIP/PPP/esp_netif（见 §3.3），不存在被漏算的 PPP 堆。
3. **已找到一个静态可证实的原因（6,144 B）**：被 `.gitignore` 忽略的根 `sdkconfig` 过期。ESP-IDF 只在 `sdkconfig` 不存在时才套用 `sdkconfig.defaults`，所以 M1 追加到 `sdkconfig.defaults` 的 8 项在沿用旧 `sdkconfig` 的构建里**完全不生效**，恰好丢失 BTU/BTC/esp_timer/console 栈与 DEV 文本日志环的 6,144 B。`RTK_Main-n2` 工作树（HEAD 同为 `cf02711`）的根 `sdkconfig` 正是这种状态，它的 `builds/n2ev-idf`（`rtk_main.bin` 构建于 M1 合入之后 01:43:37）的 `config/sdkconfig.h` 里仍是 BTU 4352 / timer 3584 / log ring 4096。**调度方实际刷写的镜像是否来自过期 sdkconfig 未能核实**，需 §5 的命令确认。
4. 扣除这 6,144 B 后，预计增益 14,480 B，与实测 8.7 KB 仍有 **≈5.8 KB 未能归因**；静态手段无法再缩小，需要 §5 的 HIL 数据（尤其是 `sys mem` 的 BootArena 台账与分阶段 `sys heap`）。
5. 本次实施：只读诊断（`sys mem` 编译期配置指纹、`sys tasks` 增加 BT/系统任务栈余量）、过期 `sdkconfig` 门禁脚本并接入 `run_gates.sh`、控制台 TX 环 2 KB → 1 KB（堆 **-1,024 B**）。
6. 距 40,960 B 的剩余缺口评估见 §7：DEV 镜像在所有已实施 + 零 ADR 变更项之后仍明显不足，须靠"修复过期 sdkconfig + Production 档 + 经 ADR 评审的缓冲下调"才可能达标。

## 2. 差距归因表

M1 增益拆分取自 `docs/reports/M1-bt-mode-heap-reduction.md` §3；"增益缺口"为预计与实测之差。

| # | 项目 | M1 预计增益 (B) | 本次判断的实际落入镜像 (B) | 对缺口的解释 (B) | 性质 | 依据 |
|---|---|---:|---:|---:|---|---|
| 1 | 过期根 `sdkconfig`：`BT_BTU_TASK_STACK_SIZE` 4352→3072 | 1,280 | 0 | 1,280 | **静态实测**（文件）+ 镜像来源**待确认** | `RTK_Main-n2/RTK_main/builds/n2ev-idf/config/sdkconfig.h` 仍为 4352 |
| 2 | `BT_BTC_TASK_STACK_SIZE` 3072→2304 | 768 | 0 | 768 | 同上 | 同上（3072） |
| 3 | `ESP_TIMER_TASK_STACK_SIZE` 3584→2560 | 1,024 | 0 | 1,024 | 同上 | 同上（3584） |
| 4 | `RTK_CONSOLE_STACK_SIZE` 4096→3072 | 1,024 | 0 | 1,024 | 同上 | 同上（4096） |
| 5 | `RTK_LOG_RING_BYTES` 4096→2048（BootArena `log.ring`） | 2,048 | 0 | 2,048 | 同上 | 同上（4096） |
| 6 | `BT_SMP_MAX_BONDS` 15→6、`SCO_DATA_PATH` PCM→HCI | 0（M1 未计） | 0 | 0 | 同上 | 同上；M1 未将其计入收益 |
| | **小计（sdkconfig 过期）** | | | **6,144** | | `tools/ci/check_sdkconfig_fresh.py` 对该文件报 8 项不一致 |
| 7 | 其余 M1 项：`gnss.latest` -4,608、`web.rt` -2,192、栈/trace.ring -5,120、UART2 -2,560 | 14,480 | 14,480（若镜像含 M1 代码） | 0 | 静态（代码） | M1 报告 §3；这些随 M1 代码合入而生效，与 `sdkconfig` 无关 |
| 8 | **未归因** | | | **≈5,800** | 运行期**推算**（无数据） | 见下文候选与 §5 命令 |
| | 合计缺口 | | | ≈11,900 | | 预计 +20,624 对 HIL +8,700 |

### 2.1 未归因 ≈5.8 KB 的候选（均为推算，未证实）

| 候选 | 估计量级 | 证据状态 | 如何区分 |
|---|---|---|---|
| "before"与"after"两次 HIL 并非只差 M1（如 before 镜像含/不含 N2e、不同 `sdkconfig` 或不同 BootArena 值） | 任意 | 未知 | `sys mem` 的 BootArena 台账：`gnss.latest` 应 req=1536、`task.link` 3072、`log.ring` 2048；与之不符即说明该项未生效 |
| 若镜像确为过期 `sdkconfig`，则 `console` 栈 4096、BTU 4352 等在 `sys tasks` 的 `stack_hwm` 上看不出来，但 `sys mem` 的 `log.ring` 为 4096 会暴露 | 6,144（已计入 #1–#5） | 静态可判断 | 同上 |
| BT 连接期动态分配（RFCOMM/L2CAP 控制块、SPP 会话、手机 Nav 连接）高于 M1 假设 | ≤ 3~4 KB | 无数据；`min`−`free`=3.3 KB 说明连接/拨号期有瞬时占用 | 分阶段 `sys heap`（§5.2） |
| 堆碎片/块头开销（M1 把 20 个块的"请求字节"当收益，未计对齐与 8 B 堆头） | < 0.5 KB | 推算 | `sys mem` 的 `req`/`act` 差 |
| 任务栈被动态创建（IDF 内部任务 `btController`/`BTU`/`BTC`/`Tmr Svc`/`ipc0/1` 栈来自堆） | 已在 M1 基线内 | 推算 | 新增 `sys tasks` 行 |

### 2.2 被排除的假设（带证据）

| 假设 | 结论 | 证据（静态实测） |
|---|---|---|
| M1 漏算 4G 的 PPP/lwIP 运行期堆 | **排除** | 4G 为 AT 命令通道：`components/cellular`（AtEngine/LinkFsm/NtripClient）；`esp_netif_init`/`esp_event_loop_create_default` 仅在 `main/modules/web/WebServer.cpp:680-684`（Wi-Fi 模式）；`main/modules/net/NetModule.cpp:5` 声明运行期无堆分配 |
| NTRIP 运行期缓冲 | **排除（静态）** | 全部为启动期 BootArena（`net.block` 3,840、`task.net` 3,584）；运行期无 `malloc`（G7b 白名单） |
| N2e 新增 1 KB 帧 | **排除** | `s_nav_gsv_frame` 1,048 B 为静态 `.bss`（`nm`：`3ffcbb6c 00000418 b app::(anonymous namespace)::s_nav_gsv_frame`）；同时 N2e 移除了 AppData 中的 `LatestGsv`，净静态 DRAM 仅 +776 B（见 §3.1）；它进入 before/after 两个镜像，不影响增益差 |
| Nav SPP 会话额外堆 | **无证据** | `SessionEntry`（含 `rx[512]`）在 `BtLinkModule` 静态数组 `sessions_`；会话期无堆分配；Bluedroid 内部分配无法静态排除 |
| M1 增益算术错误 | **排除** | 复核：4,608+2,192+5,120+2,560+6,144=20,624；BootArena `-11,264` 已含 `log.ring -2,048`，没有重复计入 |

## 3. 静态实测数据

### 3.1 镜像（`builds/m1b-base`，基线 `cf02711`，DEV）

| 项 | 数值 | 来源 |
|---|---:|---|
| DRAM（.data + .bss） | 99,275 / 124,580 B（.data 52,619 + .bss 46,656，剩余 25,305） | `idf.py -B builds/m1b-base size` |
| IRAM | 116,139 B（剩余 14,933） | 同上 |
| 对比 M1 报告 `m1-idf` | DRAM 98,499 → 99,275（+776 B） | N2e 增补，非 M1 回退 |
| `app::s_app` | 26,136 B（0x6618） | `xtensa-esp32-elf-nm -S` |
| 其他静态大项 | `bta_jv_sdp_db_data` 4,500、`port_IntStack` 4,192、`_l4_intr_stack` 4,096、`g_cnxMgr` 3,976、`vflash_mem` 2,048、`btm_cb` 1,996、`s_spp` 1,848、`bta_jv_sdp_raw_data` 1,800、`rfc_cb` 1,700、`alarm_cbs` 1,200（`BT_ALARM_MAX_NUM`=50×24 B）、`s_nav_gsv_frame` 1,048 | `nm -S --size-sort` |

### 3.2 过期 `sdkconfig` 的静态证据

| 文件 | 日期 | BTU | BTC | timer | console | log ring | SMP bonds | SCO |
|---|---|---:|---:|---:|---:|---:|---:|---|
| `RTK_Main-n2/RTK_main/sdkconfig`（根，HEAD `cf02711`） | 2026-11-27 18:15 | 4352 | 3072 | 3584 | 4096 | 4096 | 15 | PCM |
| `RTK_Main-n2/.../builds/n2ev-idf/config/sdkconfig.h`（镜像构建于 11-28 01:43:37，晚于 M1 合入 01:43:15） | | 4352 | 3072 | 3584 | 4096 | 4096 | 15 | PCM |
| 本工作树 `builds/m1b-base/config/sdkconfig.h`（新生成） | | 3072 | 2304 | 2560 | 3072 | 2048 | 6 | HCI |

两份 `sdkconfig.h` 排序后 `diff` 只有上述 8 项（外加 PCM 子选项），无其他配置差异。主检出 `RTK_Main` 的根 `sdkconfig` 更旧（M1 之前）。`tools/ci/run_gates.sh` 的 G3 主构建 `idf.py -B builds/<prefix>-idf` 复用根 `sdkconfig`，所以任何沿用旧文件的本地构建/HIL 镜像都会悄悄丢失这些项。

### 3.3 其他已核实的静态事实

- 堆分配点仅有三处 `uart_driver_install`（`components/cli/src/ConsoleUart.cpp:131` 控制台、`main/modules/net/NetModule.cpp:447` 4G 模组、`main/modules/gnss/GnssModule.cpp:209` GNSS）与 BootArena（`main/app/BootBuffers.cpp`）；任务一律静态创建。
- `esp_bt_controller_mem_release(ESP_BT_MODE_BLE)` 已调用（`components/spp_server/SppServerInitBt.c:62`）。
- 现有 `sys tasks` 只列 link/io/spp_worker/net/trace_out/oled/console/idle，**看不到 M1 实际下调的 BTU/BTC/esp_timer 栈**，所以 M1 §8 要求核对的 `btu/btc/esp_timer` 余量在旧固件上其实无法通过 CLI 取得（本次修复）。
- `sys heap` 用 `INTERNAL|8BIT`，`status` 行的 `free/min` 用 `esp_get_free_heap_size()`/`esp_get_minimum_free_heap_size()`（`SystemModule.cpp poll()`）；两个口径需在报告中分别记录，避免与 `internal_budget` 的判定混用。

## 4. 已实施项与静态收益

| 项 | 文件 | 静态收益 | 说明 |
|---|---|---|---|
| 控制台 TX 环 2048→1024 | `sdkconfig.defaults`（末尾追加 `CONFIG_RTK_CONSOLE_UART_TX_BUF=1024`） | 8-bit 堆 **-1,024 B**（`uart_driver_install` 的 TX 环形缓冲，来源 `components/cli/src/ConsoleUart.cpp:131`）；静态 DRAM 不变（`idf.py size` 99,275 不变，符合预期，因为它是堆） | 写者为 console 任务与 ESP_LOG 调用任务，环满仅阻塞写者；2 Mbaud 下 1 KB 约 5 ms 排空；实时路径只写 `fw::trace`，不经此环。**该增益为按代码读出的字节数，不是 HIL 实测** |
| `sys mem` 增加 `build_cfg` 段 | `main/modules/system/SystemCmds.cpp`（`printBuildConfigFingerprint()`） | 无（诊断） | 打印镜像实际编入的 BTU/BTC/esp_timer/console 栈、SMP bonds、SCO 路径、日志环、控制台 TX 环，并给出 `m1_sdkconfig=applied|STALE` |
| `sys tasks` 增加 BT/系统任务行 | 同上 | 无（诊断） | 增加 `BTU_TASK`、`BTC_TASK`、`btController`、`Tmr Svc`、`esp_timer`、`ipc0`、`ipc1` 的 core/prio/`stack_hwm`；任务不存在时显示 `not running`。按名称 `xTaskGetHandle`，不依赖 `FREERTOS_USE_TRACE_FACILITY`（当前未启用） |
| 过期 `sdkconfig` 门禁 | `tools/ci/check_sdkconfig_fresh.py`、`tools/ci/run_gates.sh`（`G3-sdkconfig-fresh`，在 `G3-idf` 之前） | 防止再次丢失 6,144 B | 逐项比较 defaults 与实际 `sdkconfig`；对 `RTK_Main-n2` 的旧文件实测报 8 项不一致（退出码 1），对本工作树报 `OK: sdkconfig 已吸收 57 项 defaults`（退出码 0）。根 `sdkconfig` 不存在时跳过该门禁 |

构建验证：新增 `builds/m1b-dev` 在删除旧根 `sdkconfig` 后重新生成，`config/sdkconfig.h` 中 `CONFIG_RTK_CONSOLE_UART_TX_BUF 1024`，构建 0 warning（`rg -c "warning:"` 无命中），`idf.py size` DRAM 99,275 / IRAM 116,139 与 `m1b-base` 相同。

## 5. 请调度方执行的 HIL 测量命令清单（本任务未执行）

所有数值请原样回填，**标注"实测"**；本报告的"运行期推算"列不得被当作实测。

### 5.1 先确认被测镜像的配置来源（不上板，主机侧即可）

| 步骤 | 命令 | 判据 |
|---|---|---|
| 主机检查构建目录 | `rg "CONFIG_BT_BTU_TASK_STACK_SIZE\|CONFIG_BT_BTC_TASK_STACK_SIZE\|CONFIG_ESP_TIMER_TASK_STACK_SIZE\|CONFIG_RTK_CONSOLE_STACK_SIZE\|CONFIG_RTK_LOG_RING_BYTES\|CONFIG_RTK_CONSOLE_UART_TX_BUF" builds/<刷写所用构建目录>/config/sdkconfig.h` | 期望 3072/2304/2560/3072/2048（本分支另有 1024）；见到 4352/3072/3584/4096/4096 即为过期 sdkconfig |
| 主机检查 sdkconfig | `python3 -I tools/ci/check_sdkconfig_fresh.py --sdkconfig <构建所用 sdkconfig 文件>` | 退出码 0 才可信 |
| 重新生成 | 删除过期的 `RTK_main/sdkconfig` 后重新构建，或 `idf.py -B builds/<名> -DSDKCONFIG=builds/<名>/sdkconfig ... build` | — |

### 5.2 整机（P2 v1.41、DEV、BT 模式）控制台命令

场景分三个阶段各取一次，**不要重启**，因为 `min` 是历史最小值：

| 阶段 | 命令 | 回填内容 |
|---|---|---|
| A. 开机空闲（未连手机、4G 未拨） | `sys info`、`sys heap`、`sys mem`、`sys tasks`、`status` | free/min/largest（`sys heap`，`INTERNAL\|8BIT`）；`status` 的 free/min（默认堆）；`sys mem` 全文 |
| B. 4G 拨号 + NTRIP streaming 稳定后 | `sys heap`、`status`、`sys tasks` | 同上 |
| C. Nav 连接并停留卫星页 1 分钟后 | `sys heap`、`sys mem`、`sys tasks`、`status`、`rtcm stats`、`gnss status` | 同上；`min` 在哪一阶段首次下降 |

`sys mem` 必看字段（旧固件已有）：`boot_arena` 台账中 `gnss.latest`（M1 后应 req=1536）、`task.link`（3072）、`task.io`（3584）、`task.net`（3584）、`spp_worker`（2048）、`task.trace_out`（2560）、`trace.ring`（2048）、**`log.ring`（2048；若为 4096 即镜像为过期 sdkconfig）**；`static` 的 `data`/`bss` 总和应约 99.3 KB（对比本报告 §3.1 的 99,275 B）；`heap_caps` 四行与 `internal_budget`。

本分支新增字段（仅在刷写含本分支代码的镜像时可见）：`sys mem` 末尾 `build_cfg` 段（含 `m1_sdkconfig=applied|STALE`）；`sys tasks` 增加 `BTU_TASK`/`BTC_TASK`/`btController`/`Tmr Svc`/`esp_timer`/`ipc0`/`ipc1`。

### 5.3 回填表（"静态实测"与"运行期推算"分列）

| 指标 | 静态实测（本报告） | 运行期推算（本报告，未证实） | HIL 回填（调度方） |
|---|---|---|---|
| DRAM 静态 | 99,275 B | — | `sys mem` static total |
| M1 增益（预计→落入镜像） | 20,624 B（代码读出） | 若 sdkconfig 过期：14,480 B | 阶段 A free − M1 前 free |
| BTU/BTC/esp_timer/console 栈 | 3072/2304/2560/3072（fresh 构建） | — | `sys tasks` 的 `stack_hwm` |
| 控制台 TX 环 | 1,024 B（新） | 堆 -1,024 B | `sys mem` build_cfg `console_uart_tx_buf` |
| free / min / largest | — | 见 §7 | `sys heap` 三阶段 |
| 瞬时占用（min − free） | — | 任务卡转述 3.3 KB | 阶段 B/C 之间 `min` 的变化 |

## 6. 新一轮裁剪候选清单

| # | 候选 | 预期收益 (B) | 风险 | 功能影响 | 本次状态 |
|---|---|---:|---|---|---|
| C0 | 修复过期 `sdkconfig`（流程项） | +6,144（若镜像确为过期） | 无 | 无 | **门禁已加**（`G3-sdkconfig-fresh`） |
| C1 | 控制台 TX 环 2048→1024 | 1,024 | 低：长输出时写者阻塞 ≈ 5 ms 级 | 无 | **已实施** |
| C2 | `RTK_BT_SPP_RX_BUF_SIZE` 4096→2048（`spp.rx.{0,1}`） | 4,096 | 中：破坏 ADR-0011 §4.5 的 3 KiB 请求窗口与 `tools/hil/spp_stress.py:242` 压力不变量 | 手机连续请求窗口受限 | 未实施，需 ADR 评审/豁免 |
| C3 | `BaseRtcmRing`（`main/data/AppData.hpp:203`，4,096 B 静态，随 `s_app`）改按需（BootArena，仅基站 RTCM 模式）或降到 2048 | 2,048~4,124 | 中：基站模式吞吐/丢帧 | 仅基站 RTCM 转发 | 未实施，需基站模式吞吐数据 |
| C4 | `DataCenter::gnssReadbackText`（`kGnssReadbackBytes` 1536，`main/def/GnssDef.hpp:74`）→1024 | 512 | 低-中：ADR-0012 §2.7 写明 1536 B 交接缓冲；`gnss config` 读回更易截断 | 读回文本更易 `truncated` | 未实施，ADR 冻结，需另评审 |
| C5 | `FREERTOS_TIMER_TASK_STACK_DEPTH` 2048→1536（`Tmr Svc`） | 512 | 中：无余量数据 | 无 | 未实施，待 `sys tasks` 的 `Tmr Svc` HWM |
| C6 | `BT_ALARM_MAX_NUM` 50→30（`alarm_cbs`，24 B/项，静态） | 480 | 中：Bluedroid 定时器耗尽会断言 | 无 | 未实施，无运行期用量数据 |
| C7 | `ESP_MAIN_TASK_STACK_SIZE` 3584→3072 | 仅降低启动峰值（`app_main` 返回后栈释放） | 低 | 无 | 未实施；仅当 HIL 证明 `min` 由启动峰值决定时才有意义 |
| C8 | 生产档（`configs/production.defaults`，`RTK_TRACE_ENABLE=n`）关闭 `trace.ring`/`log.ring`/`task.trace_out` | 6,656（M1 已给出，非本次新增） | 低 | 无调试追踪 | 既有 |
| ✗ | `BT_BLE_DYNAMIC_ENV_MEMORY=y`、关闭 Wi-Fi/lwIP IRAM 优化、ACL=1、`FREERTOS_ISR_STACKSIZE` 下调 | 0 | — | — | M1 已机制证伪，不再复议 |

## 7. 剩余到 40 KB 的差距评估（推算，非实测）

输入：HIL（任务卡转述）min = 23.9 KB，free = 27.2 KB，largest = 27.0 KB；目标 min ≥ 40,960 B 且 largest ≥ 32,768 B。

| 情景 | DEV min 估计 | 到 40,960 B 的差距 | 说明 |
|---|---:|---:|---|
| HIL 现状 | 23.9 KB | 约 17.1 KB | 低于 24 KB 低水位告警线 |
| + 修复过期 `sdkconfig`（若成立，+6,144 B） | ≈ 30.0 KB | 约 10.9 KB | 取决于 §5.1 的确认 |
| + C1（+1,024 B） | ≈ 31.0 KB | 约 9.9 KB | 本次已实施 |
| + 若未归因 5.8 KB 中有一部分源于 before/after 镜像差异 | 不确定，上限 ≈ 36.8 KB | 约 4.1 KB | 取决于 §5.2 的台账 |
| Production（C8，+6,656 B，估计与 M1 一致） | ≈ 37.7 KB（不含未归因部分） | 约 3.3 KB | 仍需 C2（+4,096）等才稳妥达标 |
| Production + C2 + C4（+4,608 B） | ≈ 42.3 KB | 达标（余 ≈ 1.4 KB） | 需 ADR-0011 §4.5 / ADR-0012 §2.7 评审 |

判断：
- DEV 镜像在不改 ADR 的前提下**无法**达到 `internal_budget PASS`：最乐观（把 5.8 KB 未归因全部算作可收回）也只有约 36.8 KB。
- 修复过期 sdkconfig 与 C1 是必做、零功能风险项；最终是否能达标取决于 §5 的台账：若 `log.ring` 为 4096，则 M1 实际已落地得较好，只需重建镜像；若 `log.ring` 已为 2048，则 5.8 KB 缺口是真实的运行期消耗，需要分阶段 `sys heap` 数据才能下一步裁剪。
- `largest`（27.0 KB）与 `free`（27.2 KB）几乎相等，说明剩余空闲基本是一整块；当前 `largest` 的缺口（32,768 − 27,000 = 5.8 KB）会随 `free` 的提升同步消除，不是碎片问题。

## 8. 与契约的偏离

- `sdkconfig.defaults` 为冻结文件，按任务卡与 M1 先例仅**追加**一项 `CONFIG_RTK_CONSOLE_UART_TX_BUF=1024`，没有改动已有行；`G1-frozen` 因此预期失败（任务卡允许）。未改 `docs/frozen.sha256`、ADR、PROGRESS。
- 未新增公共头；`SystemCmds.cpp` 内新增函数按 `/** @brief ... */` 注释。
- 控制台输出格式新增 `build_cfg` 段与 `sys tasks` 行：属于只读诊断追加，不破坏既有字段顺序。

## 9. 命令与结果

门禁结果见下节（`tools/ci/run_gates.sh --base 60b2218 --prefix m1b`），逐项 `PASS/FAIL/NOT_RUN`。

命令：`tools/ci/run_gates.sh --base 60b2218 --prefix m1b`（第二次完整运行；第一次因 G5-format/G5b-tidy 失败已修复：`SystemCmds.cpp` 超 100 列、BTU 与 console 栈同为 3072 触发 `misc-redundant-expression`，改用具名常量）。

| 门禁 | 结果 |
|---|---|
| G1-frozen | FAIL (see builds/m1b-logs/G1-frozen.log) |
| G2-host | PASS |
| G2b-host-asan | PASS |
| G2-app_fw | PASS |
| G2b-app_fw-asan | PASS |
| G2-services | PASS |
| G2b-services-asan | PASS |
| G2-stream_demux | PASS |
| G2b-stream_demux-asan | PASS |
| G2-bt_reconnect | PASS |
| G2b-bt_reconnect-asan | PASS |
| G2-cli | PASS |
| G2b-cli-asan | PASS |
| G2-gnss | PASS |
| G2b-gnss-asan | PASS |
| G2-nvs_store | PASS |
| G2b-nvs_store-asan | PASS |
| G2-web_proto | PASS |
| G2b-web_proto-asan | PASS |
| G2-settings | PASS |
| G2b-settings-asan | PASS |
| G2-ota | PASS |
| G2b-ota-asan | PASS |
| G2-cellular | PASS |
| G2b-cellular-asan | PASS |
| G2-main_host_check | PASS |
| G2b-main_host_check-asan | PASS |
| G2-t13_host_check | PASS |
| G2b-t13_host_check-asan | PASS |
| G2-gnss-all | PASS |
| G2b-gnss-all-asan | PASS |
| G5-format | PASS |
| G6-doc_check | PASS |
| G3-sdkconfig-fresh | PASS |
| G3-idf | PASS |
| G3-idf-trace-off | PASS |
| G3-idf-wifi-off | PASS |
| G3-idf-ota-off | PASS |
| G3-idf-production | PASS |
| G3-idf-console-none | PASS |
| G3-idf-none-wifi | PASS |
| G3b-rtk_pure-esp32 | PASS |
| G3b-rtk_pure-esp32c3 | PASS |
| G5b-tidy | PASS |
| G7b-runtime | PASS |
| G7c-no-cli-deps | PASS |

汇总：45 passed, 1 failed（G1-frozen，预期）。`rtk_main.bin` 1,667,456 B。未上板、未 OTA、未触碰 `/dev/ttyUSB0`。

## 10. 未解决与未验证

- **未验证**：HIL 镜像的 sdkconfig 来源；≈5.8 KB 未归因部分；控制台 TX 环 1 KB 在整机长输出下的行为（本任务不上板）。
- 未实施项 C2–C7 的收益均为按代码/配置读出的字节数，不是实测。
- 任务卡说"G1 除冻结追加"：`G1-frozen` 失败仅由 `sdkconfig.defaults` 追加引起。

M1b-FINISHED
