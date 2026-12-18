# F1 + F1b + F2 + G7b 集成 HIL 测试报告

- **日期**：2026-12-02
- **分支 / 基线**：`hil/f1f2` @ `d496c35`（合入 `feat/wp-fence` `3193038` + `feat/f2-mqtt-wifi` `869c7f8` + `fix/g7b-substr` `844b0d2`）
- **固件构建**：`builds/HF-hil/rtk_main.bin`
  - 体积：**1,643,056 B**（`0x191230`，OTA 槽 `0x1e0000` 余 323,024 B / 16%）
  - 静态 DRAM：**101,761 B**（`.data` 56,601 B + `.bss` 45,160 B）；IRAM：**115,399 B**（余 15,673 B）
  - SHA-256：`657a21b90b9db2aab9101bc5c4d57ddc4ab1b74df8fd56bd40f1fe2431953f66`
- **硬件环境**：P2 v1.41 整机（SN `1826M0056`，ESP32 rev 3.1，CM680 @ 460800，EC600U 4G + NTRIP `47.103.96.216:8080/Office` + MQTT TLS 1.2 `34.150.68.236:8883`），室内无 GNSS 定位（`fix=none`），串口 `/dev/ttyACM0` @ 2 Mbaud，主机 `wlan1` 连 SoftAP `P2-1826M0056`（`192.168.10.12`）。

---

## 1. 合入后离线门禁

| 检查项 | 结果 | 备注 |
|---|---|---|
| `idf.py -B builds/HF-hil build` & `size` | **PASS** | 0 警告/错误 |
| `tools/g7b_check/g7b_check.py --build builds/HF-hil` | **PASS** | 177 个自有目标文件，0 堆符号，0 `__cxa_guard`，6/6 白名单异常/RTTI 符号 |
| `tools/main_host_check`（普通 + ASan/UBSan） | **PASS** | 普通 242/242，ASan/UBSan 242/242 |
| `sha256sum --quiet -c docs/frozen.sha256` | **PASS** | 冻结校验一致 |

---

## 2. 真机 HIL 验证结果

### 2.1 网页 Wi-Fi OTA 升级与回滚确认

| 项目 | 结果 | 实测数据 |
|---|---|---|
| Wi-Fi SoftAP 网页 OTA 上传 | **PASS** | `<ota> upload ended result=ok bytes=1643056 elapsed=48747 ms`（48.7 s）；上传期间 132 s 处出现一次 `i2c.master: I2C software timeout`，未触发看门狗，未影响升级 |
| 自动重启并切换新槽 | **PASS** | 从 `app1` 切至 `app0`，默认进入蓝牙模式（`radio=bt`），CM680/4G/NTRIP 自动恢复 |
| 30 s 自动确认有效 | **PASS** | 开机 31.7 s 日志 `<ota> confirmed running image`；`ota status` 显示 `running=app0 state=valid`，`other=app1 state=valid`，`rollback_possible=yes` |

### 2.2 蓝牙模式：F1b Nav App 围栏操作、堆低水位与栈 HWM

| 阶段 / 指标 | 结果 | 实测数据 |
|---|---|---|
| 蓝牙空载堆（4G+NTRIP 在线，未连 App） | **PASS** | `free=45,492 B`，`min=41,668 B`（≥ 40,960 B，+708 B），`largest=40,960 B` |
| **Nav App SPP 建链后堆** | **FAIL** | `free=40,552 B`（操作期最低采样 `40,092 B`），**`min=37,220 B`**（低于 40,960 B 门槛 **3,740 B**），`largest=38,912 B` |
| 堆低水位归因（`sys bufs` `heap.phases`） | 已定位 | `boot_min=37,220 B` 发生在 `ms=140910`（Nav App SPP 建链瞬间，4G+NTRIP 在线 + Bluedroid 连接瞬态分配）；之后围栏增/改/删操作（`141–196 s`）未再刷新低水位，稳态 `sampled_free` 约下降 ~744 B |
| `link` (`kLink`) 任务栈 HWM（蓝牙模式） | **PASS** | 空载 `2,352 B` → 围栏操作后 **`864 B`**（≥ 512 B，余 +352 B） |
| 其余任务栈 HWM（蓝牙模式） | **PASS（注 `oled`）** | `spp_worker=880 B`，`io=1,184 B`，`net=1,216 B`，`trace_out=992 B`，`console=920 B`；`oled=480 B`（开机空载即 480 B） |
| Nav App 围栏读写/删改（`fence log`） | **PASS** | 8 条 `src=bt`、`ts_src=gnss_s` 全部 `code=0`：`slot=0` 完成 `patch→del→put→patch→del→put→patch→del`（验证 Nav 删围栏“先码 4 停用再码 5 删除”与新建）；`fence list` 显示 `set_ver=19`、`slot=1..8`（`HIL1..HIL8`，各 10 点）；`spp.tx.reply.0 hwm=1048/1312 no_space=0` |
| 室内无定位状态（`fence status`） | **PASS** | `alarm_slot=-1 state=2 effective=2 nvs_reads=0`（正确保持 `NoFix`） |

