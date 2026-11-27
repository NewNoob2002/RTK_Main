# M1 — 蓝牙模式内部 RAM 回收（整机堆余量）

- 分支/工作树：新建 `feat/m1-heap`，基线 = `feat/n2-ntrip` 当前 HEAD（N2–N2d 与 HIL 修复 f856319/bc30da9 均在内）。若 N2 已合入 main，则从 main 拉。
- 门禁：`tools/ci/run_gates.sh --prefix m1 --base <基线>`（先 `. ~/esp/esp-idf/export.sh`）。
- 报告：`docs/reports/M1-bt-mode-heap-reduction.md`；完成时最后一行单独输出完成标记 M1 加连字符加 FINISHED。
- 冻结文件只允许追加；不改 `frozen.sha256`（由调度方重算）、ADR、PROGRESS。

## 问题（2026-11-27 整机 HIL，P2 v1.41，SN 1826M0056，蓝牙模式，4G 关）
- 控制台 `sys heap`：free 19,468 B，min 15,688 B，largest 15,872 B；`internal_budget FAIL`（ADR-0017 要求 min ≥ 40,960 B、largest ≥ 32,768 B）。旧固件运行 854 s 后 min 9,808 B。开发板（无 GNSS/OLED）同场景约 45 KB。
- 配网模式（BTDM 已释放、4G 开）：free ≈ 63 KB，min ≈ 56 KB，PASS。差额主要是蓝牙控制器 + Bluedroid。
- `sys boot` 堆走势（B）：console 后 125,348 → alloc 55,380（BootArena 69,888，20 块）→ system 25,776（蓝牙栈启动约 −29.6 KB）→ io 19,676 → net 15,952。
- `sys mem`：静态 data 55,099 + bss 45,592 = 100,691 B。BootArena 大项：gnss.latest 6,144；spp.rx.0/1、trace.ring、log.ring、gnss.demux、rtcm.pipe、spp.tx.stream.phone、gnss.app_ring 各 4,096；task.link/io/net 各 4,096；net.block 3,840；task.trace_out/oled 各 3,072；spp_worker 2,560；spp.tx.reply.0/1 各 2,048。
- 相关 sdkconfig：`BT_ACL_CONNECTIONS=2`、`BTDM_CTRL_BR_EDR_MAX_ACL_CONN=2`、`BTDM_CTRL_BR_EDR_SCO_DATA_PATH_PCM=y`（SCO 未使用）、`BT_BTU_TASK_STACK_SIZE=4352`、`BT_BTC_TASK_STACK_SIZE=3072`、`LWIP_TCPIP_TASK_STACK_SIZE=3072`、`ESP_MAIN_TASK_STACK_SIZE=3584`、`FREERTOS_TIMER_TASK_STACK_DEPTH=2048`。

## 目标
蓝牙模式、整机（GNSS+OLED+蜂窝）、4G 开且 Ready、Nav 已连接、NTRIP 流运行 10 分钟后：**min ≥ 40,960 B、largest ≥ 32,768 B**。达不到时报告给出差额与下一步候选，并按最保守方案实现已证实安全的部分。

## 范围
1. **先测量，后裁剪**：报告给出蓝牙模式内存账（静态段按组件 top-N，`idf.py size-components`；BootArena 各块的必要性与高水位；Bluedroid/控制器各任务栈 HWM，`sys tasks`；控制器预留 DRAM）。每项裁剪附量化收益。
2. **蓝牙栈**：评估并实施安全项——关闭未用的 SCO/PCM 数据路径；按 HWM 收缩 BTU/BTC 任务栈（留 ≥ 25% 余量）；ACL=2 是否必要（Nav + 告警端是否同时连接，查 ADR/代码确认，不确定则保持）；Bluedroid 动态分配项（`BT_BLE_DYNAMIC_ENV_MEMORY` 等经典 BT 等价项）、控制器内存释放（`esp_bt_mem_release` 仅 BLE 部分已做）。
3. **BootArena**：按实际高水位缩小环形缓冲/任务栈（trace.ring、log.ring、spp.tx.*、gnss.latest、rtcm.pipe 等），任何缩小都需保证现有吞吐用例（10 Hz GNSS + RTCM 1 KB/s + Nav 流）不丢帧；DEV 专用项（trace_out/trace.ring）在 production 档不分配。
4. **静态段**：大 bss/data 对象 top-10，可移到 BootArena 按模式分配或 Flash（const）的项。
5. **IRAM→DRAM**：ESP32 经典可用 `CONFIG_*_IRAM` 放宽的选项（如 `ESP_WIFI_IRAM_OPT`、`BT_CTRL_RUN_IN_FLASH_ONLY` 等是否存在），只在不影响实时性时启用并说明。
6. **监测**：保留 `internal_budget` 判据；在 `status`/日志中给出低水位告警（min < 24 KB 记一次 WARN），便于整机长测。

## 不做
- 换蓝牙栈（NimBLE/BTstack）、开 PSRAM、功能删减；Flash 优化。

## 约束
- 运行期无堆；DRAM/IRAM 只减不增；Wi‑Fi 配网模式与开发板行为不回退。ADR-0018 单写者。

## 验收
- 门禁全绿（G1 除冻结追加）；主机测试覆盖改动的缓冲容量边界。
- 报告给出改前/改后 `sys heap`、`sys boot`、`sys mem` 的预期数值（构建期可得部分）与 HIL 步骤。
- HIL（调度方执行，整机经 Wi‑Fi OTA）：蓝牙模式开机、Nav 连接 + 4G Ready + NTRIP 10 分钟，记录 free/min/largest 与各任务 HWM。
