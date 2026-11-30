# M1d 第一期：缓冲区峰值计数器 + 堆低水位相位记录（只测量，不改容量）

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1d，分支 `feat/m1d-peaks`，基线 = `hil/n2-all` 24568e0（含 N2*、M1、M1b、M1c）。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix m1d`。冻结文件只追加；不改 frozen.sha256、ADR、PROGRESS。
- 报告：docs/reports/M1d-buffer-peaks.md，最后单独一行输出完成标记 M1d 加连字符加 FINISHED。
- **不要上板、不要 OTA、不要占用串口**；实测由调度方执行，报告给出命令清单。
- 构建用独立 sdkconfig：`idf.py -B builds/<n> -DSDKCONFIG=builds/<n>/sdkconfig build`。

## 背景
- 现状（HIL，DEV，P2 v1.41，蓝牙 + 4G NTRIP + Nav 连接）：内部 8 位堆 min 约 32.4 KB，目标 min ≥ 40,960 B 且 largest ≥ 32,768 B（ADR-0017 §3）。
- 先读 docs/reports/M1c-ram-audit.md §1.2、§4、§5：各 BootArena 块的裁剪结论都卡在“缺峰值”。本卡只补齐数据，第二期按实测定容量。
- 第二期候选（仅供本卡确定要测什么，**本卡不实施**）：
  1. `gnss.app_ring` 与 `spp.tx.stream.phone` 合并，worker 从环 peek→拷入 merge_buf→commit（需修订 ADR-0011 D4/D8）；
  2. `spp.tx.reply.*`、`spp.rx.*` 按实测缩容（0x0A 需 1,048 B 整帧 credit，reply 不得低于它）；
  3. `rtcm.pipe` / `gnss.demux` 视双源 RTCM 与最长帧实测再定（demux 受解码器 kMaxFrame=4096 约束）；
  4. `io`/`net`/`spp_worker` 栈按 HWM 保留 max(25%, 512 B) 余量。

## 要做
1. **峰值计数器**（自启动起累计，单调；`reset` 后清零）。每项给：容量、最大占用、最大单条记录/帧长度、满/拒绝/覆盖次数（已有的复用，不重复造）：
   - `spp.rx.0/1`：已有 rx high_water，补“该会话当前角色”（PHONE/ALARM/未识别）以及 probe 阶段（角色确定前）的最大占用。
   - `spp.tx.reply.0/1`、`spp.tx.stream.phone`：现有 `tx_stats.high_water` 把各环混在一起，拆成每环各自 hwm、最大单次 reserve 长度、reserve 失败（无空间）次数。
   - `spp.tx.merge`：最大单次提交长度；全局/每会话在途最大值。
   - `gnss.app_ring`：已有 hwm；补按 type 的最大单条记录长度与 oversize 丢弃，以及每个读者的最大落后字节（lag）。
   - `gnss.demux`：最大缓冲占用；按解码器（NMEA/UnicoreHash/UnicoreBin/UBX/RTCM3）的最大帧长；超长/重同步丢弃计数。
   - `rtcm.pipe`：最大占用、最大单帧、满丢计数，按来源（phone/ntrip）分列（N2 已有的计数复用）。
   - `BaseRtcmRing`、`gnss.latest`（每类最大长度）、`log.ring`（已有 max_used）、`trace.ring`（覆盖次数/最大积压）。
   - GNSS UART2、4G UART：驱动 RX 缓冲最大积压（在现有读取点采样 `uart_get_buffered_data_len`），以及 FIFO/缓冲溢出事件计数。
2. **堆低水位相位**：在已有的低优先级周期上下文（不新建任务）以 ≤100 ms 周期读 `heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)`；每次创新低时记录 uptime、当时 free/largest、SPP 会话数与角色、在途数、4G/NTRIP 阶段、GNSS 输出状态。保留最近 4 次新低。说明采样周期对瞬时峰值的覆盖局限。
3. **输出**：新增只读命令 `sys bufs`（所有档位可用，Production 也要能看）与 `sys bufs reset`（DEV 档）；末行 `OK`/`ERR`，长输出不得超出控制台单次输出约束。`sys mem` 不改格式，可在末尾提示 `sys bufs`。
4. **约束**：
   - 实时路径（BTC 回调、kLink、kIo、spp_worker）只做整数比较/赋值，放在已有锁/临界区内或用单写者字段；不加锁、不打印、不分配。跨任务读取用快照，允许读到轻微不一致但不得撕裂（32 位对齐字段）。
   - 静态 DRAM 增量 ≤ 384 B（报告给 ELF 前后），IRAM 0，BootArena 0。Production 档同样编入。
   - 不改任何缓冲容量、栈大小、协议行为。
5. **主机测试**：峰值更新/复位、按角色归档、按解码器归档、低水位相位环（4 条覆盖）；新用例在基线上失败。
6. **HIL 命令清单**（请调度方执行）：同一次冷启动内 A→D 顺序采集，每阶段 `sys heap`、`sys tasks`、`sys bufs`：
   - A 蓝牙冷启动无手机；B 4G PDP + NTRIP streaming；
   - C1 Nav 连接卫星页 10 min；C2 断开 Nav，连接 Survey App（默认推送，流量最大场景）10 min，期间切换高频输出（10/20 Hz）与显式 SATSINFOA/HEADINGA 订阅；
   - D 保持手机，再连报警器，做重复重连与 0x11 源表拉取、手机与 NTRIP 来源切换。
   - 每阶段结束 `sys bufs reset` 前先保存输出。

## 验收
- 门禁全绿；报告含：新增计数器清单（位置、线程、更新代价）、ELF 前后 DRAM/IRAM、HIL 命令清单、`sys bufs` 示例输出（主机模拟即可，标明非实测）。
