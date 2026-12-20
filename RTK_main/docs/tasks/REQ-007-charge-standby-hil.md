# REQ-007 充电不开机 HIL（G10 剩余项）

状态：部分完成（2026-12-18 主体矩阵 C1/C3–C10 PASS，C9 启动守卫缺陷已随 PR #15 `b99c891` 修复并复测 PASS，详见 `docs/reports/HIL-req007-charge-standby.md`；剩 C2 低/满电、其他充电源、`usb_src=i2c` 路径与跨充满）。需求：客户 REQ-007“充电时不自动开机”（`docs/requirements/REQ-GAP-STATUS.md` 007 行、G10）。

## 背景

- 实现：关机状态插 USB 时 `decidePowerOn(senseHigh=false, usbPresent=true)` → `PowerOnAction::kChargeStandby`（`main/board/PowerLogic.cpp`），
  `BootMode::kChargeStandby` 只启用 `kAlways` 模块，跳过射频、GNSS 缓冲与 `stepIo`（`main/app/BootFlow.cpp`、`main/app/Executors.cpp`）；
  长按经 `StandbyWakeSm::confirmStandbyHold` 确认电源保持后软件重启进入正常档（`PowerModule::handleChargeStandbyPowerOn`）。
- 已有证据：B2 §9 第 1 项（关机插 USB → 充电待机 PASS）、B3（USB 在位关机重启到充电待机）、PW1（终帧插 USB → `RESTARTING` → 充电待机 PASS）。
- 2026-12-18 用户确认：当前固件充电时不启动外设、充电待机中按键可正常开机。本卡补齐系统化矩阵、长时与边界项，结论用于关闭 REQ-007。
- 客户报告的 `2.4.0.9` 是旧 Arduino 固件（ADR-0022），新固件上“复现”指确认同一操作序列不再自动开机。

## 授权

- 串口读取与 DEV 控制台命令（`power status`、`power charger`、`power off`、`power simbat`）、Web OTA 写入 DEV 镜像：需用户在执行前确认。
- 插拔 USB、拔电池、长按按键由人工操作；不执行 `erase-flash`、任何 `efuse` 命令。

## 环境

- 设备：P2 v1.41，固件 `main@75ee0fe` 或之后，DEV 档；记录 SN、`git=`、`elf=`。USB 检测路径以启动日志 `charger=... src=...` 为准：有 SGM41513 时 `usb_src=i2c`；无充电芯片应答（如 `1825L0001`：`charger: no ack at 0x1A`）时走 `usb_src=gpio` + ADC 估算，两条路径都要覆盖时需另备一台带 SGM41513 的板子。
- 充电源：① PC USB 口；② 5 V/2 A 适配器；③（可选）充电宝。
- 判定依据：串口启动日志 `power_on=charge … usb=1 src=…`、`radio skipped (charge standby)`；`power status` 中 `boot_mode=charge_standby`、`u3_on=0`；
  OLED 充电待机页；蓝牙不可发现、GNSS 不上电（手机扫描/接收机供电灯）。

## 测试矩阵

2026-12-18 执行结果见 `docs/reports/HIL-req007-charge-standby.md`。

| # | 场景 | 操作 | 期望 | 结果 |
| --- | --- | --- | --- | --- |
| C1 | 关机插 USB（重复） | 关机 → 插 USB，等待 60 s → 拔 USB；各充电源各 5 次 | 每次进入充电待机，不进正常档，无 BT/GNSS | PASS（PC USB 口 ×5；其他充电源 NOT_RUN） |
| C2 | 不同电量 | 低（<10%）、中（40–70%）、满电各 1 次插 USB | 同 C1；低电不触发正常开机或关机循环 | NOT_RUN |
| C3 | 短按不唤醒 | 充电待机中短按、双击各 3 次 | 保持充电待机（OLED 可亮屏，不重启） | PASS |
| C4 | 长按开机 | 充电待机中长按 ≥2.5 s，各充电源各 3 次 | `power hold ok`，重启进正常档，`power_on=key` | PASS |
| C5 | 长按中途松手 | 长按 <2.5 s 松开 | 不开机，回到充电待机 | PASS |
| C6 | 正常运行中带 USB 关机 | 正常档插 USB → 长按关机 / `power off` | 关机后重启进入充电待机，不回到正常档 | PASS |
| C7 | 充电待机中拔 USB | 待机 ≥35 s 后拔 USB | 设备断电，不自行进入正常档 | PASS |
| C8 | 快速插拔 | 1 s 内插拔 3 次、接触不良式抖动 | 不进入正常档；最终插稳后为充电待机 | PASS（修复后固件） |
| C9 | 启动守卫交互 | 30 s 内插 USB 后拔出，连续 3 次，再长按正常开机 | 记录是否进入 `safeDefaults`（`Boot failed 3 times`）；若进入，评估充电待机是否应计入启动守卫 | 修复前 FAIL（进 `safeDefaults`）→ 修复后 PASS |
| C10 | 长时充满 | 充电待机持续 ≥2 h，跨过充满（REG08 充电完成） | 全程不自动开机、无重启（串口无新启动日志） | PASS（用户决定只记录 1 h，未跨充满） |
| C11 | 旧固件升级后 | 从 `P2_V3.1_IDF`/Arduino 网页 OTA 升级到当前固件后执行 C1、C4 | 行为与 C1、C4 相同 | NOT_RUN（可选，视旧固件样机） |

## B2 遗留（同批择机）

- 固件卡死时 10 s 硬关断（需 DEV 卡死注入点，当前无，另行评估）。
- 按键毛刺、U3 30 s 未掉电回退、BT 拥塞、NVS 错误等注入类项：NOT_RUN，本卡不强制。

## 产出

- 报告 `docs/reports/HIL-req007-charge-standby.md`（逐项 PASS/FAIL/NOT_RUN，附关键日志摘录）。
- 更新 `docs/requirements/REQ-GAP-STATUS.md` 007 行与 G10、`docs/PROGRESS.md` §3。
