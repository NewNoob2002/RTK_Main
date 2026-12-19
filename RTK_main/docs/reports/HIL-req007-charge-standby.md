# HIL：REQ-007 充电不开机（充电待机）

日期：2026-12-18。任务卡：`docs/tasks/REQ-007-charge-standby-hil.md`。

## 环境

- 设备：P2 v1.41，SN `1825L0001`，GNSS UM980。**无 SGM41513**：启动日志 `charger: no ack at 0x1A, i2c path disabled`、
  `charger=absent usb=1 src=gpio`，`power status` 为 `usb_src=gpio`、`reg08=n/a`，`power charger` 返回 `invalid-state`。
  本报告覆盖的是 GPIO + ADC 估算路径；`usb_src=i2c`（带 SGM41513）路径 NOT_RUN，需另一台带充电芯片的板子。
- 充电源：PC USB 口（仅此一种）。串口 `/dev/ttyACM0`（CH340，独立供电，不影响充电检测）。
- 固件：
  - 第 1 轮（C1、C3–C7、C9 首测、C10）：`V3.1.4 git=75ee0fe-dirty elf=a6600746`，ESP-IDF v6.1，DEV 档，经 SoftAP Web OTA 写入。
  - 第 2 轮（C9 复测、C8）：分支 `fix/charge-standby-boot-guard`，`elf=99293f3e`，ESP-IDF v6.1.1，含启动守卫修复与 main 栈 4096 B。

## 结果

| # | 场景 | 结果 | 证据 |
| --- | --- | --- | --- |
| C1 | 关机插 USB ×5 | PASS（PC USB 口；适配器/充电宝 NOT_RUN） | 每次 `reset reason power-on`、`power_on=charge sense=128 mV usb=1 src=gpio`、`radio skipped (charge standby)`、`charge standby online` |
| C2 | 低/中/满电 | NOT_RUN | 仅在约 28–71% 区间测过 |
| C3 | 短按/双击 ×3 | PASS | 无重启，`key_count short=9 long=0` |
| C4 | 长按开机 | PASS | `power hold ok (digital), restarting from charge standby` → `power_on=key`、`radio=bt`、正常档设置加载 |
| C5 | 长按 <2.5 s 松手 | PASS | 1 s 松手无重启，按键计数不变 |
| C6 | 正常档带 USB 关机 | PASS | `power off reason=key usb=1` → `power off u3 down with usb, restarting` → `power_on=charge` |
| C7 | 待机中拔 USB ×5 | PASS | `<power> usb=0` 后 `E BOD` 断电，5 轮均未进正常档 |
| C8 | 1 s 内快速插拔 + 抖动 | PASS（修复后固件） | 5 次插入均进充电待机或在启动前断电，无 `Previous boot did not complete`；最终插稳停在充电待机，长按开机后 31 s `boot stable` |
| C9 | 30 s 内插拔 ×3 后开机 | 修复前 FAIL → 修复后 PASS | 见下 |
| C10 | 长时充电 | PASS（按用户决定只记录 1 h） | 17:27–18:28 全程 `boot_mode charge_standby`，无复位；未跨过充满（`charge_full=0`），跨充满段 NOT_RUN |
| C11 | 旧固件升级后 | NOT_RUN（可选） | — |

### C9 启动守卫缺陷

- 修复前（`a6600746`）：10 s 短插拔 3 次后，第 4 次启动 `Previous boot did not complete (3)`、
  `W: Boot failed 3 times, using default settings`，进入 `safeDefaults`（设置全部按默认、围栏不加载）。
  且 `safeDefaults` 下 `pollBootStable` 不清计数，设备会一直停在默认设置档。原因：充电待机启动被计入启动守卫，
  而用户在 30 s（`CONFIG_RTK_BOOT_STABLE_S`）内拔 USB 很常见。
- 修复（`main/app/BootGuard.cpp` `attemptState`/`standbyWakeState`，`main/app/BootConfig.cpp`）：充电待机启动对计数中立
  （不递增、不标记稳定、不清除此前正常档的失败记录、不保留恢复档标志）；长按唤醒前写入 `nextCount`，抵消软件复位的减 1，
  使后续正常档仍看到待机前的失败次数。主机测试 `tools/main_host_check/BootGuardCheck.cpp` `checkChargeStandby()`。
- 修复后（`99293f3e`）：18:49–18:50 插拔 5 次（前 4 次每次 7–10 s 拔），5 次启动均无 `Previous boot`/`Boot failed`；
  第 5 次长按开机，`gnss.config: 1 saved`、NTRIP `streaming`，31 s `boot stable, failure count cleared`。

## 附带发现

1. **IDF v6.1.1 构建 main 任务栈溢出**：首次 OTA v6.1.1 固件（`7628fa0b`，main 栈 IDF 默认 3,584 B）每次启动在读完
   `gnss.cache` 后 `***ERROR*** A stack overflow in task main`，回滚到 v6.1 固件后该固件在 panic 后的启动路径同样溢出 2 次，
   第 3 次进 `safeDefaults` 才起来。经用户授权在冻结文件 `sdkconfig.defaults` 设 `CONFIG_ESP_MAIN_TASK_STACK_SIZE=4096`
   并更新 `docs/frozen.sha256`，复刷后正常。具体最深调用帧未定位（回溯只有栈检查钩子）；G7d 栈预算门禁未覆盖 main 任务。
2. **充电待机下 `radio wifi` 会软件重启并回到充电待机**，故 OTA 需先长按进正常档（符合设计，记录备查）。
3. **电量显示**：C10 中 `bat_pct` 18:11 后停在 69%（电压仍升），插 USB 冷启动进待机报 24–28%、软件重启报约 51%。2026-12-18 用户确认停在 69% 为 PC USB 口供电/限流问题，切换至正常充电器后充电正常。
4. 旧固件启动时 `W: Core dump found, 22912 bytes`（flash 内旧崩溃转储）与 `cfg: layout 2 is newer than supported 1`。

## 未覆盖

C2、C11、C10 跨充满段、其他充电源（适配器/充电宝）、`usb_src=i2c` 路径，以及 B2 遗留注入类项：NOT_RUN。
