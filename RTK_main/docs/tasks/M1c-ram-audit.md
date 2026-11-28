# M1c — 内存全面复查：M1/M1b 之外的遗漏与进一步优化

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1c，分支 `feat/m1c-ram`，基线 = `feat/n2-ntrip` 当前 HEAD（含 N2f、M1、M1b）。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix m1c`。冻结文件只追加；不改 frozen.sha256、ADR、PROGRESS。
- 报告：docs/reports/M1c-ram-audit.md，最后单独一行输出完成标记 M1c 加连字符加 FINISHED。
- **不要上板、不要 OTA、不要占用 /dev/ttyUSB0**；需要的实测写成"请调度方执行的控制台命令清单"。
- 构建用独立 sdkconfig：`idf.py -B builds/<n> -DSDKCONFIG=builds/<n>/sdkconfig build`（根 sdkconfig 过期会让 defaults 不生效，见 M1b）。

## 已有工作（先读，不要重复）
docs/reports/M1-bt-mode-heap-reduction.md、docs/reports/M1b-bt-heap-hil-gap.md 及其候选清单。

## HIL 实测（2026-11-28，P2 v1.41 整机，DEV 配置，新 sdkconfig 已生效 `m1_sdkconfig applied`）
| 状态 | free | min | largest |
|---|---|---|---|
| 蓝牙模式，4G 拨号 + NTRIP streaming，无手机 | 39.2 KB | 35.5 KB | 34.0 KB |
| 同上 + Nav 连接、卫星页 1 分钟 | 34.3 KB | 31.1 KB | 34.0 KB |
目标（adr0017）：min ≥ 40,960 B，largest ≥ 32,768 B。差约 9.8 KB。
静态 data 52,635 B + bss 46,656 B = 99,291 B；BootArena 58,112 B / 20 块（spp.rx.0/1 各 4096、spp.tx.stream.phone 4096、gnss.demux 4096、rtcm.pipe 4096、gnss.app_ring 4096（hwm 426 B）、log.ring、trace.ring、各任务栈等）。
Nav 连接时任务栈剩余：link **489 B**（危险，需加栈或降峰值）、spp_worker 1024、io 1472、net 1776、console 836、oled 480、trace_out 976、BTU 1652、BTC 1356、btController 2068；esp_timer 报 hwm 2576 B > 栈 2560 B（读数可疑，请查 `sys tasks` 实现）。

## 要做
1. 独立复查全部内部 RAM 去向：静态 .data/.bss 前 N 大符号（map/esp_idf_size --archives/--files）、BootArena 每块按实测 hwm 是否过大、各任务栈、BT 控制器/Bluedroid 运行期分配、lwIP/WiFi 在蓝牙模式是否仍占用、IDF 组件（esp_timer、console、vfs、newlib、log）、IRAM→DRAM 可迁移、可放 RTC slow/fast memory 的数据、蓝牙模式下可释放的 WiFi/BLE 内存（如 esp_bt_mem_release BLE）、ADR-0017 预算口径本身。
2. 每项给：预期收益（B）、依据（实测/静态/推算分列）、风险、对功能的影响、是否需 ADR 评审。指出 M1/M1b 遗漏的项。
3. link 任务 489 B 余量：给出峰值来源与修复（优先降峰值，其次加栈），计入内存账。
4. 实施低风险项并过门禁；高风险项只写方案。
5. 给出调度方执行的 HIL 命令清单。

## 验收
- 门禁全绿；报告含完整 RAM 去向表、遗漏项、已实施项静态收益、剩余到 40 KB 的路线。
