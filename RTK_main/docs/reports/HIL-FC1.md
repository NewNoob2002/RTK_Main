# FC1 HIL 报告

日期 2026-12-24 至 2026-12-25。DEV 档，固件 `V3.1.5`，产品族 `esp32-8m` 与 `p2-4m`。

| 板卡 | 核对依据 | 操作范围 |
| --- | --- | --- |
| ESP32 8 MB 板（不是 HIL-PF1 所用的那块） | CH340 `/dev/ttyUSB0`，每次烧录前核对 MAC `08:d1:f9:dd:3e:e4`，ESP32-D0WD-V3 rev 3.1，派生 SN `3EE6`，未检测到 PSRAM | 用户授权整片擦除、烧录、写入身份数据与写入中复位，测后不要求恢复 |
| P2 v1.41 `1825L0001` | `/dev/ttyACM0` 2 Mbaud，切换模式前用 `bt status` 核对名称 `P2-1825L0001` | 用户 2026-12-25 授权；仅经 Wi-Fi OTA 更新应用并读串口，未擦除，未写身份或配置 |

| 任务卡 HIL 项 | 结果 | 固件 | 关键证据 |
| --- | --- | --- | --- |
| 1. 空片自动开热点并能登录 | PASS | `378da120` | `W: pn empty: entering first config`，`radio=wifi reason=first_config`，`SoftAP RTK-3EE6 up`。Chrome 登录后直接打开工厂页，显示“设备还没有写入产品编码 (PN)” |
| 2. 网页写入 PN、SN、`hw_rev` 并重启 | PASS | `378da120` | 写入 `0000000000000`、`FC1T0002`、`V2.0`，页面改为提示重启，刷新后提示仍在。点“退出并返回蓝牙”后 `reset reason software`、`board TestBoard`、`radio=bt reason=web-exit`，串口读回三项一致，随后 `boot stable` |
| 3. 未登记主型号可再次改写 | PASS | `37c4594d` 同源工作区构建 | 控制台写入 `1121170900030`，重启后 `W: pn unsupported: entering first config`，值保留；改写后 `board TestBoard` |
| 4. 写入过程中断电 | 部分验证 | 同上 | 发出 PN 与 `hw_rev` 写入后 0–60 ms 内用 EN 引脚复位 12 次，每次读回均为旧值或新值，其中 7 次为新 PN，之后仍可写入。**真正切断供电 NOT_RUN** |
| 补充：首次配置时热点不因空闲关闭 | PASS | `37c4594d` | 空闲上限 300 s，连续记录 345 s 无退出或重启，之后电脑仍能扫描到该热点 |
| 补充：未解锁或超长输入 | PASS | 同第 3 项 | 未解锁写 PN 被拒；13 字符 `hw_rev` 被拒 |
| P2：OTA 升级与 PN 识别 | PASS | `68dd6c4f` | `7e006c9f`（`app0`）→ `app1`，1,768,848 B，HTTP 200，`confirmed running image`、`boot stable`。日志由 `id=1629 mV` 变为 `board P2 v1.41 (family default)` |
| P2：数据与外设回归 | PASS | `68dd6c4f` | SN `1825L0001`、PN `1322180330132`、白名单 1 条与升级前一致；`radio=bt reason=default`，4G 与 OLED `running`，GNSS UM981 `running`，NTRIP `streaming` |
| P2：电源保持 | PASS | `68dd6c4f` | OTA 软件重启后 `power hold ok sense=2550 mV after 29 ms`，升级前为 2553 mV / 30 ms。关机后仅用电池按键开机并松手：用户 2026-12-25 人工测试，反馈“按键开机正常”，无串口日志 |

## 发现与处理

- 首轮网页测试（`37c4594d`）发现 PN 写入成功后页面仍提示“还没有写入 PN”。`378da120` 改为以设备回读为准并提示重启，第 1、2 项已用该提交在空片上重测。
- 连续 12 次提前复位后，设备按现有规则进入恢复模式：`boot failed 12 times, entering recovery mode (Wi-Fi OTA only)`。该模式不打印 `boot stable`，不是 FC1 引入的行为；此时仍可改写身份。

## 边界

- P2 无 PN 有 SN、PN 与 SN 均空两条路径：实机 `NOT_RUN`（不允许擦除数据），由主机测试覆盖。
- P2 的 PN 显示 `unsupported` 来自已有的倾斜选配码，`charger: no ack at 0x1A` 与已存的 11584 字节 core dump 在升级前的日志中也有，均不是本次引入。
- 移除 E1 板型（`68dd6c4f`）后未在 8 MB 板上重测；该产品族原本不含 E1 配置，由门禁覆盖。
- `esp32-4m` 实机：`NOT_RUN`，无可用板卡。
- 网页测试使用电脑版 Chrome 的手机尺寸窗口，手机实机与自动弹出登录页：`NOT_RUN`。
- 首次配置期间写入 PN 后、重启前，工厂页的比对结论仍按当前未识别的板型计算，会显示“含不支持的选配”；重启后为 `ok`。
