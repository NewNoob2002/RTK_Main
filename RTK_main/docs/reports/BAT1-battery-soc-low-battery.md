# BAT1 实施报告

分支：`fix/battery-usb-adc-soc`；基线：`main@68cd3b07`

## 现象与原因

数据来自测试 VPS 的遥测（2026-12-17～12-22，只有电量与充电标志，没有电压）。

| 现象 | 原因 |
| --- | --- |
| 12%、50%、48% 时插电，均约 40 min 变 100% | 固件把 USB 下的端电压 ≥4.18 V 持续 40 min 当作充满；RN9523 截止电压为 4.35 V，这个条件在远未充满时就成立 |
| 拔电后每 90 s 降 1%，随后 66%→3% | 显示从假的 100% 缓降，追不上实际电量，低电确认后一次跳到实测值 |
| 停在 3% 报警至少 4 min 37 s 仍未关机 | 报警用显示值，关机用实测值；推断实测值曾回到 10% 以上使关机计时清零，而显示值锁在低位。遥测无电压，未直接证实 |

`BoardProfile` 原注释“STAT 悬空”不成立：RN9523 `CHG#` 经 10 kΩ 接 GPIO2，但板上无上拉，固件也未开内部上拉，停充后电平不定。此结论来自 `P2手持机V2.pdf`、`P2_20231226.pdf` 与规格书，未经实板测量。

## 改动

- `BoardProfile`、`BoardStartup`、`PowerModule`：启用 GPIO2 充电状态，配置内部上拉。
- `PowerLogic`：STAT 充电与停充去抖，先充过电才判满；删除按电压与时长判满；无状态信号的来源插电冻结；拔电 90 s 双向对齐，对齐前不写 RTC 记录；`LowBatteryTimer` 改为带解除条件的 `LowBatteryMonitor`。
- `PowerSnapshot` 增加 `batteryLow`（占用已有位域的空位）；`AlarmCoordinator` 与喇叭低电位改用它。

两种板共同的行为变化：低电报警由立即触发改为持续 30 s 触发；进入低电后电量在 10%～11% 之间仍继续计关机时长；`power simbat 5` 注入后报警同样要等 30 s。

## 测试预期变更

以下断言描述的是本次要修的错误行为，已改为新预期，没有删减场景：

- `testUsbAdcCv`（15/25/40 min 判满）→ `testUsbAdcNeverFull`。
- `testUsbAdcBootBiasDecay`（插电期间缓慢上涨）→ `testUsbAdcBootFreeze`。
- `testUsbAdcJump`、`testBatteryResumeAcrossReset` 的插电上涨 → 冻结。
- `testBatteryEstimateDischarge` 的拔电缓降 → 90 s 双向对齐。
- `powerBatteryStatPin` 的 4.12 V 判满 → 4.2 V，且改用默认板级配置。

新增 `testBatteryLowRecovery`、`testFieldReplayFalseFull`、`testLowBatteryMonitor`，以及 GPIO2 上拉检查。

## 验证

| 项 | 结果 | 证据 |
| --- | --- | --- |
| 主机门禁（G1、G2/G2b、G5、G6x） | PASS（47/48 一次通过，G2-webui 重跑通过） | `builds/bat-logs/host-all.txt`；G2-webui 首次有 2 条用例 5 s 超时（与固件构建并行抢 CPU，`G2-webui.fail1.log`），单独重跑 `G2-webui.log` 通过，本分支未改网页代码 |
| 固件门禁（G3x、G7x） | PASS，23/23 | `builds/bat-logs/idf-all.txt` |
| G5b clang-tidy | PASS，0 条 | `builds/bat-logs/G5b-tidy.log`（脚本按 `run_gates.sh` 相同参数单独执行） |
| CI | NOT_RUN | 未推送 |
| HIL | NOT_RUN | 未授权烧录 |

## 白名单与预算变更

无。

## 文档影响

ADR-0015 §2.4/§3/§5、ADR-0020 电量格、`alarm_protocol.md` 低电位说明已更新。`phone_protocol.md`、MQTT 字段与 README 无影响（字段定义不变）。ExternalSpeak 未改。

## HIL 步骤（待授权）

设备 `1825L0001`，`power status` 应显示 `detect=stat`。

1. 插 USB：2～3 s 内 `chg=1`，电量不变；用万用表量 GPIO2（充电时应低于约 0.8 V）与电池端电压。
2. 拔 USB：约 90 s 后显示值与 `raw` 一致。
3. 充电至截止：`CHG#` 变高 10 s 后 `full=1`、显示 100%。开机状态下负载可能使芯片不截止，需记录最终端电压与状态。
4. `power simbat 5`：30 s 后报警、120 s 后关机；`power simbat 50` 后 30 s 报警解除。
5. SGM41513 板：`detect=i2c`，充电、充满、拔电行为与修复前一致。

## 未完成与风险

- **电池规格未知**：RN9523 会充到 4.35 V，电池包没有标注充电限制电压。若电芯为 4.2 V 规格则属过充，固件无法更改该芯片的截止电压。原理图上 `NTC` 接固定分压，充电芯片不监测电池温度。需向电池供应商确认，确认前不要无人看管充电。
- `CHG#` 的实板电平、停充后的端电压、4.2 V 门槛均未实测。
- 带 USB 开机时的初始电量是估算值，可能偏高或偏低，拔电 90 s 后才准确。
- 现场回放的电压由电量反推，只验证逻辑，不代表实测波形。
