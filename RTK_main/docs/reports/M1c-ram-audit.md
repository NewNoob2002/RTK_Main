# M1c ESP32 内部 RAM 复查

基线 `86375e8`（含 N2f、M1、M1b），分支 `feat/m1c-ram`。目标为 P2 v1.41、ESP32 Classic 双核、无 PSRAM 的运行配置。使用本机 ESP-IDF v6.1、Xtensa GCC 15.2、`sdkconfig.defaults` 独立配置构建 DEV A/B。本文的板上数字来自任务卡 2026-11-28 HIL，本机构建与源码证据在各节注明。

DEV 静态 DRAM 减少 **1,032 B**。`link` BootArena 栈增加 **512 B** 后，两项净释放 **520 B**。Nav 0x0A 长应答处理函数栈帧减少 **240 B**。本轮 HIL、OTA 和 `/dev/ttyUSB0` 访问均为 **NOT_RUN**。

## 1. RAM 总账

| 区域 | 基线和来源 | M1c DEV | 说明 |
|---|---:|---:|---|
| 静态 `.dram0.data` | 52,635 B，ELF，与任务卡一致 | 52,651 B | 应用内共享 TX 临时区扩大后的结构对齐净增 16 B |
| 静态 `.dram0.bss` | 46,656 B，ELF，与任务卡一致 | 45,608 B | 释放原 1,048 B 0x0A 静态缓冲 |
| 静态 `.data + .bss` | 99,291 B | **98,259 B** | 本档链接器 DRAM 区为 124,580 B。静态余量 25,289 → 26,321 B，以段和计，另有 `.noinit` 1 B 与段对齐 |
| 指令 IRAM | 116,139 / 131,072 B，ELF | 116,139 B | 余 14,933 B，高于 ADR-0017 的 8 KiB。向量 1,028 B、`.iram0.text` 115,111 B |
| SRAM1 D/IRAM 与普通 DRAM 堆 | IDF `heap/port/esp32/memory_layout.c` | `_heap_start` 向低地址移 1,032 B | 链接区 124,580 B 只限制静态段。实际堆还来自其他可用区，包含启动后归还的 ROM 栈区，减去 ROM 保留、BT 专用区和分配器元数据 |
| BTDM 保留 | `CONFIG_BTDM_RESERVE_DRAM=0xdb5c`，56,156 B 的链接器 DRAM 偏移 | 同配置 | 控制器 ROM/HW 的区段独立于下表中的链接符号。只有按模式归还的区域可进入堆，详见 §4 |
| RTC slow / fast | ELF slow 68 B（`.rtc_noinit` 4、`.rtc.force_slow` 40、预留 24），fast 0 B | 同基线 | 两区各 8 KiB。slow 链接余量 8,124 B。fast 仅 PRO_CPU 可访问 |
| BootArena | 任务卡 58,112 B / 20 块。按本地 ELF 和源码计算请求 58,092 B / 20 块 | **58,604 B 请求 / 20 块**（推算） | 任务卡未附 `requested`/`actual` 原文。两种口径差 20 B 待核。相同镜像条件下 `task.link` 请求明确增加 512 B |
| 应用之外的动态分配 | 下表的 IDF 任务、驱动、NVS、BT 等 | 待 HIL 分解 | 与 BootArena 合计属于堆已分配部分，避免与 ELF 常驻量、BT ROM 归还重复记账 |
| 内部 8 位堆 | HIL 无手机 `free/min/largest` 为 39.2 / 35.5 / 34.0 KB。Nav 卫星页 1 min 后为 34.3 / 31.1 / 34.0 KB | HIL NOT_RUN | Nav 阶段 `free` 较前一阶段低约 5,018 B，`min` 低约 4,506 B（按 1,024 换算），无法用两次整机采样独立归因给 BT |

### 1.1 基线静态 DRAM 前 16 个符号