### 2.3 Wi-Fi 模式：F2 MQTT 全模式运行、网页 `status.mqtt` 与切换

| 验收项 | 结果 | 实测数据 |
|---|---|---|
| Wi-Fi 模式三路并发（4G + NTRIP + MQTT + 网页） | **PASS** | `radio=wifi`，`ntrip: streaming`（481,265 B / 4,457 块，`age_ms=646`），`mqtt: online`（TLS 1.2，120/120 发布成功，0 失败），HTTP `GET /` `200 OK`（gzip 64,013 B，含 MQTT UI 键） |
| Wi-Fi 模式堆统计 | **PASS** | 串口 `sys heap` 与网页 `diag` 一致：`heap_8bit free=71,100~71,324 B`、`min=46,672 B`（≥ 40,960 B PASS）、`largest=69,632 B` |
| Wi-Fi 模式任务栈 HWM | **注意 `link` 栈** | `net=1,216 B`、`io=1,184 B`、`httpd=2,028 B`、`wifi=1,044 B`、`tcpip=1,896 B`；**`link=496 B`（略低于 512 B）**、`oled=480 B` |
| WS `status.mqtt` 字段与 5 s 计数节流 | **PASS** | 18 s 采集 19 帧 `status`（最大帧 955 B ≤ 1,024 B）；`config` 含 6 个 `mqtt.*` 键；仅 `pub_ok` 递增时按 **5 s** 间隔推送（`uptime_s`: 468→473→478→483，`pub_ok`: 93→96），未增加 WS 帧率 |
| WS `status.mqtt` 状态变化零延迟推送 | **PASS** | `mqtt disconnect` 后仅隔 **3 s**（`uptime_s`: 581→584）立即推 `state:"idle"`（不等 5 s 节流）；`mqtt connect` 后立即恢复 `online`（`connects=2`） |
| BT ↔ Wi-Fi 双向切换后 MQTT 自动建链 | **PASS** | `BT→Wi-Fi`（`pub_ok=120`）与 `radio bt` 切回 BT（开机 ~15 s 内恢复 `mqtt: online`，`pub_ok=7`、`pub_fail=0`）均自动建链 |
| Wi-Fi 模式服务器 `warning="1"/"2"` 报警与 WS 联动 | **PASS** | 经 VPS `34.150.68.236`（临时发布账号，测后删除）下发 `{"params":{"warning":"1","warning_precision":"4.0"}}` / `"2"`：串口即刻触发 `mqtt: warning alarm start`（375.4 s）与 `stop`（380.2 s），WS `status.mqtt.warn` 零延迟由 `0 → 1 → 2`（`rx: 2 → 3 → 4`，+4 s 绕过 5 s 计数节流） |

### 2.4 EC600U MQTT 大包下行探测（为 S0/F4 提供模组侧实测）

