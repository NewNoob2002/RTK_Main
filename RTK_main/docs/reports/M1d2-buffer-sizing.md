# M1d2 缓冲缩容与堆相位复位

分支 `feat/m1d2-sizing`。固件对照为 `f0e52b9`，门禁基线为 `60b2218`。ESP32 使用本机 ESP-IDF v6.1 与 `idf6.1_py3.14_env`。容量依据为任务卡提供的 P2 CM680 DEV 实测，原始记录在 `docs/reports/m1d-hil/`。

## 容量与风险

| 缓冲 | 前 → 后 | 实测峰值或协议上限 | 新容量 ÷ 峰值 | 风险 |
| --- | ---: | ---: | ---: | --- |
| SPP RX，每会话 | 4,096 → 2,048 B | C2 1,181 B，单次 DATA_IND 990 B | 1.73× | 可用 2,047 B。突发叠加、报警器重连和较大请求窗口可能触发 `rx_dropped`，收端沿用现有重同步。 |
| SPP reply，每会话 | 2,048 → 1,312 B | 0x0A 整帧 1,048 B | 1.252× | 一个最大应答占用后只剩 264 B，普通 280 B credit 暂停至 worker 归还空间。0x11 最大线路帧为 268 B，待复测源表查询的排队和恢复。 |
| RTCM 共享管道 | 4,096 → 2,048 B | C2 手机 1,196 B，C1 NTRIP 1,024 B，最大线路帧 1,029 B | 1.71× / 2.00× / 1.99× | 可用 2,047 B。两个最大帧需要 2,058 B，连续突发时第二帧可能整帧丢弃。 |
| GNSS UART RX | 2,048 → 1,536 B | C2 328 B | 4.68× | 460,800 baud、8N1 的名义空环停顿预算由 44.44 ms 降至 33.33 ms。在维护可设置的最高 2,000,000 baud 下，新值为 7.68 ms。 |
| 4G UART RX | 2,048 → 1,024 B | C1 360 B，C2 327 B | 2.84× | 460,800 baud、8N1 的名义空环停顿预算由 44.44 ms 降至 22.22 ms。启动速率 115,200 baud 下由 177.78 ms 降至 88.89 ms。 |

UART 预算按 `容量 × 10 / baud` 计算，未计入 FIFO。按观测峰值作为已有占用，460,800 baud 时 GNSS 剩约 26.22 ms，4G 剩约 14.41 ms。IDF UART 驱动按批次将数据送入 RX 环，任务停顿、环内已有数据及并发负载影响实际溢出时刻。留意 `fifo_ovf`、`buffer_full` 和 4G 重拨。

两个 RTCM 来源同时满速时，仲裁在任一时刻仅接纳活动来源，非活动来源按来源拒绝。切换后，已排队的旧来源字节仍可占用管道。当写者已占用或空位不足，后来的手机帧或 NTRIP 提交块会整体拒收，保留已入队字节并累计 `capacity_drops`。NTRIP 块边界可跨 RTCM 帧，容量丢块可能破坏跨块帧，接收端需重新同步。两来源的占用峰值均为共享管道观察值。

### 与任务卡及 ADR 的差异

- 任务卡的 1,280 B 只比 1,048 B 多 22.1%。至少 25% 需要 1,310 B。按确认采用 4 字节对齐的 1,312 B，编译期断言用 `DEV_PROTO_NAV_GSV_MAX_FRAME` 验算该下限。
- 冻结的 `SPP_SERVER_REPLY_CAPACITY` 保留为 2,048 B 的驱动上限。产品传入 `SPP_SERVER_BOOT_REPLY_CAPACITY`，驱动在预留、写入、取块及完成回收时使用各槽的绑定容量。原调用方仍可绑定 2,048 B。冻结的 `kRtcmPipeBytes` 保留历史值，当前装配、诊断与测试统一使用 `RtcmPipe::kStorageBytes`。静态断言以扣除空满判别字节后的可用容量校验 RTCM3 最大帧的 125%。
- `sdkconfig.defaults` 没有显式 SPP RX 条目。产品用 ESP-IDF 自动加载的 `sdkconfig.defaults.esp32` 设置 2,048 B。冻结的组件 Kconfig 默认仍为 4,096 B，host 无配置回退为 2,048 B。已有显式配置仍可覆盖默认值，复测应检查独立生成的 `sdkconfig`。
- ADR-0011 §4.5 的名义 3,072 B 发送窗口以旧容量为前提。新条件为未回复的请求线路字节、额外 DATA_IND 突发和安全余量合计不超过实际空闲量，空环为 2,047 B。例如按 990 B 实测额外突发预算，3 条 280 B 请求占 840 B，合计 1,830 B，留 217 B。4 条已超该预算。实测突发大小只是该场景观测量，窗口值仍需 HIL 验证。ADR、PROGRESS 和冻结清单保持原版本。

