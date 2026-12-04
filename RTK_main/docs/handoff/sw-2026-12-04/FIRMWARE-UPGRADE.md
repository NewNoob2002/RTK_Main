# 测试固件升级与验证

固件信息与 SHA-256 见 [README.md](README.md)。升级前在包内 `firmware/` 目录核对文件摘要：`sha256sum -c SHA256SUMS`。下文命令均在该目录执行。

## 1. 网页 OTA（推荐，保留全部配置）

1. 让设备进入 Wi-Fi 网页配置模式，任选一种：
   - Nav App 发蓝牙 0x28 SET，负载 `[0]=1`。设备回 `01 01` 后约 250 ms 重启进入 Wi-Fi 模式。
   - 控制台（USB 串口，2 Mbaud）执行 `radio wifi`。
2. 手机或电脑连接热点 `P2-<SN>`，默认口令 `12345678`。设备地址固定为 `http://192.168.10.12/`。
3. 打开“系统 → 固件”页，选择 `rtk_main-V3.1.0-224f94d-ota.bin`。页面会显示“当前版本 → 新版本”，确认后上传，约 20 s 完成。
4. 设备回 `{"ok":true,"ver":"V3.1.0",...}` 后自动重启。新镜像正常运行 30 s 后才确认有效。这 30 s 内若崩溃、看门狗复位或掉电，bootloader 会自动回到旧版本。
5. 热点无人连接满 300 s，或在网页点“退出”，设备回到蓝牙模式。

也可用命令行上传，这与网页走同一接口：

```sh
curl --data-binary @rtk_main-V3.1.0-224f94d-ota.bin -H 'Content-Type: application/octet-stream' http://192.168.10.12/ota
curl http://192.168.10.12/ota/info    # 查看运行槽与另一槽版本
```

注意：设备允许降级，不比较版本号。自动回滚由 bootloader 执行，需要开启回滚的新版 bootloader。只做过 OTA、从未用 §2 串口刷过本版 bootloader 的旧板子，OTA 仍可用，但新镜像启动失败时不会自动回退。

## 2. 串口烧录（新板、救砖或补 bootloader）

只写下面四个区域。**不要**擦除整片，也不要从 0x0 写合并镜像，否则会清掉 NVS 中的 SN、MQTT/NTRIP 配置和围栏。

```sh
python -m esptool --chip esp32 -p <串口> -b 460800 --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-size 4MB --flash-freq 80m \
  0x1000  serial/bootloader.bin \
  0x8000  serial/partition-table.bin \
  0xe000  serial/ota_data_initial.bin \
  0x10000 rtk_main-V3.1.0-224f94d-ota.bin
```

写 `ota_data_initial.bin` 会让设备从 app0 启动，这是有意的。分区表：nvs 0x9000、otadata 0xE000、app0 0x10000、app1 0x1F0000（各 0x1E0000）、spiffs 0x3D0000、coredump 0x3F0000。

## 3. 升级后验证

| 检查 | 方法 | 期望 |
| --- | --- | --- |
| 版本 | 蓝牙 0x01 查询 @32 固件版本；或网页“系统 → 固件”；或控制台启动日志 | `V3.1.0` |
| 配置保留 | Nav“物联网平台”页 | 开关、地址、端口与升级前一致，密码栏为空（设备不回读密码） |
| MQTT 在线 | Nav 物联网平台页状态；或控制台 `mqtt status` | 在线（`state=online`） |
| 围栏 | Nav 围栏页或平台 `fence.list` | 条数与升级前一致 |

MQTT 连不上时，看控制台 `mqtt status`：

| `last_error` | 含义 | 处理 |
| --- | --- | --- |
| `open:5` | TCP/TLS 建链失败 | 核对 broker 地址和端口；服务器证书须由固件内置 CA 签发，IP 直连须含 `IP:<IP>` 与 `DNS:<IP>` SAN；本测试固件只信任测试 VPS 的 CA |
| `conn:5` | broker 拒绝认证 | 核对 `mqtt.pass` 与 broker 账号，用户名固定为设备 SN |
| `fails`、`backoff_ms` | 连续失败次数（封顶 6）、距下次重试剩余时间 | 等待重试或修正配置后重启 |