经 VPS 向 `p2/1826M0056/req` 依次发送 180 / 512 / 1024 / 1500 B（QoS 1）：
- **180 B**（`dev.caps` 填充）：正常接收并应答（`rx_msgs` +1，`pub_ok` 含应答 +2）。
- **512 / 1024 / 1500 B**：**EC600U 模组全部稳定接收、入槽并触发 `+QMTRECV` URC，全程零断链**（`connects=1`、`last_error=0`、`pub_fail=0`）。当前 N3a 固件因 `AtEngine::kLineBytes=512`（HEX 模式下单行超 ~230 B 截断）与 `MqttProto::kRxBytes=200` 将该 3 条精确计入 `rx_dropped`（+3）。结论：模组端可承受至 1,500 B；F4 需以流式 HEX 解析绕开 `AtEngine` 512 B 行上限后再做 512/1024/1500 B 完整字节往返验收。
- **VPS 资源核查（S1 部署基线）**：Ubuntu 24.04，可用内存 **3,351 MB / 3,908 MB**，可用磁盘 **23 GB / 29 GB**，mosquitto 正常监听 1883/8883。

---

## 3. 未运行项（`NOT_RUN`）

| 项目 | 原因 |
|---|---|
| Nav App 码 1/2/4 室外打点原始帧字节抓取 | 室外功能已通过，但未在打点时开串口抓原始帧字节 |
| 40 点 `0x61` 度分满长导入及满 10 槽下的 `kLink` 栈 HWM 与堆复测 | 本轮室外为 4 点新建 + 8 个 10 点旧围栏 |
| 蓝牙写槽后、`meta` 前断电恢复（F1 HIL 项） | 2026-12-18 DEV 注入点 + 物理断电补测 PASS，见 `docs/reports/HIL-fence-powerloss.md` |

---

## 4. 堆/栈告警修复与 Wi-Fi OTA 二轮复测（2026-12-02）

针对 §2.2 蓝牙 SPP 建链最低堆（`37,220 B < 40,960 B`）与 §2.3 Wi-Fi 模式 `kLink` 栈 HWM（`496 B < 512 B`）实施修复：
- **蓝牙模式净回收 +4,352 B**：`BaseRtcmRing::kCap` 4,096→2,048 B（静态 `.bss` −2,048 B）、`kIoStackBytes`/`kNetStackBytes` 3,584→3,072 B（各 −512 B）、`DebugModule::kTaskStackBytes` 2,560→2,304 B（−256 B）、`RTK_GNSS_APP_RING_BYTES` 默认 4,096→3,072 B（−1,024 B）。
- **Wi-Fi 模式 `kLink` 栈加固**：新增 `kWifiLinkStackBytes = 4096 B`（仅 Wi-Fi 模式，蓝牙 0 成本）并将 `WebModule::sampleStatus()` 输出迁入 `rt_->scratchStatus`（同 `teleSats` 模式，节省 ~304 B 栈帧）。
- **新版镜像**：`builds/HF-hil/rtk_main.bin` = **1,641,200 B**（`0x190af0`，OTA 槽余 17%），静态 DRAM **99,713 B**（−2,048 B），SHA-256 `a8ebb62398b16c7be0e61971b3b7c0c83b8d60a1cf425385717d2695870aad8f`；离线门禁 `main_host_check` 普通+ASan 242/242、`g7b_check`、`doc_check`、`frozen.sha256` 全通过。

经 `wlan1` `POST http://192.168.10.12/ota` 升级至 `app1`（耗时 **38.1 s**，31.7 s 自动确认 `state=valid`）实测对比：

| 指标 | 修复前（`d496c35`） | 修复后（`a8ebb623`） | 变化 / 结论 |
|---|---:|---:|---|
| 蓝牙空载堆 `free` / `min` / `largest`（4G+NTRIP+MQTT 在线） | 45,492 / 41,668 / 40,960 B | **49,664 / 45,840 / 45,056 B** | **`min` +4,172 B**（距 40,960 B 门槛余 +4,880 B，待连 Nav App 复测建链瞬态） |
| 蓝牙任务栈 HWM（`link`/`io`/`net`/`trace_out`/`oled`） | 2,352 / 1,184 / 1,216 / 992 / 480 B | **2,208 / 864 / 704 / 704 / 512 B** | 全部 ≥ 512 B **PASS** |
| **Wi-Fi `kLink` 栈 HWM（含 WS `status` + `diag`）** | **496 B（FAIL < 512 B）** | **1,312 B（stack 4,081 B）** | **+816 B PASS**（+512 B 扩容 + ~304 B 去栈快照） |
| Wi-Fi 堆 `free` / `min` / `largest`（4G+NTRIP+MQTT+WS） | 71,100 / 46,672 / 69,632 B | **70,476 / 67,648 / 65,536 B** | **PASS**（距 40,960 B 门槛余 +26.7 KB） |
| Wi-Fi 任务栈 HWM（`io`/`trace_out`/`httpd`/`wifi`/`oled`） | 1,184 / 992 / 2,028 / 1,044 / 480 B | **864 / 704 / 2,024 / 1,048 / 480 B** | 业务任务全部 ≥ 704 B；`oled` 仍为 480 B |

