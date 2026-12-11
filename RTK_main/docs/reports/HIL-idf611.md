# IDF611 ESP-IDF v6.1.1 P2 HIL

- 日期 2026-12-11（UTC+09:00），分支 `chore/idf-v6.1.1`，构建提交 `946742e`。依据为 [IDF611 适配报告](IDF611-sdk-v6.1.1.md) §5。
- 台架 P2 v1.41，SN `1826M0056`，ESP32 rev 3.1，CM680 GNSS，EC600U 4G。控制台 `/dev/ttyACM0`（2 Mbaud）。OTA 经主机 `wlan0` 连设备 SoftAP `192.168.10.12`，默认路由保持在有线 `enp5s0`。SPP 由同网段软路由（Armbian，BlueZ，控制器 `2D:16:DE:22:24:AD`）以 PHONE 角色连接 RFCOMM 通道 1。
- 证据目录为已忽略的 `RTK_main/builds/hil-idf611-logs/`，下文文件名均相对此目录。
- 测试前设备运行 `V3.1.4`（IDF v6.1），`app1` 为 `valid`，无线模式 `bt`。证据 `baseline-console.log`。

## 镜像

`idf.py -B builds/hil-idf611` 默认配置构建 PASS，0 warning。`rtk_main.bin` 1,659,440 B，SHA-256 `479cedcd2555b67a2d8e84367673bbb8de1dbce71a58e00f3f819a389ec6aaa4`。证据 `build.log`、`image.sha256`。

## 结果

| 项目 | 结论 | 说明 |
| --- | :---: | --- |
| 双槽 Wi-Fi OTA | PASS | 同一镜像先写 `app0`（HTTP 200，45.4 s），再写 `app1`（HTTP 200，35.3 s）。每次复位后约 31 s 自动确认为 `valid`，`sys info` 报 `idf v6.1.1`。证据 `ota-upload.log`、`ota-upload-2.log`、`post-ota-console.log`、`slot2-console.log`。 |
| 回滚 | PASS | `ota rollback yes` 切回 `app0`，31.5 s 后 `confirmed running image`，两槽均 `valid`。证据 `rollback.log`、`after-rollback-2.log`。 |
| Web 与 `/ws` | PASS | `web_load.py --duration 120`：首页中位 680 ms、P90 1141 ms；状态推送 120 次，缺失 0，最大间隔 1.16 s；ACK 中位 113 ms。证据 `web-load.json`。 |
| SPP 配对 | PASS | `bt pair open 120` 后软路由 SSP 数字比较配对成功（Bonded），随后关闭配对窗口。证据 `bt-pair-router-2.log`。 |
| SPP RTCM + 产品混合 60 s | PASS | 产品请求 1200/1200 应答，丢失 0，RTT P50 61 ms、P99 123 ms。主机 RTCM 360 帧全部计入板端 `phone source drop=360`：NTRIP 在流时按 `source ntrip (auto)` 仲裁丢弃，符合策略。`frames_rx=replies_tx`，`write_errors=0`。证据 `spp-mix60.json`、`spp-after.log`。 |
| SPP 重连 10 次 | PASS | 10/10 轮 PASS，丢失均为 0；前后空闲堆 39.5 KB 未下降。证据 `spp-reconnect10.log`、`spp-reconnect-after.log`。 |
| SPP 会话中关闭蓝牙栈 | PASS | SPP 传输中执行 `radio wifi`，主机侧连接超时，设备 `software` 复位进入 Wi-Fi 模式，无 abort/panic/堆破坏日志；`radio bt` 恢复后 10 s SPP 复测 PASS。证据 `spp-deinit-*.log`、`spp-final.log`。 |
| UART | PASS | 2 Mbaud 控制台全程可用；GNSS 460800、`baud_fail=0`，`pipe_uart write_err=0`。 |
| 4G / NTRIP | PASS | PDP `ready`，NTRIP `streaming`。证据 `slot1-console.log`。 |
| esp_timer / 指示 | PASS | `ind`：`maxTimerLateUs=29`，`fault=0`。 |
| I2C 充电 | PASS | 启动日志 `charger=ok`。 |
| NVS 兼容 | PASS | 升级后 SN 与 NTRIP 配置保持。 |
| SPP 双连接（PHONE + ALARM） | PASS | 软路由两块控制器分别连接：`2D:16:DE:22:24:AD` 作 PHONE 跑 40 s 混合负载，产品请求 797/797 应答、丢失 0、RTT P99 50 ms；`15:E2:19:53:79:02` 经 `bt trust` 入白名单作 ALARM，每 1 s 发 0x41 心跳，50 s 内收到 0x40 推送 48 次，会话未断。期间 `sessions 2/2`。预备轮中第二台未知设备不发 HELLO 被 5 s PENDING 超时断开、静默 ALARM 被 3 s 超时断开，均符合 `LinkManager.hpp` 规则。测试后已 `bt untrust`。证据 `dual-phone-alarm-*.log`、`dual-*.log`、`dual2-*.log`、`dual3-*.log`。 |

## 资源

| 场景 | free | min | largest | `internal_budget` |
| --- | ---: | ---: | ---: | --- |
| v6.1 基线（BT，运行 5 h） | 36.6 KB | 30.1 KB | 32.0 KB | FAIL |
| v6.1.1 BT 刚启动 | 42.0 KB | 35.5 KB | 34.0 KB | FAIL |
| v6.1.1 BT，SPP 混合与 10 次重连后 | 39.5 KB | 32.4 KB | — | — |
| v6.1.1 Wi-Fi，Web 负载后 | 64.7 KB | 44.2 KB | 60.0 KB | PASS |

BT 模式 `internal_budget` FAIL 在升级前已存在，非本次引入；v6.1.1 未见退化。

## 观察

- Bluetooth → Wi-Fi 切换时的 `W phy_comm: Clear the flag of Bluetooth before it's set` 非 v6.1.1 引入：将原 v6.1 镜像（`builds/v3.1.4`，SHA-256 前缀 `8321c4686f8b2909`）OTA 至 `app1` 后执行 `radio wifi`，同样出现该警告。告警来自 `esp_phy` 在 BT 调制解调器标志未置位时清除；`bt.c` 的 PHY 开关路径两版本一致（v6.1.1 仅改 `esp_phy_modem_init/deinit` 传参），切换结果正常。证据 `warn-v611-switch.log`、`warn-v61-switch.log`。对照后已两次 OTA 恢复两槽为 v6.1.1。
- `i2c GPIO 21/22 not usable` 与 `gpio conflict GPIO[26]` 在 v6.1 镜像启动日志中同样出现，非本次引入。

## 收尾状态

设备运行 `app1`，两槽均为 v6.1.1 镜像且 `valid`，无线模式 `bt`，配对窗口关闭。软路由两块控制器与设备各保留一条配对记录，白名单恢复为 1 项。
