# BAT1 实施报告

分支：`fix/battery-usb-adc-soc`；基线：`main@68cd3b07`

## 现象与原因

数据来自测试 VPS 的遥测（2026-12-17～12-22，只有电量与充电标志，没有电压）。

| 现象 | 原因 |
| --- | --- |
| 12%、50%、48% 时插电，均约 40 min 变 100% | 固件把 USB 下的端电压 ≥4.18 V 持续 40 min 当作充满；RN9523 截止电压为 4.35 V，这个条件在远未充满时就成立 |
| 拔电后每 90 s 降 1%，随后 66%→3% | 显示从假的 100% 缓降，追不上实际电量，低电确认后一次跳到实测值 |
| 停在 3% 报警至少 4 min 37 s 仍未关机 | 报警用显示值，关机用实测值；推断实测值曾回到 10% 以上使关机计时清零，而显示值锁在低位。遥测无电压，未直接证实 |

`BoardProfile` 原注释“STAT 悬空”不成立：RN9523 `CHG#` 经 10 kΩ 接 GPIO2，但板上无上拉，固件也未开内部上拉，停充后电平不定。此结论来自 `P2手持机V2.pdf`、`P2_20231226.pdf` 与规格书；开启内部上拉后 `CHG#` 在实板上读数正确（见 HIL）。

## 改动

- `BoardProfile`、`BoardStartup`、`PowerModule`：启用 GPIO2 充电状态，配置内部上拉。
- `PowerLogic`：STAT 充电与停充去抖，先充过电才判满；删除按电压与时长判满；无状态信号的来源插电冻结；拔电 90 s 按第 60～90 s 平均电压双向对齐（首轮 HIL 发现单次读数波动 50 mV 后改为取平均），对齐前不写 RTC 记录；`LowBatteryTimer` 改为带解除条件的 `LowBatteryMonitor`。
- 放电平滑（HIL 后补充）：换算电量先做时间常数 60 s 的一阶平滑再与显示值比较。原实现在每个 90 s 节流点直接比较单次读数，4G 发射造成的瞬间压降使显示一路跟随谷值：2026-12-22 15:27～17:03 显示 63%→23%，而 17:03 起 50 s 内实测 23%～41%、平均约 36%。
- `PowerSnapshot` 增加 `batteryLow`（占用已有位域的空位）；`AlarmCoordinator` 与喇叭低电位改用它。

两种板共同的行为变化：低电报警由立即触发改为持续 30 s 触发；进入低电后电量在 10%～11% 之间仍继续计关机时长；`power simbat 5` 注入后报警同样要等 30 s。

## 测试预期变更

以下断言描述的是本次要修的错误行为，已改为新预期，没有删减场景：

- `testUsbAdcCv`（15/25/40 min 判满）→ `testUsbAdcNeverFull`。
- `testUsbAdcBootBiasDecay`（插电期间缓慢上涨）→ `testUsbAdcBootFreeze`。
- `testUsbAdcJump`、`testBatteryResumeAcrossReset` 的插电上涨 → 冻结。
- `testBatteryEstimateDischarge` 的拔电缓降 → 90 s 双向对齐。
- `powerBatteryStatPin` 的 4.12 V 判满 → 4.2 V，且改用默认板级配置。

- `testI2cBatteryEstimate`、`testBatteryColdDischargeAndRebound`：原用单个采样代表数十秒，平滑后改为按实际节奏连续采样，场景与限速、死区、回弹规则不变。

新增 `testBatteryLoadDips`（旧实现失败）、`testBatteryLowRecovery`、`testFieldReplayFalseFull`、`testLowBatteryMonitor`，以及 GPIO2 上拉检查。

## 验证

| 项 | 结果 | 证据 |
| --- | --- | --- |
| 主机门禁（G1、G2/G2b、G5、G6x） | PASS（47/48 一次通过，G2-webui 单独重跑通过） | `builds/bat-logs/host-all.txt`。G2-webui 与固件构建并行时有用例失败，以 5 s 超时为主（`G2-webui.fail1.log`、`fail2.log`），单独重跑 215/215（`G2-webui.log`）；本分支未改网页代码 |
| 固件门禁（G3x、G7x） | PASS，23/23 | `builds/bat-logs/idf-all.txt` |
| G5b clang-tidy | PASS，0 条 | `builds/bat-logs/G5b-tidy.log`（脚本按 `run_gates.sh` 相同参数单独执行） |
| CI | NOT_RUN | 未推送 |
| HIL | 部分通过 | 见下 |

## 白名单与预算变更

无。

## 文档影响

ADR-0015 §2.4/§3/§5、ADR-0020 电量格、`alarm_protocol.md` 低电位说明已更新。`phone_protocol.md`、MQTT 字段与 README 无影响（字段定义不变）。ExternalSpeak 未改。