| # | 符号 | 段 | B | 归属与用途 |
|---:|---|---|---:|---|
| 1 | `app::s_app` | data | 26,152 | `AppContext`。包括 `BtLinkModule` 7,944、`GnssModule` 4,152、`BootArena` 元数据 872、`OledModule` 444 等，子对象与本行重叠 |
| 2 | `bta_jv_sdp_db_data` | bss | 4,500 | Bluedroid SDP 查询工作区 |
| 3 | `port_IntStack` | data | 4,192 | FreeRTOS 两核 ISR 栈，每核 2,096 B |
| 4 | `_l4_intr_stack` | data | 4,096 | BT 控制器高优先级中断栈 |
| 5 | `g_cnxMgr` | bss | 3,976 | Wi-Fi `wl_cnx.o` 连接管理 |
| 6 | `vflash_mem` | bss | 2,048 | BT 控制器 `libbtdm_app.a` |
| 7 | `btm_cb` | bss | 1,996 | Bluedroid BTM |
| 8 | `s_spp` | bss | 1,848 | 应用 SPP 会话与驱动运行态 |
| 9 | `bta_jv_sdp_raw_data` | bss | 1,800 | Bluedroid SDP 原始结果缓冲 |
| 10 | `rfc_cb` | bss | 1,700 | Bluedroid RFCOMM |
| 11 | `s_wifi_nvs` | bss | 1,440 | Wi-Fi NVS |
| 12 | `l2cb` | bss | 1,392 | Bluedroid L2CAP |
| 13 | `s_dp` | bss | 1,324 | Wi-Fi NAN 数据路径静态对象 |
| 14 | `bta_dm_cb` | bss | 1,216 | Bluedroid Device Manager |
| 15 | `alarm_cbs` | bss | 1,200 | Bluedroid 定时器槽 50 × 24 B |
| 16 | `gWpaSm` | bss | 1,160 | WPA supplicant |

下一项为 `s_nav_gsv_frame` 1,048 B，M1c 删除此独立对象。它位于排名第 17，M1b 只将其计入 N2e 镜像差。`esp_idf_size --archives/--files` 排序取 DRAM 列，`nm -S --size-sort` 过滤 DRAM 地址与数据符号。以下对象文件与库是同一批 RAM 的两种视图。原始表在 `builds/m1c-audit/`。

| DRAM 库（按 DRAM 排序） | B | DRAM 对象文件（按 DRAM 排序） | B |
|---|---:|---|---:|
| `libmain.a` | 30,490 | `App.cpp.obj` | 26,152 |
| `libbt.a` | 23,215 | `bta_jv_cfg.c.obj` | 6,316 |
| `libnet80211.a` | 10,704 | `spi_flash_os_func_app.c.obj` | 5,175 |
| `libspi_flash.a` | 6,471 | `hli_vectors.S.obj` | 4,380 |
| `libfreertos.a` | 4,976 | `port.c.obj` | 4,252 |
| `libpp.a` | 4,211 | `wl_cnx.o` | 4,015 |
| `libbtdm_app.a` | 3,714 | `vflash.o` | 2,060 |
| `libspp_server.a` | 1,928 | `btm_main.c.obj` | 1,996 |
| `libwpa_supplicant.a` | 1,483 | `SppServerSession.c.obj` | 1,904 |
| `libcli.a` | 1,478 | `rfc_port_if.c.obj` | 1,700 |

### 1.2 P2 BT + 4G DEV 的 20 个 BootArena 块

容量来自 `BootBuffers.cpp`、SPP 配置及 ELF DWARF `sizeof(NetBlock)=3820`。`actual` 含对齐及分配器报告的可用块尺寸，堆块头额外消耗。M1、M1b 使用 3,840 B 的蜂窝块估算。栈的 HWM 是历史**最少剩余**，环的 HWM 是**最大用量**。

