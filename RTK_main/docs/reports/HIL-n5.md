# N5 GNSS 卫星及基站信息 P2 HIL

- 日期 2026-12-04（UTC+09:00），分支 `hil/n5`，构建提交 `c19e9d77f066d837b74f3fe03acb53dadedda3fe`，含 N3d。
- 主台架 P2 v1.41，`sys info` 核对 SN `1826M0056`。接收机 `CM680`，GNSS 固件 `CM680_SDK.1.2.5a_GNSS.1.1.9`，GNSS UART 460800 baud。控制台为 `/dev/ttyACM0`、2 Mbaud。OTA 用 `wlan1` 经设备 SoftAP，Nav 用 Bluetooth Classic SPP 通道 1 的原始 PHONE 帧。
- 第二台 P2 `1825L0001` 通过 `wlan1` 读取设备网页，无串口。台架标注与固件报型的差异见下表。
- 证据位于 `/tmp/opencode/hil-n5/`，下文文件名相对此目录。基线：`baseline-identity.log`、`baseline-console.log`、`baseline-phone.jsonl`、`baseline-fence.jsonl`、`baseline-network.log`。

## 镜像

PASS。ESP-IDF v6.1 构建未插桩镜像 `RTK_main/builds/hil-n5/rtk_main.bin`，1,678,928 B，SHA-256 `ee48e8f3400da397ff6de29d634466b3b94f3c201276b6595c285ba5596c631d`。继承 N3d 台架配置和内置 VPS CA，并采用 N5 默认的 4096 B GNSS App 环。使用 `IDF_COMPONENT_MANAGER=0 idf.py -B builds/hil-n5 -DSDKCONFIG=<构建目录>/sdkconfig build`。编译与链接 0 条 `warning:`，配置阶段 10 条 CMake 告警。镜像校验有效，冻结文件 168/168 通过。证据 `build-config.log`、`build.log`、`image-info.log`、`firmware-sha256.txt`、`ca-fingerprint.log`、`frozen.log`。

## 实测

