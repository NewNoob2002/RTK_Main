# M1：P2 蓝牙模式内部 8-bit 堆瘦身与监测报告

分支 `feat/m1-heap`，基线 `3c36ef3`（`feat/n2-ntrip`），目标板型 P2 v1.41（ESP32 Classic，无 PSRAM）。本报告记录基线静态与启动期测量台账、各裁剪项的量化收益与取舍依据、未入选/机制证伪项、`< 24 KB` 低水位告警设计、CI 门禁结果，以及面向调度方的 Wi-Fi OTA / 串口上板 HIL 验收步骤。

> **实测与推算口径说明**：静态 `.data`/`.bss`、ELF 符号大小、BootArena 块表与 host/IDF 门禁结果均在本工作树实测获得；运行期 BT 协议栈堆峰值、任务高水位（`stack_hwm`）及整机 `free`/`min`/`largest` 为基于实测基线与 IDF/代码分析的**预期值**，需按第 8 节在 P2 硬件回填确认。

---

## 1. 结论摘要

| 构建档位 | 基线实测 / 估算（P2 BT+4G） | M1 静态 + 启动池可验证节省 | M1 运行期堆（BT/CLI/UART2/Timer）节省 | M1 后预期 `min` / `free` | 相对 `40,960 B` (`adr0017`) 状态 |
| --- | --- | --- | --- | --- | --- |
| **DEV 默认** (`sdkconfig.defaults`) | HIL `min 15,688 B`、`free 19,468 B`、`largest 15,872 B` | 静态 `-2,192 B` + BootArena `-11,264 B`（`69,888 → 58,624 B`） | `-7,168 B`（UART2 `-2,560` + BTU `-1,280` + BTC `-768` + Console `-1,024` + esp_timer `-1,024` + 含/或仅 UART2 RX 等） | 预期 `min ~36.3 KB`、`free ~40.1 KB` | **单卡减幅 ~20.6 KB**（DEV 仍差 ~4.6 KB，由常驻 Trace/Log/Console 调试开销占去） |
| **Production** (`configs/production.defaults`) | 静态比 DEV `-400 B` + BootArena `-11,264 B`（预期 `min ~27.4 KB`） | 静态 `-2,192 B` + BootArena `-6,656 B`（总 `51,968 B`，较 DEV 基线 `-17,920 B`） | `-7,168 B`（同上：UART2 + BTU/BTC + Console + esp_timer） | 预期 `min ~43.4 KB`、`free ~47.1 KB`、`largest >= 32,768 B` | **预期 `internal_budget PASS`**（超出 `40,960 B` 红线约 `2.4 KB`） |

核心发现：
1. **最大单笔零代价收益（`+4,608 B` BootArena）**：`GnssLatestCache::query()`（`main/data/GnssOutput.cpp:225`）对任何 `> 256 B` 的帧在读缓冲前即返回 `oversize=true`，使 `gnss.latest`（`6,144 B`）中为 `SATSINFOA`（`4,096 B`）和 `HEADINGA`（`1,024 B`）分配的超出 `256 B` 区域成为只写不读的死内存；保留逻辑上限检查、仅存储 `<= 256 B` 帧正文后降至 `1,536 B`，零功能变化即省 `4,608 B`。
2. **模式隔离（`+2,192 B` 静态 `.data`）**：`WebModule` 仅在 Wi-Fi 配置模式运行（`kWifiOnly`），却在 `AppContext s_app` 内常驻 `2,208 B`；抽取 `WebModule::Runtime` 仅在 `RadioMode::kWifiConfig` 从 BootArena 分配 `"web.rt"`，实测 `s_app` 从 `28,608 B` 降至 `26,416 B`（`builds/m1-idf` 实测 `-2,192 B`）。
3. **不选 `BT_BLE_DYNAMIC_ENV_MEMORY=y`**：`m1-exp-bt` 实测虽将 `libbt.a` `.bss` 降 `-18,169 B`，但源码核查 `bte_init.c`/`bta_jv_api.c`/`smp_api.c` 证实 BT 模式下这些结构仍由 `osi_malloc` 在堆上分配，且 `BTA_JvEnable` 同时申请 `p_sdp_raw_data(1800)` 与 `p_sdp_db(4500)`，叠加堆块头开销使 BT 模式净堆反而略降约 `~240 B`（仅 Wi-Fi 模式受益，但 `esp_bt_mem_release` 才是 Wi-Fi 模式的正确解法）。
4. **验证 IRAM 对 ESP32 8-bit 堆无效**：实测关闭 `ESP_WIFI_IRAM_OPT`、`ESP_WIFI_RX_IRAM_OPT`、`LWIP_IRAM_OPTIMIZATION` 后，IRAM 从 `116,139 B` 降至 `90,463 B`（`-25,676 B`），但静态 DRAM 完全不变（`100,691 → 100,691 B`，`0 B` 收益）。因为 ESP32 `iram0_0_seg`（`0x40080000..0x400A0000`）仅作指令 RAM、不具备 `MALLOC_CAP_8BIT`，当前 IRAM 未溢出至 SRAM1（`14,933 B` 剩余），关闭 IRAM 优化只会降低 Wi-Fi 吞吐并增加 Flash cache 争用。