| 标签 | 旧 → 新请求 B | 任务卡 HIL | 裁剪结论与依据 |
|---|---:|---|---|
| `task.link` | 3,072 → 3,584 | 489 B 余 | 增 512 B，另降关键路径峰值，见 §2 |
| `task.io` | 3,584 | 1,472 B 余 | 候选 256–512 B。等满速 GNSS、探测、配置读回及基站 HIL |
| `task.net` | 3,584 | 1,776 B 余 | 候选 256–512 B。等 AT 超时、重拨及 NTRIP 源表 HIL |
| `net.block` | 3,820 | — | AT/NTRIP、命令队列、运行状态。开机预留支持 4G 运行期开关，首轮无可安全释放空间 |
| `task.spp_worker` | 2,048 | 1,024 B 余 | 等双连接、拥塞、配对与反复断连 HIL |
| `task.trace_out` | 2,560 | 976 B 余 | DEV 有监测价值，日志满载后再审。随既有 Production 档省 2,560 B |
| `spp.rx.0` | 4,096 | 未给 | 保留 3,072 B 请求窗口。复测 `status link`/SPP 高水位 |
| `spp.rx.1` | 4,096 | 未给 | 同上，需双会话数据 |
| `trace.ring` | 2,048 | 未给 | 128 × 16 B，压缩降低诊断突发容量。Production 省 2,048 B |
| `log.ring` | 2,048 | 未给 | 变长记录，缩至 1,024 B 会增加 DEV 丢日志风险。Production 省 2,048 B |
| `gnss.demux` | 4,096 | 未给 | Unicore/UBX 解码器 `maxFrame` 为 4,096 B。连同协议边界一起复查才可缩 |
| `rtcm.pipe` | 4,096 | 未给 | kLink/kNet → kIo；等双源切换、UART 阻塞及 `rtcm stats` HWM，再评估省 1,024–2,048 B |
| `spp.tx.reply.0` | 2,048 | 未给 | 0x0A 要 1,048 B 完整 credit，减为 1,024 B 会直接失效。要保留应答排队 |
| `spp.tx.reply.1` | 2,048 | 未给 | 角色可随会话分配，两块均覆盖长应答 |
| `spp.tx.stream.phone` | 4,096 | 未给 | 同步复制整条 GNSS/RTCM 记录，覆盖长 SATSINFOA 与串行拥塞 |
| `spp.tx.merge` | 1,024 | 未给 | 512 B 写出边界及合并策略见 ADR-0011。等吞吐/延迟数据后评估省 512 B |
| `gnss.app_ring` | 4,096 | 426 B 已用 | 该场景只用约 10%，typed 记录头 3 B。默认 GSV 流及 Nav 0x0A 快照查询不能覆盖显式 SATSINFOA/HEADINGA 订阅。候选 3,072/2,048 B，需实测最长**单条**、突发占用与丢帧 |
| `gnss.latest` | 1,536 | — | M1 已按 6 类 × 256 B 裁剪，超限只记长度。再缩会影响现有查询 |
| `task.oled` | 3,072 | 480 B 余 | 已低于 OL9 使用的 528 B 检验值。优先复测 NET/定位/告警绘制深链并压栈，若仍低于 528 B 则单独评估恢复 256 B 栈 |
| `oled.fb` | 1,024 | 固定帧尺寸 | 128×64 1-bit 显示帧。缩容需重做分区渲染 |

非 BT 模式另有 `web.frames` 10,360 B、`web.rt` 约 2.2 KiB、`web.ota` 2,048 B。Wi-Fi 构建启用这些功能时按模式分配。Wi-Fi 路径仍有 GNSS/OLED 及符合板型条件的应用预留，不能由 BT 总量直接相减得到其完整台账。

## 2. `link` 栈峰值与修复

以基线 3,072 B 和 HIL 489 B 推得约 2,583 B 已触及。Nav 查询在 `Executor::taskEntry` → `run` → `BtLinkModule::poll` 下可经 `drainRx`、Demux、产品帧回调进入 `dispatchPending`，也可由 `resume` 重试。路由后的 `onReadLatestGsv` 保留 512 B 卫星一致快照，调用 `encodeNavGsv` 时还保留星座分组指针表和单句组装栈。基线 `handleGsv` 的短应答缓冲与这条长路径共用栈帧。轮询同样服务 0x11 源表，源表回调栈帧达 544 B，不能用单条 0x0A 路径代表整个任务。

| Xtensa `-fstack-usage`（同优化参数） | 基线 B | M1c B |
|---|---:|---:|
| `Executor::taskEntry` / `run` / `BtLinkModule::poll` | 48 / 96 / 96 | 48 / 96 / 96 |
| `LinkService::resume` / `dispatchPending` / `CommandRouter::handle` | 48 / 96 / 32 | 48 / 96 / 32 |
| Nav 长应答 `handleGsv` | 336 | **96** |
| `onReadLatestGsv` / `encodeNavGsv` / `writeSentence` | 560 / 384 / 176 | 560 / 384 / 176 |
| 同一次 `poll → resume` 的上述帧相加 | 1,872 | **1,632** |

