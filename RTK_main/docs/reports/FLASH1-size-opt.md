# FLASH1 固件体积优化报告（2026-12-02）

分支 `feat/flash-opt`。用户 2026-12-01 批准：全局 `-Os`、实时数据路径保留 `-O2`、IDF 库日志降为 WARN、关闭未用 IDF 功能。取代 2026-11-12 的全局 `-O2` 决策。

## 变更

| 项 | 内容 |
|---|---|
| 全局优化 | `CONFIG_COMPILER_OPTIMIZATION_SIZE=y`（`sdkconfig.defaults`） |
| 保留 `-O2`（组件级） | `components/gnss`、`components/stream_demux`（仅 ESP-IDF 构建；主机测试不变） |
| 保留 `-O2`（文件级，`main/CMakeLists.txt`） | `GnssModule.cpp` `GnssModuleFrames.cpp` `RtcmForwarder.cpp` `RtcmModule.cpp` `BtLinkGnss.cpp` `BtLinkSessions.cpp` `BtLinkModule.cpp` `WebModule.cpp` `WebServer.cpp` `OledModule.cpp` `OledRender.cpp` |
| IDF 日志 | `CONFIG_LOG_DEFAULT_LEVEL_WARN`（上限随之为 WARN）；应用 `[SYS]`/`[GNSS]` 日志环不受影响 |
| 关闭功能 | WiFi 企业认证；mbedTLS 证书包、自检、错误串、PEM 写、CSR、CRL；`esp_err_to_name` 名表 |
| 移除 | IND1 为保 10% 余量加的逐文件 `-Os`（已被全局覆盖） |

OLED 两个文件是 HIL 中追加的：全 `-Os` 时 `renderPageInto` 等内联减少，调用链加深约 200 B，`task.oled`（3072 B）栈 HWM 由 480 B 降到 272 B；恢复 `-O2` 后回到 480 B，代价约 2 KB。

## 体积

| 镜像 | 大小 | OTA 槽（0x1e0000）余量 |
|---|---|---|
| IND1（全局 -O2 + 局部 -Os） | 1,769,856 B | 10.0% |
| FLASH1 | 1,623,536 B | 17.4%（0x53a10 = 342,544 B） |

`-Os` 主要节省：main 40 KB、bt 22 KB、esp_rom 链接项 13 KB、lwip 10 KB、gnss 9 KB（已恢复 O2）、stream_demux 7 KB（已恢复）、cellular 7 KB、link_core 4 KB、wpa_supplicant 4 KB、console 4 KB。IRAM 降约 4.3 KB。

## HIL 对比（整机 /dev/ttyUSB0，经 SoftAP OTA；同一台设备、同一位置、室内天线无定位）

基线为 IND1 HIL 镜像（`-O2`），候选为 `builds/FLASH1-hil`（同 VPS CA）。

| 指标 | 基线 -O2 | FLASH1 | 说明 |
|---|---|---|---|
| WS 命令 ACK 往返 p50 / p95（每轮 59 次） | 24～41 / 82～110 ms（5 轮） | 25～47 / 82～196 ms（多轮） | 差异在 WiFi 抖动范围内 |
| ACK 丢失 | 0 | 0 | |
| status 1 Hz 帧间隔 p50 | 1003～1022 ms | 1015～1024 ms | |
| sats/pos 每分钟帧数（仅订阅、无命令） | — | 58～59 / 60 | 正常页面用法无丢帧 |
| sats/pos 每分钟帧数（同时每秒发一条命令的压力用例） | 57～58 | 53～58（多数 54） | 见下 |
| GNSS NMEA bad / pipe drop | 0 / 0 | 0 / 0 | 460800 baud，蓝牙与 WiFi 模式均测 |
| RTCM 转发（BT 模式 90 s，NTRIP 4G） | pipe_uart write_err=0 discarded=0 | 同 | `source drop` 为启动去抖期非活动来源计数，非丢失 |
| heap free / min（BT 模式） | 47,584 / 43,720 B | 47,500 / 43,636 B | internal_budget PASS |
| heap free / min（WiFi 模式） | 78,092 / 63,888 B | 77,676～78,020 / 58,588～62,380 B | |
| 栈 HWM：link（WiFi）/ oled / ipc0（BT） | 688 / 480 / 308（M1d 历史）B | 592 / 480 / 292 B | |
| 启动总耗时 | 1421 ms | 1417～1428 ms | |
| oled_cpu_pct | 2.1 | 2.1～2.3 | |

压力用例的 sats/pos 丢帧：遥测在 status 后 500 ms 发送，发送邮箱剩余槽 ≤ 2（控制预留）时整轮跳过且不补发。每秒一条命令时 ACK 占槽，FLASH1 每分钟比基线多丢约 4 帧。曾尝试把 lwIP、`esp_http_server`、`WebLogic.cpp` 改回 `-O2`（+15 KB），丢帧没有改善（5 轮均 53～55），已撤回，原因未定位；正常页面不会每秒发命令，实际影响为卫星页偶尔晚一次刷新。

## 未验证

- CPU 占用：固件只有 OLED 任务的 CPU 统计，没有全局空闲率。
- 有 RTK 固定解与高速率 RTCM（基站模式 RTCM 输出）时的对比：本次室内无定位。
- 蓝牙 SPP 吞吐：本次无手机连接。
- 压力用例下 sats/pos 多丢帧的根因。

## 追加：WS 发送邮箱 4→8 槽（TXQ，2026-12-02，用户选方案 A）

`kTxMailboxCap` 4→8（邮箱下标掩码要求 2 的幂；+4,144 B，仅 Wi-Fi 配置模式 BootArena）。HIL（`builds/TXQ-hil`，SoftAP OTA，app1 valid）：

| 用例 | 4 槽 FLASH1 | 8 槽 |
|---|---|---|
| 每秒一条命令压力，sats/pos 每分钟帧数（5 轮） | 53～55 | 57～58（与 -O2 基线相同） |
| ACK p50 / p95，丢失 | 28～47 / 96～196 ms，0 | 36～66 / 80～198 ms，0 |
| 仅订阅（2 轮） | 58～59 | 59 |
| heap free / min（Wi-Fi） | 77,676 / 58,588 B | 74,096 / 54,840 B，internal_budget PASS |
| 栈 HWM link / oled | 448～592 / 480 B | 592 / 480 B |

结论：压力用例丢帧回到基线水平，原“未验证”中的根因问题不再影响使用。