| 验收项 | 结果 | 实测与证据 |
| --- | --- | --- |
| ① 型号与升级前后 GNSS 配置 | PASS | 主台架为 CM680。升级前 20 条目录均无显式覆盖，`ignored_ids=0`。首槽 OTA 后配置、默认及实际应用周期逐项一致。GGA/GST/RMC 为 0.5 s，GSA/GSV 为 1 s，BESTPOSB 为 0.5 s。CM680 控制台和 Web 目录均无 SATSINFOA、BASEINFOA、NAV-SAT。证据 `baseline-console.log`、`first-n5-console.log`、`web-cm680-initial.jsonl`、`metrics.json`。 |
| ② `gnss/out` 旧覆盖记录升级 | NOT_RUN | 实现报告和记录解码表明 `gnss/out` v2 记录格式沿用，任务中的布局变化回默认条件未触发。台架升级前全为默认，本轮无旧版非默认覆盖可实测迁移。升级保留 NVS。证据 `baseline-console.log`、`first-n5-console.log`。 |
| ③ UM980/UM982 的 SATSINFOA 3 s、BASEINFOA 5 s，ZED-F9P 的 NAV-SAT 1 s | NOT_RUN | 主台架 CM680 无这些条目，未取得运行本次镜像且型号确认的其他接收机。新报文的周期实测、Web/控制台改设与关闭、重启持久化、非零 latest 统计一并标为 NOT_RUN。 |
| ④ 第二台 P2 型号核验及 UM981 回归 | FAIL（型号核验），NOT_RUN（N5 回归） | SN `1825L0001`，网页固件 V3.1.1，状态和目录都报告 UM980，GNSS 固件 `R4.10Build12860`。SATSINFOA 配置为默认，默认及应用周期均为 0，目录无 BASEINFOA 或 NAV-SAT，室内无定位，卫星数为 0。型号与 UM981 台架标注不一致。该机仅执行 Wi-Fi 只读检查，运行槽和备用镜像见 `um981-network.log`、`um981-web-error.log`、`um981-web-observed.jsonl`、`um981-final-ota-info.json`。 |
| ⑤ CM680 BESTPOSB 输出和持久性 | PASS，NOT_RUN（有效定位精度、原始帧时间间隔） | 默认配置和应用值均为 0.5 s，解复用收到 104 B BESTPOSB 帧。控制台设为 1 s，真实 Web 页读回 1 s，改为 2 s 再关闭，两笔 Web 请求获 ACK，网页刷新仍为关闭。软件重启后控制台和 Web 都读回配置及应用 0，BESTPOSB 解复用峰值为 0 B。控制台恢复默认，Web 回读 `[-1,500,500]`。室内无定位。证据 `first-n5-console.log`、`bestpos-cli-set.log`、`web-cm680-changes.jsonl`、`bestpos-after-reboot.log`、`web-cm680-after-reboot.jsonl`、`bestpos-restored-console.log`、`web-cm680-restored.jsonl`。 |
| ⑥ CM680 latest 统计和新报文缺席 | PASS | `sys bufs` 显示 SATSINFOA、BASEINFOA、NAV-SAT 的 `latest_max`、`latest_oversize`、`query_oversize` 均为 0，App 超限均为 0。latest 缓存由 1536 B 增至 4868 B，App 环由 3072 B 增至 4096 B。证据 `baseline-console.log`、`after-phone-start.log`、`after-phone-end.log`、`final-console.log`。 |
| ⑦ 蓝牙 PHONE 六类命令与 `0x05` | PASS（CM680 兼容回归），NOT_RUN（SATSINFOA 正向订阅） | 升级前后应答类型、长度和结果码一致。Nav `0x05` 查询和 1 Hz 订阅都回 `02 02`，`0x1F` 同样回 `02 02`。GGA/GST/RMC 回有效 NMEA，GSA 回类型 3、`01 01`。四类订阅均返回 `01 01`。65.024 s 和 65.029 s 的同配置采样各收到 585 行，GGA/GST/RMC 各 65 行，GSA 65 簇、390 行。四类接收间隔中位数为 GGA 1001→1000 ms、GST 980→982 ms、RMC 986→994 ms、GSA 1000→981 ms，GSA 按簇首行计时。协议 CRC 错误、NMEA 校验错误、杂字节均为 0。证据 `baseline-phone.jsonl`、`after-phone.jsonl`、`metrics.json`。 |
| ⑧ GNSS UART、丢帧与栈 | PASS | CM680 同开 NTRIP 和 PHONE 的 71.590 s 计数窗口，RX 79,488 B、TX 69,199 B，8N1 平均速率分别为 1,110.33 和 966.60 B/s，方向占用率分别为 2.410% 和 2.098%。GGA/RMC/GST 各增加 144 句，GSA 增加 432 句，GSV 增加 1368 句。FIFO 溢出、缓冲满、分流超限、重同步、坏 NMEA 与 RTCM 管道丢弃增量均为 0。UART 缓冲峰值 371/1536 B，App 环峰值 426/4096 B、全满与覆盖计数 0。GNSS 执行器 `io`（kIo）和 kLink 栈低水位余量为 672 和 1,664 B。证据 `after-phone-start.log`、`after-phone-end.log`、`metrics.json`。 |
| ⑨ 内部堆预算 | PASS（附记录） | 以修复版 `b0337cf` 的 BT 空闲低水位 41,344 B 通过 40,960 B 门槛。PHONE 建连后的 32,992 B 瞬时低点另列待排查。首次 HIL 的历史数据保留用于对照，升级前 BT 空闲为 45,280/41,940/40,960 B，首次 N5 为 40,484/37,148/36,864 B，PHONE 后为 39,308/29,224/34,816 B，均按 free/min/largest 记录。修复版证据见下文堆预算复测。 |
| ⑩ N3d MQTT 以 SN 在线 | PASS | 保留原 MQTT 设置。最终控制台 `state=online`，Client ID 和 Username 都为 `1826M0056 (sn)`，TLS 1.2、发布间隔 5 s，`pub_ok=18`、`rx_dropped=0`。Broker 在 17:09:32（UTC+09:00）确认两个身份字段均为 SN。证据 `final-console.log`、`final-broker-sn.log`。 |

## 台架恢复