---

## 2. 基线测量台账（提交 `3c36ef3`）

### 2.1 镜像段与静态 DRAM Top-N 组件（`builds/m1-base` / `builds/m1-prod`）

| 镜像 | Flash Code (B) | Flash Data (B) | IRAM (B / 131,072) | DRAM `.data` (B) | DRAM `.bss` (B) | DRAM 总计 (B / 124,580) | `.bin` (B) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `m1-base` (DEV) | `1,209,380` | `285,388` | `116,139` (余 `14,933`) | `55,099` | `45,592` | `100,691` (余 `23,889`) | `1,666,046` |
| `m1-prod` (Prod) | `1,174,160` | `267,004` | `116,139` (余 `14,933`) | `54,715` | `45,576` | `100,291` (余 `24,289`) | `1,613,200` (`0x189990`) |

基线 `builds/m1-base/rtk_main.map`（`esp_idf_size --archives`）Top 组件 DRAM 占用：

| 组件库 | DRAM 总计 (B) | `.data` (B) | `.bss` (B) | 说明 |
| --- | ---: | ---: | ---: | --- |
| `libmain.a` | `31,878` | `29,534` | `2,344` | 含 `s_app`（`28,608 B`）、`ConsoleSetup`/`BootFlow`/`OledModule` |
| `libbt.a` | `23,215` | `4,759` | `18,456` | Bluedroid 静态控制块 + `_l4_intr_stack`（`4,096 B`）+ `_l4_save_ctx`（`284 B`） |
| `libnet80211.a` | `10,704` | `872` | `9,832` | Wi-Fi 闭源库静态连接/NVS/NAN 状态（`g_cnxMgr` 等） |
| `libspi_flash.a` | `6,471` | `6,455` | `16` | SPI Flash 驱动常驻表与缓存 |
| `libfreertos.a` | `4,976` | `4,228` | `748` | `port_IntStack`（`4,192 B`，双核 ISR 栈）+ 就绪队列 |
| `libpp.a` | `4,211` | `2,639` | `1,572` | Wi-Fi PP/PM 常驻态 |
| `libbtdm_app.a` | `3,714` | `1,022` | `2,692` | BT 控制器接口静态态（另见 `BTDM_RESERVE_DRAM`） |
| `libspp_server.a` | `1,928` | `8` | `1,920` | `s_spp`（`1,848 B`）会话与状态机 |
| `libwpa_supplicant.a` | `1,483` | `0` | `1,483` | `gWpaSm` 等 |
| `libcli.a` | `1,478` | `41` | `1,437` | `s_verb_groups` / `s_xlat` / `s_fmt` 等 |

### 2.2 Top-10 静态 DRAM 符号与 `AppContext` 拆解

