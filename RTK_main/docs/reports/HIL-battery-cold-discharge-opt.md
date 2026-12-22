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

## 3. P2 主板 Wi-Fi Web OTA 与电池/4G 实板 HIL（2026-12-22）

- 授权：用户明确授权使用 Wi-Fi Web OTA 对 P2 主板进行 HIL 验收（2026-12-22）。
- 设备：`P2-1825L0001`（P2 v1.41，SN `1825L0001`，蓝牙 MAC `C4:D8:D5:AB:62:86`，GNSS `UM981`，I2C0 仅 `0x3C` OLED、无充电芯片走 `detect=usb_adc` 档，纯电池供电 `usb=0 chg=0`）。
- 目标固件：DEV 档 + 本地 Wi-Fi 维护控制台公钥叠加构建（`V3.1.4 git=3bc145f elf=27c773f9`，`1,779,920 B`，空闲 9%）。
- 升级前基线：`app1`，`state=valid`，`V3.1.4 git=550988c elf=30e84820`。

| 编号 | 场景 | 关键实测观测 | 结果 |
| --- | --- | --- | --- |
| P1 | 蓝牙 `0x28` 切 Wi-Fi + Web OTA 流式写入 `app0` | `POST /ota` 耗时 **39.20 s**（目标 ≤ 60 s），`HTTP 200 {"ok":true,"ver":"V3.1.4","reboot_ms":1500}` | **PASS** |
| P2 | 30 s 启动稳定与 OTA 自动确认（不中断） | 重启进蓝牙待满 > 38 s 后再 `0x28` 切 Wi-Fi：`GET /ota/info` 与 `rtkcon` `ota status` 均确认 `running=app0 state=valid git=3bc145f elf=27c773f9 rollback_possible=yes` | **PASS** |
| P3 | 纯电池 + 4G（PDP/conn0 在线）+ Wi-Fi AP + UM981 + OLED 全载连续采样 | `net status` 确认 `phase=ready sim=ready reg=home csq=22..23 pdp=up conn0=open`；连续 10 组（22 s）`power status` 测得 `battery_mv` 稳定在 **`3844–3852 mV`**（峰峰值仅 **8 mV**，无 4G 发射脉冲压降毛刺），`raw=68–69%`，显示电量全程锁定 `68%`（约 2 min 后自然缓降至 `3836 mV / 67%`）；`gnss pipe drop=0`，`exec overruns=0`，`heap_min=57–62.6 KB`（远高于 30 KB 预算） | **PASS** |
| P4 | `power simbat 5` 低电注入、4G 在线保持与 `off` 退出恢复 | 注入 `5%` 立即切入模拟态（`0mV 5%`），持续 3 s 期间 4G `pdp=up`/`conn0=open` 保持不断开；执行 `power simbat off` 2.5 s 后立即恢复真实采样 `3846 mV 68% (raw=68%)`，无低电误锁 | **PASS** |
| P5 | 退出 Wi-Fi 恢复蓝牙工作模式 | `uptime_s=104`（已过启动守卫）后执行 `radio bt`，重启后蓝牙 SPP `0x01`（`sn=1825L0001 hw=V1.41 fw=V3.1.4`）与 `0x45`（97 B）均恢复正常应答 | **PASS** |

## 4. 未覆盖项（NOT_RUN）

| 项 | 状态 | 说明 |
| --- | --- | --- |
| 外置喇叭纯电池供电（拔 USB、非满电）鸣响 + 蓝牙 SPP 0x41 心跳联调 P2 / 手机 0x45 | **NOT_RUN** | 串口 HIL 时处于 USB 供电满电平台（`4194 mV / 100%`）；拔 USB 电池大电流百分比级压降需经蓝牙联调复验 |
| P2 主板真实室外低温冷冻放电与回室回温（≥10% 持续 3 min）慢回弹实板验收 | **NOT_RUN** | 室内常温下已完成 4G 全载 `[10..15]` 滤波稳定性、`simbat` 与 1% 自然缓降验收；极端低温工况仍待室外/温箱复验 |
| 带 SGM41513 充电芯片的 P2（如 `1826M0056`，`detect=i2c` 档）实板回归 | **NOT_RUN** | 本次实板为无充电芯片的 `1825L0001`（`detect=usb_adc` 档） |