PASS。两次 Wi-Fi OTA 使用上述同一 SHA-256 的镜像，分别写入 `app0` 和 `app1`，均返回 HTTP 200，耗时 28.43 s 和 29.81 s。最终运行和启动槽均为 `app1`，两槽均为 `valid`。首轮 OTA 的前置检查曾在 `wlan1` 仍连接另一台 P2 时停止。该次尚未上传，按目标 SSID 重新连线后完成首槽写入。证据 `slot1-preupload-network-check.log`、`slot1-connect.log`、`slot1-image.log`、`slot2-image.log`、`slot1-ota.log`、`slot2-ota.log`、`slot1-current-console.log`、`slot2-current-console.log`。

P2 `1826M0056` 回到 `bt`，配对窗口关闭，20 条 GNSS 输出配置与测试前逐项一致。原为默认，最终使用 N5 在 CM680 上的默认值。MQTT 已按 SN 在线。8 条围栏的槽位、版本、CRC 和 SHA-256 与升级前一致，`set_ver=129`。本轮未执行恢复出厂或清除配对。最终 BT 空闲时内部堆 free/min/largest 为 40,628/37,296/36,864 B，最低值仍低于预算。证据 `final-console.log`、`baseline-fence.jsonl`、`final-fence.jsonl`、`metrics.json`。

主机 `wlan0` 保持原连接，`wlan1` 恢复至本轮记录的 `P2-1825L0001`。证据 `baseline-network.log`、`final-network.log`、`final-network-compare.log`。

## 堆预算复测

2026-12-04 UTC+09:00，在同一台 P2 v1.41（SN `1826M0056`、CM680、GNSS UART 460800 baud）复测。证据位于 `/tmp/opencode/hil-n5-budget/`。最终未插桩镜像为 `RTK_main/builds/n5-budget-hil/rtk_main.bin`（1679072 B，SHA-256 `3131eb57c46805d8d8d53c4f9686eb12f6cbbbcd7bbbdd21c3945f3e015b28ba`）。

| 阶段 | 内部 8 位堆 free / min / largest（B） | 低水位预算 |
| --- | --- | --- |
| 首槽 OTA 后，BT 空闲 | 45148 / 41652 / 40960 | PASS |
| 双槽 OTA 后，PHONE 连接前的 BT 空闲 | 44680 / 41344 / 40960 | PASS，余 384 B |
| 65.007 s PHONE 采样后 | 43228 / 32992 / 38912 | 附记录，低于门槛 7968 B |
| 恢复后 BT 空闲 | 43232 / 32992 / 38912 | 附记录，保留同次启动的历史低水位 |

- **PASS（附记录）堆预算**。按本次验收决定，采用 PHONE 接入前的 BT 空闲低水位 41,344 B。50 ms 相位记录显示 `spp=0` 时 `boot_min=41344`，建立 PHONE 会话后约 50.3–51.7 s 下降至 32,992 B，首次采到该值为启动后 51,749 ms。当时 `spp=1 roles=PHONE,- inflight=0 4g=7 ntrip=3`，4G 与 NTRIP 已连接。相位说明下降发生在 PHONE 建连后，具体分配调用与归因待单独排查。运行期实测 `gnss.app_ring` 3072 B、`gnss.latest` 1792 B。N5 常驻 RAM 增量 416 B，含静态 160 B 与启动缓冲 256 B。证据 `after-phone-start.log`、`after-phone-end.log`、`metrics.json`。
- **PASS 双槽 OTA**。同一镜像经 `wlan1` 写入 `app0` 和 `app1`，HTTP 200，分别耗时 27.11 s 和 30.64 s。最终运行和启动槽为 `app1`，两槽均为 `valid`。证据 `slot1-image.log`、`slot2-image.log`、`slot1-run.log`、`slot2-run.log`、`final-identity.log`。
- **PASS CM680 BESTPOSB**。默认周期 0.5 s，收到 104 B 帧。控制台改为 1 s，真实 Web 改为 2 s 再关闭，控制台与网页在软件重启后读回关闭，随后恢复默认 `[-1,500,500]`。最终 20 条 GNSS 输出周期与台架原配置一致。第一次控制台抓取丢了 `software` 的末字符，复验以重启后的启动时间、配置和网页读回确认。证据 `bestpos-cli-set.log`、`bestpos-after-reboot.log`、`web-cm680-changes.jsonl`、`web-cm680-after-reboot.jsonl`、`web-cm680-restored.jsonl`。
- **PASS PHONE 与 GNSS UART**。六类查询和订阅回执与原 HIL 基线一致。65.007 s 收到 585 行，协议 CRC、NMEA 校验错误与杂字节均为 0。76.429 s UART 窗口收到 83904 B、发送 76822 B，8N1 占用约为 RX 2.382%、TX 2.181%。FIFO 溢出、RX 缓冲满、分流超限、重同步、坏 NMEA 与 RTCM 管道丢弃的增量均为 0。UART 峰值 371/1536 B，App 环峰值 426/3072 B，无满环或覆盖。证据 `after-phone.jsonl`、`after-phone-start.log`、`after-phone-end.log`、`metrics.json`。
- **PASS 恢复**。设备回到 `bt`，配对窗口关闭，MQTT 以 SN 作为 Client ID 和 Username 在线，控制台独立读回与 Broker 连接日志一致。8 条围栏的槽位、版本、CRC 与 SHA-256 全部一致，`set_ver=129`。`wlan0` 原连接保留，`wlan1` 恢复至 `P2-1825L0001`。证据 `final-identity.log`、`final-broker-sn.log`、`baseline-fence.jsonl`、`final-fence.jsonl`、`final-network-compare.log`。