`xtensa-esp32-elf-nm`（`builds/m1-base/rtk_main.elf`）前 10 个静态 RAM 对象：
1. `app::s_app`（`AppContext`）：`28,608 B`（`DataCenter 9,904` + `BtLinkModule 7,936` + `GnssModule 4,152` + `WebModule 2,208` + `BootArena 872` + `linkStorage 776` + `ioStorage 776` + `OledModule 444` + `Storage 408` + `Power 340` + `Debug 292` + `RtcmPipe 152` + `Rtcm 136` + 其余 `148`）
2. `bta_jv_sdp_db_data`：`4,500 B`（`libbt.a`）
3. `port_IntStack`：`4,192 B`（双核 FreeRTOS ISR 栈，因 `ESP_COREDUMP_ENABLE_TO_FLASH=y` 触发 IDF 下限 `2096 B/core`）
4. `_l4_intr_stack`：`4,096 B`（`hli_vectors.S`，BT 控制器高优先级中断栈）
5. `g_cnxMgr`：`3,976 B`（`libnet80211.a`）
6. `vflash_mem`：`2,048 B`（`libbtdm_app.a`）
7. `btm_cb`：`1,996 B`（`libbt.a`）
8. `s_spp`：`1,848 B`（`libspp_server.a`）
9. `bta_jv_sdp_raw_data`：`1,800 B`（`libbt.a`）
10. `rfc_cb`：`1,700 B`（`libbt.a`）

> **Controller 预留 DRAM**：`CONFIG_BTDM_RESERVE_DRAM = 0xdb5c`（`56,156 B`，固定给 BT 控制器 `.data`/`.bss`/环境池，已扣出 `124,580 B` 可用 DRAM 之外，且 `BR_EDR_ONLY + MAX_SYNC_CONN=0` 无法进一步通过 sdkconfig 缩减）。

### 2.3 BootArena 基线台账（P2 BT+4G）

通过 `boot_alloc_check_on`（E1 `57,856 B`）与 `NetBlock`(`3,840 B`)+`task.net`(`4,096 B`)+`task.oled`(`3,072 B`)+`oled.fb`(`1,024 B`) 精确加总，基线 P2 BT+4G DEV 共 **20 块、`69,888 B` requested**：

| Owner | 基线 (B) | M1 DEV (B) | M1 Prod (B) | 说明 |
| --- | ---: | ---: | ---: | --- |
| `task.link` | `4,096` | **`3,072`** | **`3,072`** | `-1,024 B` |
| `task.io` | `4,096` | **`3,584`** | **`3,584`** | `-512 B` |
| `task.net` | `4,096` | **`3,584`** | **`3,584`** | `-512 B` |
| `net.block` | `3,840` | `3,840` | `3,840` | `NetBlock` 4G 运行态 |
| `task.spp_worker` | `2,560` | **`2,048`** | **`2,048`** | `-512 B` |
| `gnss.demux` / `rtcm.pipe` / `gnss.app_ring` | `3 × 4,096` | `12,288` | `12,288` | 保留 10 Hz `SATSINFOA` 与 1 KB/s RTCM 零丢帧 |
| `gnss.latest` | `6,144` | **`1,536`** | **`1,536`** | **`-4,608 B`**（消除 >256 B 只写不读存储） |
| `spp.rx.{0,1}` | `2 × 4,096` | `8,192` | `8,192` | 保留 3 KiB 请求窗口（`spp_stress.py` / ADR-0011） |
| `spp.tx.reply.{0,1}` / `spp.tx.stream.phone` / `spp.tx.merge` | `9,216` | `9,216` | `9,216` | `2×2048 + 4096 + 1024` |
| `task.trace_out` | `3,072` | **`2,560`** | **`0`** | DEV `-512 B`；Prod `RTK_TRACE_ENABLE=n` |
| `trace.ring` | `4,096` | **`2,048`** | **`0`** | DEV `-2,048 B`（128 条×16 B）；Prod 关闭 |
| `log.ring` | `4,096` | **`2,048`** | **`0`** | DEV `-2,048 B`；Prod 关闭 |
| `task.oled` / `oled.fb` | `3,072 + 1,024` | `4,096` | `4,096` | OL9 实测余栈仅 `656 B`，不缩 `task.oled` |
| **P2 BT+4G 合计（requested）** | **`69,888`** | **`58,624`** (`-11,264`) | **`51,968`** (`-17,920`) | Prod 较 Pre-M1 Prod (`58,624`) 再减 `6,656 B` |

> 注：Wi-Fi 模式另分配 `web.frames`（10 帧 `10,360 B`）+ `web.rt`（`sizeof(WebModule::Runtime)`）+ `web.ota`（`2,048 B`），不影响蓝牙模式。

### 2.4 既有任务栈 HWM 与函数栈帧依据