该小计仅用于比较已观测的静态帧。完整峰值还受其他调用分支、Xtensa 寄存器窗口及上下文影响。HIL 的 489 B 无法静态定位到单一调用点。`PhoneCompatService.cpp` 将短应答回退的 256 B 负载移入 `[[gnu::noinline]]` 局部函数（单帧 320 B），使真实 SPP 长路径节省 240 B 栈。短路径仍供同步独立服务调用。对复现同一最深路径，单加 512 B 预计约 1,001 B 余量，若恰为上述长应答分支则约 1,241 B。以上为推算，完整 HIL 最低值待测。

`BtLinkModule` 共用 1,048 B 临时区组装 0x0A 与基站 RTCM3，基站单帧上限 1,029 B。两条生产者路径均由 kLink 同步串行调用。`LinkService::dispatchPending` 在返回前提交整帧，`SppTransport::commitReply` 和基站流均经 `spp_server_tx_commit` 当场复制到各自环，worker 后续读取环内副本。现有 `gnss_stream` 覆盖 0x0A 失败、长帧长度/CRC 和 credit 耗尽恢复，其他门禁覆盖基站成帧与提交。共享只改变临时区所有权。静态净省 1,032 B，其中原 `.bss` 省 1,048 B，`s_app` 增 16 B。

## 3. 独立于 BootArena 的任务与分配

| 子系统／任务 | 编译或源码依据 | HIL 剩余／动态实测 | 取舍 |
|---|---|---|---|
| `console` | 3,072 B 栈，IDF REPL 动态任务。UART RX 256 B + TX 1,024 B，另有驱动对象、命令表、行编辑/历史和格式化内存 | 836 B 余 | 保留栈。进一步移除 TX 可省 1,024 B 请求，需验证 VFS 路径与日志输出阻塞 |
| `esp_timer` | `esp_timer.c` 传 `ESP_TASK_TIMER_STACK`，配置 2,560 + `TASK_EXTRA_STACK_SIZE` 512 = 3,072 B。栈外有 TCB 和每个 `esp_timer_create` 的定时器对象。静态 56 B | 2,576 B 余，对应约 496 B 已触及 | `sys tasks` 直接读 FreeRTOS 字节值。Xtensa `StackType_t` 为 1 B，`prvTaskCheckFreeStackSpace` 按栈填充区计数。M1b 报的 2,560 是配置基数，读数合理。BT modem-sleep 等 IDF 自己仍可注册回调 |
| `BTU_TASK` / `BTC_TASK` | 3,072+512 = 3,584 B / 2,304+512 = 2,816 B，Bluedroid `osi_thread_create` 动态栈，另有工作队列和 TCB | 1,652 / 1,356 B 余 | 候选各减 256–512 B，须先覆盖 SDP、认证、并发吞吐和重连 |
| `btController` | `ESP_TASK_BT_CONTROLLER_STACK` 3,584+512 = 4,096 B，另有静态 L4 ISR 栈、控制器 ROM 内存及堆分配 | 2,068 B 余 | 4,096 B 为 IDF ESP32 init 校验下限。削减需改 SDK 和闭源控制器验证 |
| `hciT` | `hci_layer.c`，2,048+512 = 2,560 B，另有两个工作队列 | 未采集 | M1/M1b 台账遗漏，M1c `sys tasks` 加行，先采集再定额 |
| `Tmr Svc` | FreeRTOS 2,048 B 栈，由 IDF `port_common.c` 从堆分配，另有 TCB 与命令队列 | 未采集 | M1b 的 512 B 候选，等所有软件定时器峰值覆盖 |
| `ipc0` / `ipc1`，`idle0` / `idle1` | IPC 1,024 B/核（`-O2`），Idle 1,536 B/核（IDF `port_common.c` 从堆分配），另有 TCB；不计入 BootArena | 未采集 | IPC/flash cache 与空闲钩子要保留各自最差路径余量 |
| `main` | 3,584+512 = 4,096 B 动态栈，`app_main` 返回后删除。`AppContext::boot` 与 `withNvsBootScratch` 单帧分别 608 / 928 B | 未采集 | 仅启动阶段候选省 512 B，请先定位启动是否决定历史低水位 |
| GNSS UART2 / 4G UART | GNSS RX 2,048 + TX 512 B。4G RX 2,048、TX 0 B，事件队列 16 项。实际另计 ringbuf/信号量/驱动临时区 | 未采集 | ISR、UART 接收突发、驱动排队容量需验证。4G AT/NTRIP 已使用 `net.block`，没有 PPP 堆 |
| NVS、OLED 外设、看门狗 | NVS 静态 24 B，20 KiB 分区扫描、页/索引/句柄在运行期用堆。OLED I²C 设备与驱动，TWDT 条目与内部信号量占堆 | 未采集 | 通过分阶段堆追踪归因。NVS 分区大小与实际数据量不能直接当 RAM 数字 |
| VFS / libc / 日志 | `libvfs.a` 236 B、`libesp_libc.a` 1,068 B、`libesp_stdio.a` 40 B（静态 DRAM）。实际 libc 为 Picolibc（Newlib 兼容层），有任务/流状态与 TLS。IDF `liblog.a` 284 B 静态，加锁、标签缓存及格式化开销 | 未采集 | 保留标准流与 IDF 诊断。应用 trace/log 块另见 §1.2，线程栈额外 512 B 已计在上表 |

