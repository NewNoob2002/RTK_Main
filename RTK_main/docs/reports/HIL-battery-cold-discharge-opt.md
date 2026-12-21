# HIL 报告 — 电池算法优化与外置喇叭发声采样冻结

- 日期：2026-12-21；分支 `feat/battery-cold-discharge-opt`（基于 `main@d7ae4f7c`）
- 授权：用户明确授权对 `/dev/ttyUSB0` 外置喇叭进行烧录与 HIL 验证（2026-12-21）
- 设备：外置喇叭 `P2-BUZ-V1`（硬件 `V1.0`，SN `SPKHIL0001`，蓝牙 MAC `EC:C9:FF:FD:98:C6`，蓝牙名 `P2SPK-FD98C6`）
- 串口：`/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0` → `/dev/ttyUSB0`（115200 bps，CH340X）
- 烧录方式：`idf.py -B ../RTK_main/builds/review-batt-opt-external_speak-idf -p /dev/ttyUSB0 app-flash`（仅写 `ota_0`，保留 `nvs` 与 `fctry` 分区）

## 1. 首轮实测发现与参数标定（`87771495` → `cc5ef2d7`）

- 首轮烧录 `87771495`（`POWER_FILTER_COOLDOWN_MS = 2000U`）在 USB 在位（`usb=1`、`charging=1`，空闲 `4194 mV / 100%`）下实测：
  - 鸣响期间（`DBG1_CMD_TEST_TONE=3`，临时 100% 音量）：连续 10 次 `DBG1_CMD_TELEMETRY_GET` 返回的 `battery_mv` 恒定 `4194 mV (100%)`，同期 `on_mv` 实时刷新（`4213–4224 mV`），原始 `pw` 读数在 `4186–4194 mV` 间波动。
  - **硬件实测发现**：停响后 `0–3000 ms` 内，`Audio.c` 的 `IDLE_MS = 3000U` 使 `HFP6291` 升压与功放电源轨保持开启，实测原始 `pw` 在停响后 `+750 ms`～`+2903 ms` 仍偏低约 `30–50 mV`（`4148–4166 mV`），直至超过 `3000 ms` 升压关断后（`+3354 ms`）才回弹至 `4196 mV`。`2000 ms` 冷却窗在 `+2450 ms` 提前解冻，读到了升压关断前的 `4158–4170 mV` 尾巴。
  - 提示音（`prompt play unpaired`，560 ms）实测同样在 `+500 ms` 拉低 `raw_pw` 至 `4144 mV`（-52 mV），期间 `DBG1` 遥测锁定在 `4196 mV`。
- 据此将 `POWER_FILTER_COOLDOWN_MS` 调整为 `3500U`（覆盖 `IDLE_MS = 3000 ms` 升压关断 + 500 ms 电芯回弹余量），同步更新 `ExternalSpeak/main/PowerFilter.h`、`ExternalSpeak/test/host/PowerFilterTest.c` 与 `RTK_main/docs/adr/ADR-0027-external-speaker.md`，提交 `cc5ef2d7` 并重刷复测。

## 2. 复测结果（固件 `idf-v6.1-stable-204-gcc5ef2d7`）

| 编号 | 场景（`/dev/ttyUSB0`，USB 在位，`MODE_NORMAL`） | 关键实测观测 | 结果 |
| --- | --- | --- | --- |
| T1 | 身份核对与空闲基线 | `product=extspeaker`，SN `SPKHIL0001`，`fw=idf-v6.1-stable-204-gcc5ef2d7`，空闲 `dbg1=4194 mV (100%)` 与 `pw=4194–4196 mV` 一致 | **PASS** |
| T2 | 警笛试响（`test_tone=3`，vol=100%）+ 连续 10 次 `DBG1_CMD_TELEMETRY_GET` | `tone=3`，10 次遥测 `battery_mv` 恒定 `4194 mV (100%)` 不被遥测查询污染，同时 `on_mv` 实时刷新（`4215–4227 mV`），`raw_pw=4190–4196 mV` | **PASS** |
| T3 | 停响后 `3500 ms` 冷却窗与解冻 | `+350/+1100/+2200/+3050 ms` 期间 `raw_pw` 曾拉低至 `4168–4172 mV`，`dbg1` 全程锁定 `4194 mV (100%)`；`+3050 ms` 升压关断 `raw_pw` 回到 `4196 mV`；`+3900/+4352/+4804/+5256 ms` 丝滑解冻（`4194→4198 mV`），无尾巴压降 | **PASS** |
| T4 | 本地提示音（`prompt play unpaired`，560 ms）冻结与解冻 | `+150/+500/+1500/+2800/+3600 ms` 期间 `dbg1` 恒定 `4194 mV (100%)`；`+4600 ms` 解冻同步至 `4196 mV` | **PASS** |
| T5 | 配置恢复与错误监控 | 恢复 `volume=60`、`prompt_enable=1`、`prompt_volume=40`、`test_tone=0`；全过程串口日志零 `E (`、零重启/WDT/panic | **PASS** |

## 3. 未覆盖项（NOT_RUN）

| 项 | 状态 | 说明 |
| --- | --- | --- |
| 外置喇叭纯电池供电（拔 USB、非满电）鸣响 + 蓝牙 SPP 0x41 心跳联调 P2 / 手机 0x45 | **NOT_RUN** | 本次串口通过 USB 供电，电池处于 `4194 mV (100%)` 满电平台；拔 USB 电池大电流压降（百分比级跳变抑制）需经蓝牙联调复验 |
| P2 主板 4G 发射脉冲 `[10..15]` 上半稳健均值与低温放电/回温慢回弹实板验收 | **NOT_RUN** | 需在受影响 P2 实板上进行（E1 测试板不替代 P2） |
