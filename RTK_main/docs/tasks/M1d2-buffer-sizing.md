# M1d 第二期 A：按实测峰值缩容（不改 ADR 契约）

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1d2，分支 `feat/m1d2-sizing`，基线 = `feat/m1d-peaks` f0e52b9（含第一期 `sys bufs`）。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix m1d2`。冻结文件只追加；不改 frozen.sha256、ADR、PROGRESS。
- 报告：docs/reports/M1d2-buffer-sizing.md，最后单独一行输出完成标记 M1d2 加连字符加 FINISHED。
- **不要上板、不要 OTA、不要占用串口**；HIL 由调度方执行。
- 构建用独立 sdkconfig：`idf.py -B builds/<n> -DSDKCONFIG=builds/<n>/sdkconfig build`。

## HIL 实测（2026-11-30，P2 整机 CM680，DEV，f0e52b9；原始输出见 docs/reports/m1d-hil/）
| 缓冲 | 容量 | B：4G+NTRIP 无手机 | C1：Nav 卫星页 10 min | C2：Survey 手机网络 RTCM + 4G NTRIP，10 Hz，10 min |
|---|---|---|---|---|
| 堆 free/min/largest | — | 39,952/36,128/34,816 | 34,700/**29,960**/32,768 | 34,284/29,960/32,768 |
| spp.rx.0 | 4096 | — | 26 | **1,181**（单次 indication 990） |
| spp.tx.reply.0 | 2048 | — | 1,048（0x0A 整帧） | 1,048 |
| spp.tx.stream.phone | 4096 | — | 399 | 674（单次 reserve 47） |
| spp.tx.merge | 1024 | — | max_submit 160，在途峰值 1/4 | 同 |
| gnss.app_ring | 4096 | 0 | 426 | 656 |
| gnss.demux | 4096 | 156 | 156 | 104（CM680：NMEA≤47，BESTPOSB 104） |
| rtcm.pipe | 4096 | ntrip 919 | ntrip 1,024 | phone 1,196 / 单帧 357 |
| uart.gnss / uart.4g | 2048/2048 | 122/125 | 221/360 | 328/327 |
| 栈剩余 link/io/spp_worker/net | — | 2352/1360/1568/1776 | 832/1168/—/— | 832/1152/—/— |
- 全程 drops/no_space/capacity_drops/fifo_ovf/buffer_full 均为 0。
- 最低堆来自 Nav **建链瞬间**（uptime 181.8→183.6 s，2 s 内跌 ~6 KB，此时 SPP 会话数仍为 0），之后 20 min 无新低。
- 未覆盖：报警器（固件未完成）、0x11 源表、来源切换、UM 系列 SATSINFOA（CM680 unsupported）、20 Hz（CM680 拒绝）。

## 要做（每项给前后容量、依据峰值、余量倍数、风险）
1. `SPP_SERVER_RX_BUF_SIZE`（`CONFIG_RTK_BT_SPP_RX_BUF_SIZE`）4096→2048：峰值 1,181 的 1.7×。核对 sdkconfig.defaults、各 builds 配置、Kconfig 默认与 ADR-0011 §4.5 文字是否需追加说明（只追加到报告，不改 ADR）。
2. `SPP_SERVER_REPLY_CAPACITY` 2048→1280：须 ≥ 0x0A 整帧 1,048 B + 25%；加 `static_assert` 绑定 0x0A 最大帧长常量，防止以后 0x0A 变长时静默失败。
3. `kRtcmPipeBytes` 4096→2048：须 ≥ RTCM3 最大帧 1,029 B × 1.25；双源同时满速时的丢帧行为写进报告。
4. GNSS UART RX 2048→1536、4G UART RX 2048→1024（IDF 堆）：按波特率算出可承受的任务停顿时间写进报告。
5. **不动**：gnss.demux（UM 系列 SATSINFOA 最大 4,096 B，ADR-0011 §3.3）、gnss.app_ring / stream.phone（第二期 B 合并，需 ADR 修订）、link 栈（剩 832 B）、oled 栈。
6. 顺手修：
   - `main/modules/gnss/GnssModule.cpp` 用 `../../../components/stream_demux/private_include/DemuxMeasurement.hpp` 跨组件引用私有头，改为组件公开接口（或在 stream_demux 的 CMake 里正式导出）。
   - `sys bufs reset` 后 `heap.phases` 只在突破**开机以来**的全局 min 时才记录，复位后基本永远是 0 条。改为复位后跟踪“复位以来”的最低 free（采样值），并在输出里注明这是采样值、与 `heap_caps_get_minimum_free_size` 区分。
7. 主机测试覆盖 2、3 的边界（1,048 B 帧刚好能预留；RTCM 1,029 B 帧刚好能写入）与 6 的复位语义。

## 验收
- 门禁全绿；报告给出 ELF/BootArena 前后对比和预计堆收益（约 9 KB，其中 BootArena 约 7.6 KB，IDF 堆约 1.5 KB）；给出复测命令清单（同 docs/reports/M1d-buffer-peaks.md 的 A/B/C1/C2）。