GNSS demux 保留 UM SATSINFOA 的 4,096 B 工作区。GNSS App 环、手机流环、link 栈和 OLED 栈沿用已有配额。此前 HIL 对报警器、0x11、来源切换、UM SATSINFOA 和 20 Hz 的覆盖仍待补齐。

## 诊断与代码位置

`sys bufs reset` 用复位时当前空闲堆建立窗口基准，清空最近四条记录。双核 Idle hook 共用原 50 ms 节拍，只有 `sampled_free` 创窗口新低才归档。跨复位完成的旧采样按窗口代数丢弃。每条的 `boot_min` 仍取 `heap_caps_get_minimum_free_size`，代表 IDF 的开机历史信息。采样无法捕获两次读取之间的短暂下降，状态字段也具有各发布者的采样时差。复测应同时看 `sys heap` 的历史最低值与 `heap.phases` 的采样相位。

- SPP 容量和装配涉及 `sdkconfig.defaults.esp32`、`components/spp_server` 的启动存储头、绑定和 TX 实现、`main/app/BootBuffers.cpp` 与 `main/modules/bt_link/BtLinkModule.cpp`。
- RTCM 与 UART 容量集中在 `main/modules/gnss/RtcmPipe.hpp`、`GnssModule.hpp` 与 `main/modules/net/NetModule.hpp`。
- `DemuxMeasurement.hpp` 移到组件的 `include/demux/`，组件内部、GNSS 和 host 测试统一通过 `demux/DemuxMeasurement.hpp` 引用。
- `main/modules/system/BufferMeasurements.hpp` 与 `SystemBufferPeaks.cpp` 更新复位语义和输出。`tools/main_host_check` 覆盖容量、RTCM 边界和相位复位，`tools/t13_host_check` 覆盖旧应答环与产品应答环并存及最大帧预留和发送。

## BootArena 与 ELF 对照

| BootArena 项 | `f0e52b9` | M1d2 | 节省 |
| --- | ---: | ---: | ---: |
| SPP RX 两块 | 8,192 B | 4,096 B | 4,096 B |
| SPP reply 两块 | 4,096 B | 2,624 B | 1,472 B |
| RTCM pipe | 4,096 B | 2,048 B | 2,048 B |
| 上述五块合计 | 16,384 B | 8,768 B | **7,616 B** |
| host 启动台账，16 块 requested | 49,152 B | 41,536 B | **7,616 B** |
| P2 BT + 4G DEV，20 块 requested，按目标配置计算 | 58,604 B | 50,988 B | **7,616 B** |

P2 小计在 host 台账基础上把日志环换成目标配置的 2,048 B，并加 kNet 栈 3,584 B、`NetBlock` 3,820 B、OLED 栈 3,072 B 和帧缓冲 1,024 B。UART 驱动从 IDF 堆分配 RX 字节环，GNSS 省 512 B，4G 省 1,024 B。两类动态请求量共省 **9,152 B（8.94 KiB）**。实际堆最小值与最大连续块受分配时序和碎片影响，需 P2 复测。

DEV 镜像用同一 ESP-IDF、Xtensa GCC 15.2 和独立 sdkconfig 构建。两份配置的有效取值只在 SPP RX 容量上有差异。ELF 段用 `xtensa-esp-elf-size -A` 读取，`NetBlock` 字节数用 `xtensa-esp-elf-readelf --debug-dump=info` 核实，两版均为 3,820 B。

| DEV 项目 | `f0e52b9` | M1d2 | 变化 |
| --- | ---: | ---: | ---: |
| `.dram0.data` | 53,003 B | 53,019 B | +16 B |
| `.dram0.bss` | 45,704 B | 45,704 B | 0 B |
| 静态 DRAM 小计 | 98,707 B | 98,723 B | +16 B |
| IRAM vectors + text | 116,139 B | 116,139 B | 0 B |
| `.flash.rodata` | 287,180 B | 287,244 B | +64 B |
| `.flash.text` | 1,225,364 B | 1,225,448 B | +84 B |
| `rtk_main.bin` | 1,682,112 B | 1,682,272 B | +160 B |

计入 16 B 静态 DRAM 增量后的净预算节省为 **9,136 B**。

## HIL 复测清单

