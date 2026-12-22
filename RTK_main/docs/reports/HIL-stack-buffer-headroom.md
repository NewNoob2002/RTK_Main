# HIL 报告 — 任务栈与数据缓冲区余量加固

- 日期：2026-12-22；分支 `fix/stack-buffer-headroom`（基于 `main@e94b3664`）
- 设备：`P2-1825L0001`（P2 v1.41，SN `1825L0001`，BT MAC `C4:D8:D5:AB:62:86`，GNSS `UM981 R4.10Build12860`，EC600U 4G `460800 bps`）
- 实测镜像：`PRODUCTION` 档（`CONFIG_RTK_CONSOLE_UART_REPL=n` + 本地临时 `rtkcon` 维护公钥叠加，`1,746,704 B`，余量 `11%`，`elf=75f0e715`）

## 1. 调整项与静态门禁（G3d / G7d）

| 项 | 调整前 | 调整后 | 增量 |
| --- | ---: | ---: | ---: |
| `AppContext::kNetStackBytes` | 4,096 B | 4,608 B | +512 B |
| `AppContext::kIoStackBytes` | 3,072 B | 3,584 B | +512 B |
| `WebConsoleRuntime::kTaskStackBytes`（仅 Wi-Fi） | 4,096 B | 5,120 B | +1,024 B |
| `SPP_SERVER_BOOT_REPLY_CAPACITY`（仅 BT，×2） | 1,312 B | 1,536 B | +448 B |
| `GnssModule::kUartRxBufBytes` | 1,536 B | 2,048 B | +512 B |
| `CONFIG_RTK_GNSS_APP_RING_BYTES` | 3,072 B | 4,096 B | +1,024 B |
| `NetModule::kUartRxBufBytes` | 1,024 B | 1,536 B | +512 B |

- 本地全量门禁 `tools/ci/run_gates.sh --prefix hr --base origin/main`：**72 passed, 0 failed**。
- `G3d` 体积预算：
  - `DEV`：Flash `1,779,776 B`（余 `186,304 B`）、IRAM `112,723 B`（余 `18,349 B`）、DRAM `107,028 B`（余 `17,552 B`）— PASS。
  - `PRODUCTION`：Flash `1,746,576 B`（余 `219,504 B`）、IRAM `112,723 B`（余 `18,349 B`）、DRAM `106,596 B`（余 `17,984 B`）— PASS。

## 2. 真机 HIL 验证结果

| # | 场景 | 关键实测证据 | 结果 |
| :-: | --- | --- | :---: |
| 1 | 蓝牙 `0x28` 切 Wi-Fi + Web OTA 刷入 `app1` + 30 s 自动确认 | `POST /ota` 耗时 `38.08 s`（`HTTP 200`）；静置 >35 s 后 `/ota/info` 与 `ota status` 均确认 `running=app1 state=valid elf=75f0e715` | **PASS** |
| 2 | 蓝牙 6 路突发查询（验证 `spp.tx.reply` 1,536 B） | 连续无间隔发送 `0x01`(136 B) + `0x12 v1`(124 B) + `0x32 v1`(52 B) + `0x33 v3`(94 B) + `0x45`(97 B) + `0x60`(17 B)，6/6 全帧回齐且 CRC32 全对 | **PASS** |
| 3 | Wi-Fi 全阶段并发压测（`web_load.py --stage all --duration 20` + `rtkcon` `sys coredump dump` 65 行） | `web_load` verdict **PASS**：`home` 20 次中位 `204.9 ms`、`status` 20/20 `missing=0` `uptime_jumps=0`、`ack` 20 次中位 `90.8 ms`；并发 `sys coredump dump` 65 行完整零截断 | **PASS** |
| 4 | 4G（`460800 bps`）+ MQTT TLS 1.2 + NTRIP + UM981 数据通路 | `gnss.app_ring cap=4096B drop=0 gga_drop=0`、`gnss.pipe pushed=959/101,664B drop=0/0B`、`nmea bad=0`、`mqtt pub_ok=35 pub_fail=0 drop=0`、`ntrip 112,013 B / 1,056 blocks` | **PASS** |
| 5 | 切回蓝牙恢复 | `radio bt` 重启后蓝牙 `0x01`（160 B）与 `0x45`（97 B）恢复正常应答 | **PASS** |

## 3. 负载前后堆与任务栈 HWM（PRODUCTION Wi-Fi 全载）

| 指标 / 任务 | 栈配置 | 负载前 HWM | 满载后 HWM（含 `web_load` + `coredump dump`） | 结论 |
| --- | ---: | ---: | ---: | :---: |
| `heap.free` | — | 72,860 B (71.1 KB) | 70,948 B (69.2 KB) | PASS |
| `heap.min` | — | 64,784 B (63.2 KB) | **50,872 B (49.6 KB)** | PASS（≥40,960 B） |
| `heap.largest` | — | 65,536 B (64.0 KB) | **65,536 B (64.0 KB)** | PASS（≥32,768 B） |
| `link` | 5,120 B | 3,936 B | **2,112 B** | PASS |
| `io` | 3,584 B | 1,312 B | **1,120 B** | PASS（原最低 592 B） |
| `net` | 4,608 B | 1,936 B | **1,936 B** | PASS（原最低 608 B） |
| `oled` | 3,072 B | 1,424 B | **1,408 B**（CPU 4.2%） | PASS |
| `ws_cli` | 5,120 B | 2,384 B | **2,144 B** | PASS（原最低 688 B） |
| `httpd` | 5,120 B | 2,308 B | **2,292 B** | PASS |