## PHONE 负载对照

按更新后的要求，在同一台架完成一对样本后结束对照。两份未插桩镜像均在 OTA 重启后开始，4G、NTRIP 与 MQTT 均连接。两轮复用同一 65 s PHONE 六类查询和订阅脚本，堆相位采样间隔均为 50 ms。证据位于 `/tmp/opencode/hil-n5-phone-ab/`。

| 镜像与运行槽 | PHONE 前 free/min/largest（B） | PHONE 后 free/min/largest（B） | 首次采到最终低水位的相位 |
| --- | --- | --- | --- |
| main `ee6c65b`，`app0` | 45112 / 41804 / 40960 | 43120 / 33452 / 38912 | 启动后 56903 ms，采样 free 33472 B |
| N5 `b0337cf`，`app1` | 44652 / 41344 / 40960 | 42636 / 33016 / 38912 | 启动后 57186 ms，采样 free 37436 B |

- 两个低点相位均为 `spp=1 roles=PHONE,- inflight=0 4g=7 ntrip=3`，接收各 585 行和 588 行，协议 CRC 错误和 NMEA 校验错误均为 0。N5 的 PHONE 后 `min` 比 main 低 436 B，比 416 B 常驻增量多 20 B；PHONE 前 `min` 已比 main 低 460 B。main 已出现同量级低点。一对样本来自不同 OTA 槽，无法判断这 20 B 差异是否稳定或由 N5 引起。两轮证据见 `main-1/` 和 `n5-1/` 下的 `heap-before.log`、`heap-after.log`、`bufs-after-repeat.log`、`phone.jsonl`。
- `boot_min` 汇总各堆区域的历史最低空闲量。原复测的 51,749 ms 相位记录同时给出 `boot_min=32992` 与当次 `sampled_free=37412`。各区域的最低值可能在不同时间出现。 [ESP-IDF 堆内存分配文档](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/system/mem_alloc.html)
- 收到停止指令后，确认已启动的第二次 main OTA 完成写入并在 `app1` 启动，随后取消该轮 PHONE 采样。后续对照及分配钩子台架试验未运行。瞬时低点的实际分配任务、调用方与可复现差值列为待排查。
- **PASS 台架恢复**。从已确认的 N5 `app0` 启动，再将 `app1` 写回同一未插桩 `b0337cf` 镜像，HTTP 200。两次上传记录的 SHA-256 一致，最终运行与启动槽均为 `app1`，两槽均为 `valid`。恢复 BT、关闭配对窗口，控制台与 Broker 均确认 MQTT 以 SN 作为 Client ID 和 Username 在线。8 条围栏的槽位、版本、CRC 与 SHA-256 一致，`set_ver=129`。主机 Wi-Fi 连接与试验前一致。证据 `swap-n5/`、`restore-n5/`、`final-identity.log`、`final-config.log`、`final-mqtt.log`、`final-broker-sn.log`、两份 `*-fence-snapshot.json` 和 `network-compare.log`。

FINISHED