由调度方在同次冷启动按 A → B → C1 → C2 执行。每阶段保存 `sys heap`、`sys tasks`、`sys bufs` 原始结果后执行 `sys bufs reset`。记录镜像哈希。Production 使用前三条只读命令。

| 阶段 | 操作及命令 |
| --- | --- |
| A | BT 模式冷启动，无手机。执行 `sys info`、`sys boot`，记录自动拨号是否已启动。 |
| B | 等待 4G PDP 成功且 NTRIP 连续流送，执行 `net status`、`ntrip status`。 |
| C1 | Nav 连卫星页 10 min，记录一次 0x0A 查询。建链前复位相位窗口，建链后查看 `heap.phases` 与 `sys heap`。 |
| C2 | 断开 Nav，连接 Survey App，启用手机网络 RTCM，与 4G NTRIP 同时运行 10 min。执行 `gnss rate 10`，复测 `gnss rate 20`，从 App 显式订阅 SATSINFOA 和 HEADINGA，然后执行 `gnss out show`。 |
| 扩展 | 有设备时接入报警器并重复重连，触发 0x11 源表，执行 `config set rtcm.source phone` 与 `config set rtcm.source ntrip`，采集 `status link`、`status rtcm`、`ntrip status`，最后恢复现场原来源配置。UM 型号另测 SATSINFOA。 |

重点比对每槽 RX `drops`、应答 `no_space` 和恢复、管道 `capacity_drops`、UART 溢出、link 栈剩余和堆历史最低值。

## 验证

| 命令或环境 | 结果 | 证据 |
| --- | --- | --- |
| `ctest --test-dir builds/m1d2-main_host_check --output-on-failure`（完整门禁 G2） | PASS | 232 项。RTCM 最大帧 1,029 B 在恰好够用的 host 空间中写入，容量不足时保持旧数据。Host StreamBuffer 替身允许用满存储，目标可用上限另由 IDF 的单字节保留和编译断言核实。堆测试覆盖 SDK 最低值持平时的新采样低点、环覆盖和跨复位拒收。 |
| `ctest --test-dir builds/m1d2-t13_host_check --output-on-failure`（完整门禁 G2） | PASS | 47 项。缩容槽恰好剩 1,048 B 时完整预留、提交、发送和恢复。1,049 B 请求在相同空余量下拒绝。旧装配槽保持 2,048 B 行为。 |
| `boot_alloc_check_on`（基线与当前） | PASS | `builds/m1d2-baseline-host.log` 与当前门禁构建的二进制，16 个 owner 不变，申请量由 49,152 B 降为 41,536 B。 |
| `idf.py -B builds/m1d2-idf -DSDKCONFIG=<独立 sdkconfig> size`、`xtensa-esp-elf-size -A`、`xtensa-esp-elf-readelf --debug-dump=info` | PASS | `builds/m1d2-size.log`，基线和当前 ELF 的段表分别为 `elf-sections.txt`、`elf-sections-final.txt`，两份构建目录均有 `netblock-size.txt`。 |
| `python3 -I tools/ci/check_sdkconfig_fresh.py --sdkconfig <各配置> --defaults sdkconfig.defaults.esp32` | PASS | 七种主镜像均生成 `CONFIG_RTK_BT_SPP_RX_BUF_SIZE=2048`。 |
| `sha256sum -c --quiet docs/frozen.sha256`、`git diff --check` | PASS | 冻结哈希和差异空白校验。 |
| 最小 ASan/UBSan 程序在沙箱内运行 | FAIL | LeakSanitizer 线程附加受限。完整门禁经批准在沙箱外运行，保留 sanitizer 参数。 |
| 前两轮 `tools/ci/run_gates.sh --base 60b2218 --prefix m1d2` | FAIL | 45 项通过，G5b 各报 52 条，均为两处断言的比例常量命名，同一头文件被多次诊断。修正后单独的 G5b 检查 176 个文件，0 条发现。 |
| 最终 `tools/ci/run_gates.sh --base 60b2218 --prefix m1d2` | PASS | 46 通过，0 失败。15 套普通及 15 套 ASan/UBSan host 门禁，7 个主镜像、ESP32 和 ESP32-C3 纯组件目标，冻结、格式、Doxygen、clang-tidy、运行期堆白名单及 NONE + Wi-Fi CLI 隔离全部通过。 |
| HIL、OTA、烧录、串口 | NOT_RUN | 由调度方安排 HIL。 |

完整日志在 `builds/m1d2-gates.log` 和 `builds/m1d2-logs/`。增量文档检查覆盖 452 个函数，0 个不合格。基线和候选首次配置均有已有的 CMake 提示，主镜像编译告警门禁通过。

M1d2-FINISHED