`sys mem` 指纹继续显示 M1 的配置基数，并追加 BTU/BTC/esp_timer 实际申请的栈字节供现场对照。IDF 内部运行期分配不受应用 G7b 白名单覆盖。计入队列、TCB、TLS、驱动、协议临时块和碎片后的总量仍未知。HIL 使用相位快照缩小范围，精确归因需单独诊断镜像，对 BT 初始化、首次连接、ACL/SPP 握手和传输按阶段做 heap trace。

## 4. 候选收益、风险与 ADR

| 候选 | 静态／源码依据 | HIL 实测证据 | 预计释放 B 与功能风险 | ADR／裁决 |
|---|---|---|---|---|---|
| 0x0A 与基站暂存共用，隔离短应答栈 | ELF 净省 1,032 B；长路径栈帧 -240 B | 暂无 M1c HIL | **+1,032 B** RAM；低，信用和引用生命周期不变 | 无需变更；已实施 |
| `link` 栈余量 | `3072 → 3584` | 旧余 489 B | **−512 B** RAM；低，增加栈余量 | 无需变更；已实施 |
| GNSS 应用环 | 4096→3072 或 2048；每完整记录另需 3 B | 旧峰值 426 B，场景覆盖有限 | +1,024 / 2,048；显式大帧或拥塞可能掉记录 | ADR-0011 审查容量策略，先测极限 |
| `rtcm.pipe`、SPP TX merge/stream/reply | 分别 4096、1024、4096、每会话 2048；完整记录与 credit 限制见 §1.2 | 缺峰值 | pipe +1,024–2,048、merge +512、stream 或 reply 待数据。减容影响突发、背压和完整应答 | ADR-0011；先测双源/双会话及 0x0A |
| SPP RX 4096→2048 ×2 | 现行 3,072 B 窗口压力用例 | 缺双会话最大用量 | +4,096；直接改变已承诺窗口 | ADR-0011 §4.5；M1/M1b 已列，本轮保留 |
| 模式化基站 RTCM 环 | `BaseRtcmRing` 内 4,096 B 载荷；运行时可从 rover 切到 base | 缺模式切换 HIL | rover 按需可省约 4,096，base 重新占用；若缩至 2 KiB 则约 +2,048，影响突发。仅挪到常驻 BootArena 的 BT 净收益约 0 | ADR-0011/0012，先确定运行期开关和禁止运行期堆约束 |
| `gnssReadbackText` 1536→1024 | ADR-0012 §2.7 交接缓存 | 缺长读回 | +512，应用读回更易截断 | 需 ADR；既有候选 |
| `io`/`net`/`spp_worker`、BTU/BTC、`Tmr Svc` / `esp_timer` | 见 §§1.2、3。timer 基数 2560→2048 | 有部分 HWM，覆盖有限 | 每任务候选 +256–512，不能按一批直接叠加。风险是罕见分支栈溢出；OLED 可能反需 256 | 任务栈的数值微调通常无需 ADR，须 HIL；改变 SDK 任务策略另审 |
| `main` 启动栈、UART/VFS、libc | 启动栈与控制台 TX 各 512 / 1,024 B 候选，Picolibc 已启用 | 缺启动堆相位和输出压力证据 | +512 仅启动。控制台 TX +1,024 涉及直写时序。切换 libc 或改 IDF 任务通用栈补偿会影响系统组件和 printf 语义 | 控制台变更按 ADR-0009 复核；SDK 选项替换需评审 |
| 既有 Production 档 | `trace.ring`+`log.ring`+`task.trace_out` 2,048+2,048+2,560 B，另有静态段差见 §5 | 暂无当前基线 Production HIL | +6,656 BootArena，缺 DEV 追踪和调试命令 | 档位已获 ADR-0016；不能代替对 DEV 的结论 |
| Bluedroid 动态环境、alarm 池、ACL | 动态环境复用 `osi_malloc`，SDP 两缓存就 6,300 B；`alarm_cbs` 50×24 B；默认双 ACL | Nav 加载后全系统 free 降约 5 KiB，无独立分配记录 | 动态环境按 M1 在 BT 模式约 0 或略负。alarm 50→30 可省 480，池耗尽风险。ACL=1 会失去双连接 | 动态环境与 alarm 需 SDK/BT 评审；ACL 需 ADR-0011 |
| BT 控制器 BLE 释放 | `spp_server_hw_init` 已调用 `esp_bt_controller_mem_release(BLE)`。IDF `esp_bt.h` 名义 BLE 专用 ROM 区 `0x3ffb09a8..0x3ffb1ddc` 共 5,172 B | 缺释放前后分区原文 | 新收益 **0**。ESP32 `bt.c` 的 `esp_bt_mem_release(BLE)` 同样归还 ROM BLE 区，链接 host 段只在参数 BTDM 时归还。Wi-Fi 启动已有 `esp_bt_mem_release(BTDM)` | 保留，双模式设计按 ADR-0017 |
| Wi-Fi/lwIP 静态与运行期 | BT 无 `esp_netif_init`、默认事件循环或 `esp_wifi_init`，只在 `WebServer.cpp` 的 Wi-Fi 分支调用。EC600U 4G 走 UART AT。仅 `libnet80211`+`libpp`+`libwpa_supplicant`+`liblwip` = 17,311 B 静态 | 无该构建的部件堆差值；W0 测得链入 Wi-Fi 牺牲约 20.5 KiB 空闲堆 | BT 路径 `wifi_stop/deinit` 无可归还的驱动堆。排除 Wi-Fi 的测试镜像有明显静态收益，量见 §5，代价是失去 AP 配置、Web 与其 OTA 入口。闭源 `.data/.bss` 运行中覆盖具有 ABI、初始化和破坏堆风险 | 保持单镜像，改方案需 ADR-0017 决议 |
| IRAM 转移 | M1 的 IRAM→Flash 实验省 25,676 B IRAM，DRAM 0 B。本构建 IRAM 未进 SRAM1。双核配置未开启字节访问模拟 | — | 现方案释放 0 B 内部 8 位堆。少量显式字对齐缓存可试 `MALLOC_CAP_32BIT`，按实际复用量计，逐条验证对齐、字节访问、DMA、cache 与 ISR 约束 | 变更内存能力或布局需评审。保留现有 IRAM 优化 |
| RTC slow 数据迁移 | 约 8,124 B slow 余量。冷路径读回文本 1,536 B 可当首个候选，基站载荷数组约 4,096 B 可另评估。RTC fast 在经典双核 ESP32 只供 PRO_CPU | — | slow 名义 +1,536 或再 +4,096，须减去新增绑定和对齐。需验证复位后初始化、两核读写、APB 吞吐、DMA 及 ULP/低功耗配额。RTC fast 通用堆 **0**，无需转单核 | 涉及链接、启动与保留 RAM，需 ADR/HIL。本轮仅方案 |
| 禁用 coredump 以缩 ISR 栈 | `freertos/Kconfig` 在 coredump 打开时每核下限 2,096。再降到 1,536 名义少 1,120 B ISR 栈 | M1 已证实下限回弹 | 丢失现场崩溃证据，ISR 峰值需另验证 | ADR-0014 评审；保留现行诊断 |