| 任务 | 原配置 (B) | 已有实测余栈 (B) / 来源 | 估算实际占用 (B) | M1 新配置 (B) | 预留余量 / 占比 |
| --- | ---: | --- | ---: | ---: | --- |
| `task.link` | `4,096` | `2,416` (`HB.md:133`) | `~1,680` | **`3,072`** | `~1,392 B` (**45%**) |
| `task.io` | `4,096` | `1,744` (`HB.md:133`) | `~2,352` | **`3,584`** | `~1,232 B` (**34%**) |
| `task.net` | `4,096` | `2,368` (`N1`) / 估 `1,696` (`N2`) | `~2,400` | **`3,584`** | `~1,184 B` (**33%**) |
| `task.spp_worker` | `2,560` | `1,672` (`ADR-0011`) | `~888` | **`2,048`** | `~1,160 B` (**56%**) |
| `task.oled` | `3,072` | `656` (`OL9`；门槛 `528`) | `~2,416` | **保持 `3,072`** | 仅 21%，严禁收缩 |
| `task.trace_out` | `3,072` | `2,412 / 4,096` (`DebugModule.hpp:44`) | `~1,684` | **`2,560`** | `~876 B` (**34%**，仅 DEV) |
| `console` (CLI REPL) | `4,096` | `2,212` (`HB.md:133`) | `~1,884` | **`3,072`** | `~1,188 B` (**38%**) |
| `btu_task` / `btc_task` | `4,352` / `3,072` | 未上板采集（`libbt.a` 最大单帧 `240 B`） | BR/EDR SPP 无 BLE/A2DP/HFP | **`3,072` / `2,304`** | IDF 内核另加 `BT_TASK_EXTRA_STACK_SIZE`，须上板 `sys tasks` 实核 |
| `esp_timer` | `3,584` | 应用零注册（`esp_timer_create` 仅 IDF 内部轻回调） | — | **`2,560`** | 高于 IDF 下限 `2048 B` (+25%) |

---

## 3. 已实施的削减与量化收益

