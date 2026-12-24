# PF1 HIL 报告

日期 2026-12-24。实机镜像来自 `feat/product-families@7e006c9f`，DEV 档，固件 `V3.1.5`。后续 `324b91eb` 只改主机测试夹具，固件输入文件相同。P2 的 ELF 标识为 `76cf820d`，8 MB 板为 `3e0a4988`。

| 板卡 | 核对依据 | 操作范围 |
| --- | --- | --- |
| ESP32 8 MB 测试板 | CH340 `/dev/ttyUSB0`，只读 MAC `28:56:2f:83:d7:44`，ESP32-D0WD-V3 rev 3.1，蓝牙 `28:56:2F:83:D7:46`，派生 SN `D746` | 清空 Flash、串口烧录、控制台写入测试 PN、网页 OTA |
| P2 v1.41 `1825L0001` | `/dev/ttyACM0` 2 Mbaud；蓝牙 `C4:D8:D5:AB:62:86`，Nav `0x08` 读取 SN 与 PN | 仅经 Wi-Fi OTA 写固件，串口用于状态和确认日志 |

| 任务卡 HIL 项 | 结果 | 关键证据 |
| --- | --- | --- |
| 8 MB 板空片烧录 | PASS | 擦除成功、写入校验通过。`boot stable`，`board unknown`，`pn -- (empty)`，`identify absent`，`psram initialized`。主机 BR/EDR 扫描发现 `RTK-D746`。 |
| 写入测试 PN `0000000000000` | PASS | 写入后软件重启，`board TestBoard pn_model=00`，`pn 0000000000000 (ok)`。`cellular`、`oled`、`radio` 和 `tilt` 均为 `not_installed`。 |
| 8 MB 双槽 OTA | PASS | 第一次上传 HTTP 200，`app0 → app1`，31.192 s 确认，`app1 state=valid`。第二次由网页 OTA 写入 1,766,016 B，固件报告 `result=ok`，`app1 → app0`，31.187 s 确认，复查 `app0 state=valid`。第二次客户端等待最终 HTTP 回包超时，设备状态已独立核验。随后以关闭 HTTP 持久连接、禁用 `Expect` 请求头的客户端复测，HTTP 200，`app0 → app1`，31.181 s 确认，两个槽均为 `valid`。P2 的 `rtk_main.bin` 在收到 288 B 镜像头后以 HTTP 400 `bad_image` 拒收。 |
| PN 标明有 4G、OLED | PASS | 重启后 `0000000000102` 报 `cellular_mismatch,display_mismatch`，四项组件保持 `not_installed`。经 DEV 配对窗口，蓝牙 Nav `0x08` 回读 PN 及标志 `0xB0`，随即关闭窗口。Wi-Fi 登录及 `/ota/info` 返回 HTTP 200，同族镜像成功切槽并确认。 |
| P2 `1825L0001` 回归 | PASS | `rtk_main.bin` 上传 HTTP 200，从 `app1` 切换到 `app0`。UART 在 31.462 s 打印 `confirmed running image`，`app0 state=valid`。最终固件在 Wi-Fi 下登录、返回 WebSocket 状态和退出 ACK，随后可重新连蓝牙。4G `phase=ready sim=ready reg=home pdp=up`，OLED 刷帧计数增长且采样时 `i2c_err=0`，GNSS `running model=UM981 baud=460800`。最终固件拒绝 `rtk_main_8m.bin`（HTTP 400 `bad_image`），仍在 `app0`。 |

P2 测试前后蓝牙 `0x08` 均返回 PN `1322180330132`、标志 `0xC0`。`unsupported` 来自原有倾斜选配码，设备 PN 未写入。对应 `rtk_main.bin`、`.elf`、`.map` 保存在本机交付目录 `RTK_Main/RTK_main/builds/hil-1825L0001-7e006c9f/`，BIN SHA-256 为 `dba01ba165073ed876ad02fd47dfa8a58b8e24e07ce06162e86463012c9e7d7c`。

8 MB 测试板恢复 PN `0000000000000` 后正常启动，保持蓝牙模式，执行 `status sys` 回读为 `ok`。

## 边界

- ESP32 8 MB 测试板的 Flash 写入与 OTA 槽以 8 MB 分区表验证。IDF 启动时报告映射 4 MiB PSRAM，控制台独立确认初始化成功。
- `esp32-4m` 无可用实体板，实机 OTA 为 `NOT_RUN`。其实际镜像参与了三族 OTA 头校验矩阵。
- P2 OLED 由实机刷帧与 I2C 计数验证，目视检查 `NOT_RUN`。GNSS 已进入运行态，室内未取得定位，RTK 固定解 `NOT_RUN`。