M1/M1b 未展开的项包括 TX 暂存跨路径复用、0x0A 分支叠栈、`hciT` 独立任务和配置基数差、GNSS typed 环在短窗口内的峰值与完整记录上限差异、RTC slow 冷数据、Picolibc/VFS/NVS 等运行期开销，以及多区域堆最低值的口径。此前列出的 SPP RX、基站环、读回缓冲、timer 栈、alarm 池及 Production 路线在上表重新核过依赖。

## 5. 到 40 KiB 的路线

`sys mem` 与 `sys heap` 用 `MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT`。`SystemMemory.hpp` 对含 Wi-Fi 的单镜像执行 **min ≥ 40,960 B 且 largest ≥ 32,768 B**。ADR-0017 §3 明定 BT 负载历史最低 40 KiB；`largest` 守门值由实现沿用 ADR-0011 的连续块预算。Wi-Fi 配置模式的 ADR 验收是浏览器与 1 Hz 状态正常时 `free ≥ 40 KiB`，应按场景另核。Wi-Fi-off 独立镜像的代码预算为 ADR-0011 的 81,920 B，不能拿来替代单镜像验收。

IDF `heap_caps_get_minimum_free_size` 按区求历史最低再相加，低点可能来自不同时间。`largest` 是采样当时的最大单块，不能用总 free 推导。`status` 的默认堆和 `sys mem` 的重叠 capability 视图不可相加。调度方记录精确 B 和阶段。若将来希望用业务稳态低水位做额外观察，可以另量阶段峰值并保留全启动预算，任何替代需 ADR-0017 评审。

