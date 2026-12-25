# N2K 8 MB 测试板 HIL 报告

日期 2026-12-25。DEV 档，固件 `V3.1.5`，产品族 `esp32-8m`（`rtk_main_8m.bin`）。

| 板卡 | 核对依据 | 操作范围 |
| --- | --- | --- |
| ESP32 8 MB 测试板（无外设、无 CAN 收发器） | CH340 `/dev/ttyUSB0`，烧录前 `esptool flash_id` 核对 MAC `08:d1:f9:dd:3e:e4`，ESP32-D0WD-V3 rev 3.1，Flash 8 MB（`ef 4017`），无 PSRAM，PN `0000000000000`（`TestBoard`），`hw_rev V2.0` | 用户 2026-12-25 授权；烧录 `esp32-8m` 并通过 2 Mbaud 串口验证启动、零组件行为与 `n2k selftest` 片上回环 |

| 验证项 | 结果 | 固件 | 关键证据 |
| --- | --- | --- | --- |
| 1. `esp32-8m` 烧录与启动稳定 | PASS | `04a6c424` + 单脚回环修正 | `boot: 17 steps, 2 skipped, 1079 ms total`，`board TestBoard`，`pn 0000000000000 (ok)`，`radio=bt reason=default`，31.116 s 输出 `[STORE] boot stable, failure count cleared` |
| 2. 无 CAN 板型零开销与 `n2k status` | PASS | 同上 | `n2k=inactive bus=closed tx_gpio=-1 rx_gpio=-1 addr=0 uid=0 avail=0x00`，8 项 PGN 均 `avail=0 sent=0`；`n2k pgn 129025 200` 拒绝返回 `ERR link not running` |
| 3. `n2k selftest` 片上 TWAI 250 kbps 29 位扩展帧回环 | PASS | 同上 | `n2k selftest`（默认单脚 GPIO22）、`n2k selftest 18`、`n2k selftest 19 19` 及连续 5 次重复执行全部返回 `OK twai loopback PASS tx=<pin> rx=<pin> id=0x09f80116 len=8`，收发 ID/长度/8 字节载荷全一致，`heap_min` 稳定在 `98380 B` |
| 4. 非法/受限引脚拦截 | PASS | 同上 | `n2k selftest 6 7`（Flash 脚）、`n2k selftest 16 17`（PSRAM 脚）、`n2k selftest 34`（只输入脚）均返回 `ERR unsafe gpio for current family` |
| 5. S20 真实 CAN 收发器（SN65HVD230）与总线上线 | NOT_RUN | — | 现有开机 S20 运行 `NEMA2000_ESP` 原型固件，尚未经串口烧录 `esp32-4m` |
| 6. S20 UM982（GPIO9/10）与 RS232 联调 | NOT_RUN | — | 同上 |

## 发现与处理

- 首轮实测（`04a6c424`）在无外部 CAN 收发器的 8 MB 测试板上执行 `n2k selftest`（原默认 `tx=22 rx=21`）返回 `ERR twai loopback self-test failed`：经典 ESP32 的 SJA1000 兼容 TWAI 控制器没有片内回环开关（`twai_ll_set_mode` 忽略 `loopback` 位），无外部收发器时必须将 TX 与 RX 经 GPIO 矩阵映射到同一引脚（`tx == rx`，与 IDF v6.1 自身 `test_twai_common.cpp` 一致）。
- 修正 `N2kCmds.cpp` 与 `ResourceCheck.hpp`：新增公开单脚校验 `board::resource::checkPin()`，无板载 CAN 引脚时 `n2k selftest` 默认单脚 GPIO22 回环，并支持 `n2k selftest [gpio | tx_gpio rx_gpio]`（允许 `tx == rx`，仍拦截 Flash/PSRAM/只输入脚）；`TwaiBus::runLoopbackSelfTest()` 补充失败阶段告警日志。修正后重刷复测全通过。
