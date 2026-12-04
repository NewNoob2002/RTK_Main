# 软件同事交接包（2026-12-04）

本包交给 Nav App 和 MQTT 平台同事，内容包括测试固件、升级方法、App 适配说明和平台接口文档的位置。固件包不入库，由 Architect 另行发送。

## 1. 测试固件

| 项 | 值 |
| --- | --- |
| 版本 | `V3.1.0`（镜像描述符 `PROJECT_VER`） |
| 源码 | `main@224f94d`，ESP-IDF v6.1，`idf.py build` 0 告警 |
| 适用硬件 | P2 v1.41（ESP32 4 MB Flash + EC600U 4G） |
| 内置 MQTT CA | 测试 VPS 自签 CA，`CN=RTK MQTT Test CA`，有效期至 2036-11-22，仅用于连接测试 VPS `34.150.68.236:8883` |
| 镜像大小 | 1,809,302 B（OTA 槽 0x1E0000） |

| 文件 | 用途 | SHA-256 |
| --- | --- | --- |
| `rtk_main-V3.1.0-224f94d-ota.bin` | 网页 OTA 上传，也是串口烧录的应用镜像 | `65ce42253eec8d67ddf29d055e35bc80522294ace907c2fd4ad2cca11fc5a77b` |
| `serial/bootloader.bin`、`serial/partition-table.bin`、`serial/ota_data_initial.bin` | 串口全量烧录（新板或旧 bootloader 板） | 见包内 `firmware/SHA256SUMS` |

升级和验证步骤见 [FIRMWARE-UPGRADE.md](FIRMWARE-UPGRADE.md)。

## 2. 本版相对上一交付的变化

| 编号 | 变化 | 影响谁 |
| --- | --- | --- |
| NW1 | MQTT 请求在 4G 通道上的跨任务交接改为主动唤醒。实测中位数 `fence.list` 326.7→250.5 ms、`fence.get` 309.4→238.9 ms、`fence.patch` 516.3→451.7 ms，协议不变 | 平台（只是更快） |
| N3c(一) | 蓝牙 0x33 Nav“物联网平台”页接入设备真实 MQTT 配置，增加 CA 扩展字节 | App |
| NW2 | 控制台 `mqtt status` 可区分建链/TLS 失败（`open:5`）与认证失败（`conn:5`） | 平台联调排错 |

2026-12-04 硬件验证：联合 HIL 报告见 [HIL-n3c-nw2.md](../../reports/HIL-n3c-nw2.md)。另经人工确认，0x33 设置后拔电重启配置保持，真实 Nav App 2.0.0 物联网平台页显示正常。

## 3. 文档索引

| 对象 | 文档 |
| --- | --- |
| App 同事 | [NAV-APP-ADAPTATION.md](NAV-APP-ADAPTATION.md)：0x33/0x28/围栏消息、需要 App 修改的事项、待双方确认的协议 |
| 平台同事 | [wp-fence-srv/README.md](../wp-fence-srv/README.md)（交接材料总入口）、[MQTT-API-REFERENCE.md](../wp-fence-srv/MQTT-API-REFERENCE.md)（12 项操作与事件 JSON）、[GAPS-AND-TODO.md](../wp-fence-srv/GAPS-AND-TODO.md)（平台待完善项与排错速查） |
| 线路契约 | [手机 SPP 帧协议](../../protocol/phone_protocol.md)、[MQTT 围栏协议 v1.0.1](../../protocol/mqtt_fence_protocol.md) |

## 4. 需要同事回复的事项

| # | 对象 | 事项 |
| --- | --- | --- |
| Q1 | App | 0x34 是否可用作分包上传 MQTT CA 的消息号（流程草案见 NAV-APP-ADAPTATION §4.1） |
| Q2 | App | MQTT 失败原因是否需要通过 0x33 扩展返回，App 打算怎样展示（APP-09） |
| Q3 | App | APP-01、APP-02、APP-06 为必须修改项，请给出排期 |
| Q4 | 平台 | GAPS-AND-TODO §3.1 上线前必须项的排期；生产 broker 的 CA 文件（换 CA 当前需重编固件） |