### 4.1 室外实测回读（2026-12-02，未重启直连 `/dev/ttyACM0`，`uptime=724 s`）

- **室外功能验证**：码 1/2/4 打点新建（`slot=0 name=outdoor1 points=4 ver=15`、`set_ver=25`）、5 次 `patch`（均 `code=0`，`ts_src=gnss_s`）及进出围栏报警均正常；`fence status` 显示 `nvs_reads=156`、`max_read_us=1062 us`（1.06 ms）。
- **室外任务栈 HWM**：`link=816 B`、`io=640 B`、`spp_worker=880 B`、`net=704 B`、`trace_out=736 B`（全部业务任务 ≥ 512 B **PASS**）；**`oled=416 B`**（触发全屏围栏告警页后较空载 512 B 下降 96 B，待关注）。
- **室外缓冲与 O3 验证**：`gnss.app_ring hwm=496/3072 B`、`uart.gnss hwm=384/1536 fifo_ovf=0`、`uart.4g hwm=348/1024 fifo_ovf=0`、`spp.tx.pull calls=17 bytes=815`（确认 O3 空拉取修复与 3,072 B 缩容在室外有星下余量充裕）。
- **室外蓝牙建链瞬态堆**：
  - 当前连着 Nav App（`68:58:A0:EC:C0:7E`）稳态 `free=43,576 B`、`largest=43,008 B`；
  - `heap.phases` 捕获到关键瞬态：`ms=299155`（SPP 刚连上）时 `boot_min=41,392 B`（≥ 40,960 B），但仅 **50 ms 后**（`ms=299205`）`boot_min` 瞬间跌至 **`36,948 B`**（−4,444 B），而 `sampled_free` 仍为 `41,380 B`（仅降 708 B），表明存在一次 `<50 ms` 的 ~4.4 KB 瞬态堆分配（疑 Bluedroid/NVS 临时块）。
- **新发现问题（待复现排查）— Nav App 反复修改围栏后约 10 s 无法交互**：
  - 现象：室外在 Nav App 中反复修改同一围栏后，出现约 10 s 无法与设备交互（点进围栏页不显示已有围栏），随后自行恢复。
  - 事后串口读回证据：`status link` 显示 `rx=521 tx=521`（无丢帧无漏回）、`crc_err=0`、`len_err=0`、`werr=0`、`drop=0`、`disc=0`、`dispatch_pauses=0`、`no_space=0`、`max_read_us=1062 us`；但 **`spp_flow cong=2`**（发生过 2 次 SPP 流控拥塞 `ESP_SPP_CONG_EVT`）。
  - 初步怀疑：① SPP 发送侧触发 `ESP_SPP_CONG_EVT` 拥塞暂停 `spp_worker` 吐应答；或 ② Nav App 侧反复修改后的请求队列/约 10 s 超时。由于事后读数不含实时时间线，已记入待复现清单（下次开 `debug trace` / 实时串口抓包对照 `0x60`/`0x62` 与 `CONG_EVT` 时间戳）。

### 剩余待测
1. 蓝牙建链后 `<50 ms` 的 ~4.4 KB 瞬态堆尖峰定位（`36,948 B`）与 `oled` 告警页栈余量（`416 B`）评估。
2. 复现并抓包排查“Nav App 反复设置围栏后约 10 s 无响应”（对照 `spp_flow cong` 与协议帧时间戳）。
3. §3 剩余项：码 1/2/4 原始帧字节抓取、40 点 `0x61` 度分满长导入、写槽后断电恢复（后两项已于 2026-12-18 补测 PASS）。