| 提交 | 改动内容与位置 | DEV 节省 (B) | Prod 节省 (B) | 风险与零丢帧依据 |
| --- | --- | ---: | ---: | --- |
| `13938e3` | **消除 `gnss.latest` 超过 256 B 的无效底层存储**：[GnssOutput.hpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/data/GnssOutput.hpp#L20-L28)、[GnssOutput.cpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/data/GnssOutput.cpp#L168-L215) | **`+4,608`** | **`+4,608`** | `query()` 固定拒绝 `> 256 B` 帧；`snapshot()` 仅读长度/计数；所有 `GnssOutputCheck`/`GnssStreamCheck` 断言原样通过 |
| `751b66f` / `07edadf` / `70b6437` | **将 `WebModule` 运行态移入 Wi-Fi 模式独占 BootArena 块 `"web.rt"`**：[WebModule.hpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/modules/web/WebModule.hpp#L110-L220)、[BootBuffers.cpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/app/BootBuffers.cpp#L180-L276) | **`+2,192`** | **`+2,192`** | `s_app` 实测由 `28,608 → 26,416 B`；蓝牙模式不分配 `"web.rt"`，Wi-Fi 模式零净增；`static_assert(sizeof(WebModule) <= 16U)` |
| `654e3f3` | **按 HWM 下调任务栈与 DEV Trace 环**：[AppContext.hpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/AppContext.hpp#L85-L91)（`link 3072 / net 3584 / io 3584`）、[SppServerStorage.h](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/components/spp_server/boot_include/SppServerStorage.h#L18)（`2048`）、[DebugModule.hpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/modules/debug/DebugModule.hpp#L38-L44)（`128` 条 + `2560 B`） | **`+5,120`** | **`+2,560`** | 各任务保底 ≥ 33% 实测余量；`spp_worker` 留 56% |
| `654e3f3` | **收缩 GNSS UART2 驱动缓冲**：[GnssModule.hpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/modules/gnss/GnssModule.hpp#L45-L47)（`RX 4096→2048 B`、`TX 1024→512 B`） | **`+2,560`** | **`+2,560`** | `460800 bps` 线速仅 `46.08 B/ms`，`kIo` 每 ≤ 20 ms 读 `512 B`，`2048 B` 可抗 `44.4 ms` 满线速突发；`TX 512 B` 对齐 `kRtcmTxChunkBytes`（且 `> 128 B` HW FIFO） |
| `11f84b9` | **`sdkconfig.defaults` 末尾追加调优**：`SCO_DATA_PATH_HCI=y`、`BTU 3072`、`BTC 2304`、`SMP_MAX_BONDS=6`、`CONSOLE_STACK=3072`、`ESP_TIMER_STACK=2560`、`LOG_RING=2048`（见 [sdkconfig.defaults](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/sdkconfig.defaults#L82-L95)） | **`+6,144`** | **`+4,096`** | SCO 未使用；BT 为纯 BR/EDR SPP；`SMP_MAX_BONDS=6` 足够 4 报警器 + 2 手机；`LOG_RING=2048` 仅影响 DEV |
| **合计（相对 `m1-base` DEV 基线）** | — | **`+20,624 B`** | **`+16,016 B`**（+ Prod 原有 `+11,664 B` = **`+27,680 B`**） | — |

---

## 4. 评估后放弃 / 机制证伪的候选项

1. **`BT_BLE_DYNAMIC_ENV_MEMORY=y`（不采纳）**：
   - 临时实验 `m1-exp-bt` 实测 `libbt.a` `.bss` 由 `18,456 B` 降至 `287 B`（`-18,169 B`）。
   - 但核对 IDF `bte_init.c`、`bta_jv_api.c:73-74`、`smp_api.c:55-58` 与 `osi/alarm.c`：`esp_bluedroid_enable()` 与 `BTA_JvEnable()` 仍在堆上 `osi_malloc` 全部分配（含 `p_sdp_raw_data 1,800 B` + `p_sdp_db 4,500 B` + `curve`/`curve_p256` 等），反而额外付出约 15 块堆头（`~240 B`）与碎片风险。对 BT 模式**无净堆收益**，因此保持 `BT_BLE_DYNAMIC_ENV_MEMORY=n`。
2. **关闭 `CONFIG_ESP_WIFI_IRAM_OPT` / `ESP_WIFI_RX_IRAM_OPT` / `LWIP_IRAM_OPTIMIZATION`（不采纳）**：
   - 临时实验 `m1-exp-iram` 实测：IRAM 从 `116,139 B` 降至 `90,463 B`（`-25,676 B`），代码移入 Flash `.text`（`1,209,380 → 1,234,248 B`），**DRAM 完全不变（`100,691 → 100,691 B`，`.data 55,099` / `.bss 45,592`）**。
   - **机制**：ESP32 的 `iram0_0_seg`（`0x40080000..0x400A0000`，`128 KB`）属于 SRAM0 指令总线区域，不在 `MALLOC_CAP_8BIT` 字节可寻址堆内（`memory_layout.c`）；只有 IRAM 超过 `128 KB` 溢入 SRAM1 时才会挤占 DRAM。当前 IRAM 尚余 `14,933 B`（未溢出），故关闭 Wi-Fi/lwIP IRAM 优化提供 **`0 B` 8-bit 堆收益**。
3. **减少 `BT_ACL_CONNECTIONS` / `BTDM_CTRL_BR_EDR_MAX_ACL_CONN` 至 1（不采纳）**：
   - 默认策略为 `CONFIG_RTK_LINK_POLICY_CONCURRENT=y`（`main/Kconfig.projbuild:35`），要求手机 Nav SPP 与报警器并发双连接，必须保留 `ACL=2`。
4. **下调 `CONFIG_FREERTOS_ISR_STACKSIZE`（`2096 → 1536`，不可行）**：
   - ESP-IDF `freertos/Kconfig:428` 在启用 `ESP_COREDUMP_ENABLE` 时强制限制 `range 2096 32768`。`m1-exp-bt` 实测验证配置 `1536` 会被 Kconfig 回弹为 `2096`。
5. **下调 `CONFIG_RTK_BT_SPP_RX_BUF_SIZE`（`4096 → 2048`，保留原值）**：
   - 虽然可省 `4,096 B`（`2 × 2048 B`），但 `ADR-0011 §4.5` 与 `tools/hil/spp_stress.py:242` 要求承受 `window_bytes = 3072` 的连续请求窗口；改小会破坏既有压力不变量，本轮保持 `4096 B`（作为 DEV 激进候选项记录）。

---

## 5. 低水位堆监控增强（`min < 24 KB` 告警）

- **[SystemMemory.hpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/modules/system/SystemMemory.hpp#L45-L76)**：新增常量 `kInternalLowWaterWarnBytes = 24U * 1024U`（`24,576 B`）及纯函数 `isInternalHeapLowWater(size_t)`；保留原 `internal_budget` 判定与 `internal_budget_source` 输出不变，当 `min < 24,576 B` 时在 `sys mem` / `sys heap` 额外打印 `internal_heap_warn: LOW WATER (min=... B < 24576 B)`。
- **[SystemModule.cpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/modules/system/SystemModule.cpp#L119-L132)**：在 `poll()` 中采样本片 `MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT` 历史最小值，低于 `24,576 B` 时通过 `lowHeapWarned_` 单次打印 `FW_LOGW`（不刷屏）。
- **[SystemStatusCmds.cpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/main/modules/system/SystemStatusCmds.cpp#L231-L237)**：`status` 的 `heap` 行在 `minFreeHeap < 24,576 B` 时追加 `[WARN min<24KB]` 标记。
- **[BootAllocCheck.cpp](file:///home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1/RTK_main/tools/main_host_check/BootAllocCheck.cpp#L683-L692)**：已增补边界单测（`24575` 触发 / `24576` 不触发 + `LOW WATER` 输出断言）。

---

## 6. 优化前后对比与剩余缺口

| 指标 | DEV 基线 (`m1-base`) | DEV M1 (`m1-idf`) | Prod 基线 (`m1-prod`) | Prod M1 (`m1-production`) |
| --- | ---: | ---: | ---: | ---: |
| 静态 DRAM (`.data+.bss`) | `100,691 B` | **`98,499 B`** (`-2,192 B`) | `100,291 B` | **`98,099 B`** (`-2,192 B` / `-2,592 B` vs DEV) |
| Flash Code / Data | `1,209,380 / 285,388` | `1,210,524 / 285,532` | `1,174,160 / 267,004` | `1,175,020 / 267,148` |
| IRAM 占用 | `116,139 / 131,072` | `116,139 / 131,072` | `116,139 / 131,072` | `116,139 / 131,072` |
| BootArena (P2 BT+4G req) | `69,888 B` | **`58,624 B`** (`-11,264 B`) | `58,624 B` | **`51,968 B`** (`-17,920 B` vs DEV) |
| 预期 P2 BT+4G `min` / `free` | 实测 `15,688 / 19,468 B` | **推算 `~36.3 / ~40.1 KB`** | 推算 `~27.4 / ~31.1 KB` | **推算 `~43.4 / ~47.1 KB`** |
| `internal_budget` (`40,960 B`) | 实测 `FAIL` | DEV 仍缺 `~4.6 KB` | 推算 `FAIL` | **预期 `PASS` (+~2.4 KB 余量)** |

### DEV 构建若需进一步逼近 `40,960 B` 的下一批候选（供后续评估）
1. **将 `BaseRtcmRing` 迁入 BootArena（BT 模式可选按需分配或评估 `2048 B`）**：可再释放静态 `.data` `4,124 B`（Wi-Fi 模式直接省 `4 KB`；BT 模式若降容至 `2,048 B` 可再省 `2 KB`）。
2. **`SPP_SERVER_RX_BUF_SIZE` 降为 `2048 B`**：再省 `4,096 B`（仅在确认无需 `3072 B` 连续突发窗口时启用）。
3. **DEV 默认关闭或缩减 `Console` TX 环（`2048 → 1024 B`）**：再省 `1,024 B`。
4. **评估 `DataCenter::gnssReadbackText`（`1,536 B`）改借用或缩至 `1024 B`**：再省 `512–1,536 B`。

---

## 7. CI 门禁与构建验证

在 `RTK_main` 目录执行 `tools/ci/run_gates.sh --base 3c36ef3 --prefix m1`：

- **结果**：**44 PASS / 1 FAIL（`G1-frozen` 预期失败）**
  - `G1-frozen`: `FAIL` — 仅 `sdkconfig.defaults`（已在末尾仅追加 14 行 M1 sdkconfig 配置，未修改任何现有行与 `.h`/`.hpp` 冻结文件，未修改 `docs/frozen.sha256` / ADR / PROGRESS）。
  - `G2-host` / `G2b-host-asan` .. `G2-gnss-all` / `G2b-gnss-all-asan`（含 `main_host_check`、`t13_host_check` 及 ASan/UBSan 全套 14 项）：**全 PASS**。
  - `G3-idf`、`G3-idf-trace-off`、`G3-idf-wifi-off`、`G3-idf-ota-off`、`G3-idf-production`、`G3-idf-console-none`、`G3-idf-none-wifi`、`G3b-rtk_pure-esp32`、`G3b-rtk_pure-esp32c3`（全部 9 项 IDF 构建）：**全 PASS**。
  - `G5-format`、`G5b-tidy`（172 个源文件 0 告警）、`G6-doc_check`、`G7b-runtime`、`G7c-no-cli-deps`：**全 PASS**。

---

## 8. P2 硬件 HIL 验证步骤（调度方执行）

本工作树未连接硬件与串口；请调度方依次验证 **Production (`builds/m1-production/rtk_main.bin`)** 与 **DEV (`builds/m1-idf/rtk_main.bin`)**：

### 8.1 刷写与固件切换（Wi-Fi OTA 或串口）
1. **Wi-Fi OTA 方式**（推荐先测 Production，再视需要测 DEV）：
   - 设备切至 Wi-Fi 配置模式（`radio wifi` 或按键），连接设备 SoftAP，上传 `RTK_main/builds/m1-production/rtk_main.bin` 至 `http://192.168.10.12/` OTA 页面（或 `curl -F ...`），确认自动切回蓝牙模式重启并回滚确认。
2. **串口烧录方式**（若需同步更新 bootloader）：
   - `esptool.py` 烧录 `builds/m1-production/rtk_main.bin` 至运行 app 槽并监控 2 Mbaud 串口。

### 8.2 静态与冷启动核对（BT+4G 模式）
1. 开机串口日志记录：`console after`、`boot_arena` 总计及 `boot done`。
2. 空闲稳态执行并保存完整输出：
   - `sys mem`：核对 `boot_arena` DEV=`58,624 B` / Prod=`51,968 B`、`internal_8bit free/min/largest`、`internal_budget` 与 `internal_heap_warn`（Prod 应无 `LOW WATER`）。
   - `sys heap`：核对内部 8 位与默认堆数值。
   - `sys tasks`：逐一核对全部任务 `stack_hwm`（特别是新增收缩的 `link`、`io`、`net`、`spp_worker`、`btu_task`、`btc_task`、`console`、`Tmr Svc`、`esp_timer`、`trace_out`），确认每项留有 ≥ 25% 余栈。
   - `status`：核对 `heap` 行在 `< 24 KB` 时显示 `[WARN min<24KB]`，Prod 下无该标记。

### 8.3 满载 10 分钟稳定性压测（10 Hz GNSS + 1 KB/s RTCM + Nav SPP）
1. 保持 4G 在网并启动 NTRIP 下发（`~1 KB/s` RTCM3），GNSS 设 `10 Hz` 输出，手机连接 BT SPP 接收 Nav 数据流（若可测并发报警器，加连第 2 路 SPP 验证 ACL=2）。
2. 持续运行 ≥ 10 分钟：
   - 开头、5 min、10 min 分别记录 `sys mem`、`sys tasks`、`rtcm stats`、`gnss status`、`status`。
   - 检查 `gnss status` / `rtcm stats`：确认 **0 串口/管道/SPP RX 丢帧**、无 `TWDT`、无复位。
   - **通过准则**：
     - Production 构建：`internal_budget PASS`（`min >= 40,960 B`、`largest >= 32,768 B`），全过程不触发 `internal 8-bit heap low water` WARN，所有任务 `stack_hwm` 无异常探底，10 min 后 `free` 稳定不下跌。
     - DEV 构建：`min` 与 `largest` 达到约 `36 KB` 量级（较基线 `15,688 B` 提升 `~20 KB`），若 `< 24,576 B` 则应在日志仅打印一次 `internal 8-bit heap low water` 且 `status` 标示 `[WARN min<24KB]`。
     - Wi-Fi 模式回归：执行 `radio wifi`，浏览器连入 `http://192.168.10.12/` 确认首页/WebSocket 1 Hz `status`/退出均正常。
