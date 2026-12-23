# HIL-BSS1 — `s_app` 移回 `.bss` 真机验证

- 日期：2026-12-23（UTC+09:00）；设备：P2 v1.41，SN `1825L0001`，GNSS UM981
- 固件：分支 `fix/app-context-bss` `705cd14e`，PRODUCTION 档，叠加台架维护公钥；`V3.1.4 git=705cd14 build=78490829`，1,717,200 B
- 方式：蓝牙 SPP（`0x01`、`0x28`、`0x32`）与 SoftAP 网页接口，未使用串口

| # | 项 | 关键证据 | 结果 |
| --- | --- | --- | --- |
| 1 | Wi-Fi OTA | 由 `git=ee08e8b`（`app0`）升级，`POST /ota` HTTP 200，37.0 s | PASS |
| 2 | 启动与确认 | `/ota/info`：`part=app1 state=valid git=705cd14 build=78490829` | PASS |
| 3 | 蓝牙模式 | OTA 重启后 `0x01`、`0x32` 应答正常 | PASS |
| 4 | Wi-Fi 模式 | 登录、`/ota/info`、`/ws` 正常；运行 40 s 时 `heap_free=72,900`、`heap_min=61,784`、`heap_largest=65,536` B | PASS |
| 5 | 扩展从未设置时的默认值 | 测试前 `0x32` 配置全空，v1 查询回 `ext_ver=1`，其余为 0 | PASS |
| 6 | 只写 42 B 旧格式后重启读回 | 写入 `bss1-hil.invalid:18080`，经两次软件重启后 42 B 与 52 B 应答均与写入后一致，`ext_ver=1` | PASS |
| 7 | 恢复原值 | 写回全零并读回一致 | PASS |

第 6 项对应本次改动的主要风险：记录若以版本 0 落盘，重启后会被拒收并丢失配置。

## 未覆盖

- 恢复原值后没有再次重启核对。
- 4G、NTRIP、MQTT 与 GNSS 数据通路未专项复测，本次改动不涉及。
- 未采集串口日志，启动确认以 `/ota/info` 的 `state=valid` 为准。