## HIL（2026-12-22，`1825L0001`，RN9523）

用户授权 Wi-Fi OTA。DEV 档叠加本地维护公钥，经 `rtkcon` 每约 3.7 s 读一次 `power status`；4G 开启、Wi-Fi 模式。原始记录在 `builds/bat-logs/hil/`（不入库）。首轮固件 `919baef5`（elf `b2c44c0c`），第二轮 `265f368d`（elf `1ce0c689`）。

| 项 | 实测 | 结果 |
| --- | --- | --- |
| OTA 与确认 | 两次上传 41.5 s、40.5 s，重启后 `state=valid` | PASS |
| 识别 | `detect=stat`，未插 USB 时 `chg=0` | PASS |
| 插电识别与冻结 | 约 4 s 内 `chg=1`；首轮充电 6 min 40 s 显示保持 54%，第二轮 2.5 min 保持 56%，`full=0` | PASS |
| 拔电对齐（首轮，单次读数） | 约 90 s 时 54%→63%，`raw=63%` | PASS |
| 拔电对齐（第二轮，平均） | 窗口平均 3712 mV，56%→55%；同期单次 `raw` 为 51%～57% | PASS |
| 低电报警进入 | `simbat 5` 后 28～34 s 触发，60 s 内未关机 | PASS |
| 低电解除 30 s | 切换 `simbat` 会话会清零计时，无法用模拟验证 | NOT_RUN（主机测试覆盖） |
| 低电 120 s 关机（`1826M0056`，`simbat 5`） | 30～33 s 触发低电报警；118 s 仍为 `idle`，126 s 读到 `shutdown=announce (last=low_battery)`，约 132 s 起 Wi-Fi 断开，随后热点与蓝牙均消失 | PASS |
| RN9523 充电截止并显示 100%（`1825L0001`） | 电池规格未确认，未长时间充电 | NOT_RUN |
| SGM41513 板回归（`1826M0056`，固件 `265f368d`，无 SIM） | `detect=i2c`；插电后 REG08=0x54（快充），显示充电中，4 min 内保持 95%；插电后重插（断开约 7 s）无跳变；拔电 60 s 内保持，约 90 s 后 95%→94%，未整段跳变 | PASS |
| SGM41513 充满（`1826M0056`） | 开机边充边用，16:10:34 至 16:57:47 保持 96%、`chrg_stat=2`、约 4.25 V；16:57:53 `chrg_stat=3`，同一采样显示 100%、`full=1` | PASS |

电池观察（不属于固件验收）：

- 插电后端电压由约 3.70 V 升至 4.25 V 以上，约 40 s 到达 4.35 V；拔电后 4 s 内降到约 3.80 V，差约 560 mV。电池、保护板或连接电阻可能偏大，芯片会提前进入恒压、减小充电电流。未测电流，不能定位到具体部件。
- 电池供电时偶有大幅压降，最低 3555 mV（`raw=22%`），相邻读数为 3728 mV（`raw=57%`）。

- 对照：`1826M0056` 在 95% 附近拔电，端电压由 4254 mV 降到约 4080 mV，差约 170 mV。两台的充电芯片、电量不同，只能参考。

## 附带观察：`1826M0056` 的 8 MB 分区表（不处理）

该机最初误刷旧的 8 MB 分区表，配置分区 `spiffs` 为 1.5 MB。OTA 不改分区表，NVS 按页在 RAM 建管理对象（`sizeof(nvs::Page)=84`，384 页约 32 KB，128 KB 分区只需约 2.7 KB），所以 Wi-Fi 模式最低堆只有 23.9 KB，低于 40,960 B 预算；`1825L0001` 同一固件最低 57.3 KB。

用户 2026-12-22 确认客户与生产设备均使用 `P2_V3.1_IDF` 的 4 MB 分区表，与本工程 `partitions.csv` 的配置分区一致，不受影响，固件不为此修改。该机的堆数据不能代表产品，做堆相关 HIL 前应先串口整片重刷为 4 MB 分区表。

## 未完成与风险

- **电池规格未知**：RN9523 会充到 4.35 V，电池包没有标注充电限制电压。实板已测得充电端电压 4.35 V，若电芯为 4.2 V 规格则属过充，固件无法更改该芯片的截止电压。原理图上 `NTC` 接固定分压，充电芯片不监测电池温度。需向电池供应商确认，确认前不要无人看管充电。
- 停充后的端电压与 4.2 V 判满门槛未实测；开机负载下芯片能否截止未知，不截止时会一直显示充电中。
- 带 USB 开机时的初始电量是估算值，可能偏高或偏低，拔电 90 s 后才准确。
- 现场回放的电压由电量反推，只验证逻辑，不代表实测波形。