按控制台的 1,024 进制，旧 Nav `31.1 KB` 约 31,846 B（显示舍入），距目标约 **9,114 B**。任务卡约 9.8 KB 是粗估。最大块 34.0 KB 约 34,816 B，当时余约 2,048 B。净省 520 B 后，DEV 推算仍缺 **约 8,594 B**。构建 profile 的可归因差异见下表。堆 `min` 是否随静态/请求容量一比一变化、`largest` 会落在哪段，均需 P2 重测。

| 本地构建 | ELF DRAM B | IRAM B | BT + 4G BootArena 请求 B | 对照结论 |
|---|---:|---:|---:|---|
| M1c DEV | 98,259 | 116,139 | 58,604 | 比旧 DEV 净省 520 B，按旧 HIL 推算离目标约 8,594 B |
| M1c Production | 97,883 | 116,139 | 51,948 | 比 M1c DEV 多省 376 + 6,656 = 7,032 B。叠加 M1c 后按旧 DEV HIL 推算约 39,398 B，仍差约 **1,562 B** |
| M1c Wi-Fi-off（对照） | 79,919 | 87,699 | 58,604 | 比 M1c DEV 省 18,340 B 静态 DRAM。构建裁掉配网功能且预算口径改变 |

优先复测 M1c DEV 与既有 Production（同板、同 4G/NTRIP、同 Nav 负载）。Production 仍差时，先用 GNSS 10/20 Hz、大 SATSINFOA/HEADINGA、RTCM 堵塞和双 SPP 窗口验证能否回收 `gnss.app_ring` 1,024–2,048 B，以及 `io`/`net` 分别 256–512 B。若大帧需要原环，先试 RTC slow 的读回交接区，并核实基站环按需和常驻模式的净收益。DEV 若需同等门槛且保留追踪，需要进一步验证 RTC slow 加上已列的环和栈候选，或由 Architect 评估模式/打包策略。各候选可能取用同一块 RAM 或改变低水位相位，不能将所有上限直接求和。OLED 若需补栈，同步计入预算。

## 6. 请调度方执行的控制台命令清单

构建产物用 `builds/m1c-idf/rtk_main.bin`（DEV）与 `builds/m1c-production/rtk_main.bin`（Production 对照）。调度方按其既有授权负责装载，记录镜像 SHA256。在每个镜像的单次冷启动内按顺序采集 A→D，阶段间避免重启或清零计数。先记录启动日志中的 Arena 与 heap，再执行长输出命令。表内 `rtcm stats`、`gnss status`、`gnss sats` 和 `radio wifi` 属于 DEV。Production 以 `status rtcm`、`status gnss` 取对应快照，配网使用板型已有的按键入口。

