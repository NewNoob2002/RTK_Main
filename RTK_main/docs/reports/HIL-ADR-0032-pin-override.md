# ADR-0032 第 7 项引脚覆盖 HIL

集成 PR #53。全量本地门禁 84/84 通过。

日期 2026-12-25。ESP-IDF v6.1.1，DEV `esp32-8m`，固件 `V3.1.5`。初轮镜像 `a9940e5`（ELF `31240cb7`），静态检查修正后的复测镜像 `a712a3e`（ELF `4b39f01f`）。用户仅授权 MAC `08:d1:f9:dd:3e:e4` 的 8 MB 测试板。

## 板卡与操作范围

- `/dev/ttyUSB0` 通过 `esptool read-mac` 核对授权 MAC。芯片为 ESP32-D0WD-V3 rev 3.1。原板型 `TestBoard`，SN `FC1T0002`（见 FC1 报告，热点 `TEST-FC1T0002`），PN `0000000000000`，`hw_rev V2.0`，运行槽与启动槽均为 `app0`，原镜像 `04a6c42-dirty`（ELF `1b8bc65b`）。烧录前用只读方式保存完整 8 MiB Flash 快照。
- `/dev/ttyUSB1` 仅尝试 `read-mac`，设备未返回 MAC。后续操作均在 `/dev/ttyUSB0` 进行。测试镜像只写入已核对的 `app0`，保留原分区表及测试前配置。

## 实机用例

| 用例 | 结果 | 证据 |
| --- | --- | --- |
| 未解锁访问 | PASS | 串口 `factory pins`、WebSocket get 与 set 均返回 `locked`。 |
| Flash、PSRAM、只输入脚 | PASS | `12=6` → `pin_flash`，`12=16` → `pin_psram`，`12=34` → `pin_input_only`。逐次回读原 `pending` 的 `12=19`。`esp32-8m` 启动探测保留 PSRAM 总线引脚。 |
| 重复与格式 | PASS | `12=19,13=19` → `pin_conflict`，重复功能 `12=19,12=21`、`12=-1`、`12:19` → `bad_value`。逐次回读确认记录不变。 |
| 绑带脚与不支持功能 | PASS | `12=12` → `pin_strapping`，`1=19` → `pin_unsupported`，旧记录保持。带 `confirm` 的 `12=5` 保存为 `pending`，重启前改回 `12=19`。GPIO12 未套用。 |
| 合法覆盖试运行 | PASS | `12=19` 由 `pending`、`applied=false`，经三十秒启动窗口转为 `active`、`applied=true`。 |
| 连续三次中断与配置热点 | PASS | 保存 `12=21`，软件重启进入 `pins pending trial 1/3`。每轮在 `radio=bt` 后、稳定窗口期内拉动 RTS，固件报告 `power-on`，依次看到 `2/3`、`3/3`、`pins trial failed; state=disabled`。启动 `radio=wifi reason=first_config`，保存值仍为 21，`applied=false`，运行槽与启动槽同为 `app0`。 |
| 真实 WebSocket 帧与网页解码 | PASS | 通过配置热点登录再解锁，实际 `hello` 包含 `setup=pins_disabled`、`caps["factory.pins"].max=14`。get 回读 `d=-1, v=21`；冲突拒绝携带 `f=12, gpio=19`；写 `12=22` 后 get 为 `pending`；`{"pins":"","confirm":0}` 清除后 get 为 `none` 且无 `v`。12 条实际固件帧输入网页 `decodeFrame()`，检查状态、能力、错误字段和负值默认脚。 |
| 清除后退出配置模式 | PASS | WebSocket 清除后复位，回到 `radio=bt reason=default`，启动稳定，串口读回 `none`、`applied=false`。 |
| `freset` 保留覆盖 | PASS | 保存 `12=19` 并执行 `freset yes`，重启后试运行并转为 `active`、`applied=true`。 |
| `factory erase` 清除覆盖 | PASS | 执行 `factory erase yes` 后回到 PN 首次配置，串口读回 `none`、`applied=false`，槽位未变。 |
| 恢复原板状态 | PASS | 全量快照原样恢复，esptool 校验通过。重启达到稳定，PN、`hw_rev`、运行槽与启动槽以及原镜像均与开始前一致。 |

## 未上板用例

| 用例 | 结果 | 原因与补充证据 |
| --- | --- | --- |
| P2 电源保持与充电待机、S20 外设 | NOT_RUN | 用户只授权 8 MB 测试板。充电待机与 P2 配置模式保留供电脚由主机测试和启动路径评审覆盖。 |
| 停用写盘时精确断电、NVS 注入写失败、记录损坏与较新格式 | NOT_RUN | 采用主机 NVS 断电注入、写入失败与记录编码测试。RTS 用例覆盖在试运行结束前中断启动。 |
| 装有 PSRAM 的硬件总线与旧固件 OTA 回退 | NOT_RUN | PSRAM 总线引脚拒绝已在授权板验证。旧固件的 NVS 读取路径无 `pins` 键，回退时按原板型启动，改线设备须使用支持覆盖的镜像。 |
| 单份存储区不可用且从未写过覆盖 | NOT_RUN | 上板复测后的评审修正：此情形由 `invalid` 改为 `none`，避免已出货 P2 失去蓝牙。只改副本均无有效记录时的判定，由主机测试 `pin_provision` 覆盖，修正后的镜像未再上板。 |