| 阶段 | 操作与命令 | 核对 |
|---|---|---|
| A. P2 冷启动，BT 模式，无手机 | `sys info`、`sys boot`、`sys heap`、`sys mem`、`sys tasks`、`net status` | 确认 `m1_sdkconfig=applied`，记录 `.data`/`.bss`、20 块的 req/act、任务名与 HWM。DEV `task.link=3584`，`esp_timer_stack` 基数 2560、申请 3072。若 4G 已自动拨号，保留启动原文并标注该采样点相位 |
| B. 4G PDP up、NTRIP streaming，无手机 | `net status`、`ntrip status`、`sys heap`、`sys tasks`、`rtcm stats`、`gnss status` | 记第一处低水位下降、环高水位及丢帧计数 |
| C. Nav 连接并打开卫星页，1 min 与 10 min | `sys heap`、`sys mem`、`sys tasks`、`status link`、`status`、`rtcm stats`、`gnss status`、`gnss sats`、`ntrip status` | 收集一次长 0x0A 应答的长度/CRC 与缓存一致性。检查内部堆预算和 `link`，按本轮约 25% 余量取 896 B 为复测判据。OLED 复核 ≥528 B |
| D. 保持 Nav，再连报警器 | `sys tasks`、`sys heap`、`status link`、`rtcm stats`、`gnss status` | DEV 覆盖正常配对、重复重连、Nav 写入 APN 后重拨、0x11 源表及基站 RTCM 流并发。另用 ADR-0011 既有 3 KiB SPP 窗口压测。检查两路 credit/截断、无丢帧新增、无 TWDT/复位，重连后 `free` 稳定 |
| E. 单独冷启动 Wi-Fi 配置回归 | `sys boot`、`sys mem`、`sys tasks`、`status` | 执行已有 `radio wifi` 流程，浏览器连 AP 并观察 1 Hz 状态。核对当前 `free` 和模式切换后的 BT/Wi-Fi 台账。完成后用既有返回蓝牙流程 |

每个阶段报告 `INTERNAL|8BIT` 的 `free/min/largest` 精确字节、任务 HWM、各环最大占用和丢弃增量，保留原始输出。若 DEV 要拆开 4G 启动最初阶段，可用预配的延迟拨号场景，或受控使用 `net power off`/`net power on` 另起对照，标明它们改变机器的状态。上板通过以精确字节、业务负载及 10 min 判据为准。

## 7. 验证、修改范围与证据

`tools/ci/run_gates.sh --base 60b2218 --prefix m1c` 最终退出 0，**46 PASS / 0 FAIL**。

| 门禁 | 结果 |
|---|---|
| G1 | **PASS**。冻结哈希全部通过 |
| G2 / G2b | **PASS**。15 套普通与 15 套 ASan/UBSan 检查，包含 LeakSanitizer。主机组合根各 228 个用例 |
| G3 / G3b | **PASS**。7 个主镜像配置与 ESP32、ESP32-C3 纯组件构建，全部 0 warning。主构建 `sdkconfig` 吸收 57 项 defaults |
| G5 / G5b | **PASS**。格式校验与 clang-tidy 173 个文件，0 条发现 |
| G6 | **PASS**。相对门禁基线检查 335 个函数，0 个不合格 |
| G7b / G7c | **PASS**。运行期堆白名单和 NONE+Wi-Fi CLI 隔离 |
| P2 HIL | **NOT_RUN**。控制台命令见 §6 |

初次沙箱内运行的 LSan 附加线程返回 EPERM，G6 的 `uvx --offline` 也无法写本机缓存。最终完整门禁经授权在沙箱外运行，保留 sanitizer 配置。G6 经构建目录内的本地入口调用已有缓存 lizard 1.26.1，并将新增函数的说明归入其 Doxygen 块。未安装依赖。初次日志保存在 `builds/m1c-audit/gates-sandbox.log`，最终日志为 `builds/m1c-audit/gates.log`。

修改包括 `main/AppContext.hpp`、`BtLinkModule.{hpp,cpp}`、`BtLinkGnss.cpp`、`components/link_core/services/PhoneCompatService.cpp`、`SystemCmds.cpp`、`tools/ci/run_gates.sh` 和本报告。构建门禁从各自构建目录使用 `sdkconfig`，主构建完成后对该文件执行 freshness 检查。冻结文件校验覆盖 `sdkconfig.defaults`、ADR 和既有契约文件。公共头与协议接口维持既有用法。

证据路径相对于 `RTK_main`。基线与 M1c 分别在 `builds/m1c-baseline`、`builds/m1c-idf`。用 `idf.py -B builds/<名> -DSDKCONFIG=builds/<名>/sdkconfig build`，`python -m esp_idf_size --archives|--files builds/<名>/rtk_main.map` 与 `xtensa-esp-elf-size -A`、`xtensa-esp-elf-nm -S --size-sort --radix=d -C` 取段及符号。`builds/m1c-audit/` 保存命令输出、重放实际编译命令生成的 `.su` 和门禁汇总。`builds/m1c-logs/` 保存各门禁日志。P2 新 HIL、高风险容量方案和精确运行期归因均为 **NOT_RUN**。

M1c-FINISHED
