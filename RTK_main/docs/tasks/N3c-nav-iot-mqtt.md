# 任务卡 N3c — Nav 0x33 IoT 设置接通 MQTT 配置（含 CA 上传协议规划）

- **日期**：2026-12-04
- **上游**：ADR-0021（N3 预留）、N3a MQTT 链路、F2 Wi-Fi 模式 MQTT、`docs/reports/NAV-APP-requests.md`（APP-06/07/08/09）、`docs/PROGRESS.md` Req-014/015。
- **状态**：待实施。第一部分（0x33 接通）可直接开工；第二部分（CA 上传 0x34）是协议提案，报文 ID 与字节布局须先与 App 同事确认，确认前只实现设备端 CA 存储，不开放蓝牙报文。

## 1. 现状

- 0x33（Nav 角色）只是占位：`handleThingsboard`（`components/link_core/services/PhoneCompatService.cpp:806-826`）查询原样回 86 B，设置原样存 RAM+NVS（`StorageModule::setPhoneThingsboard`），与 MQTT 链路无关。Nav 的 IoT Platform 页面因此显示端口 0、未连接。
- 实际 MQTT 配置是 `mqtt.*` 组（`main/modules/storage/MqttSettings.cpp`）：`enable / host(≤63) / port / tls / pass(≤63) / interval(1–3600 s)`，经 `SettingsBackend::postNetGroup` → `StorageVerb::kSetMqttGroup` 在 kLink 落 NVS 后发布 `mqttConfig`。Client ID 与用户名固定用 SN（服务器 ACL 按 SN 限定主题，APP-06）。
- 设置帧载荷 > 86 B 时多出的字节当前被忽略（`copy_n` 只取 86 B），所以在 86 B 后追加扩展字段对旧固件无害；查询应答目前固定 86 B，旧 App 对更长应答的容忍度未知。
- CA：编译期 `CONFIG_RTK_MQTT_CA_PEM` 写死（1–4096 B）。`MqttClient` 已实现模组侧 `kCaList → kCaDelete → kCaUpload(AT+QFUPL)` 比对重传，缺的是运行期证书来源。

## 2. 第一部分：0x33 接通 `mqtt.*`

### 2.1 基础 86 B 映射（布局不变）

| 偏移 | 字段 | 映射 |
| --- | --- | --- |
| 0 | Thingsboard_enable | `mqtt.enable`（0/1，其他值拒绝） |
| 1 | Thingsboard_status | 仅查询：MQTT 运行态（0 未连接 / 1 已连接；设置时忽略） |
| 2–17 | Client_ID | 查询回 SN；设置时忽略（APP-06） |
| 18–33 | Username | 查询回 SN；设置时忽略（APP-06） |
| 34–49 | Pwd（16 B） | `mqtt.pass`；全 0 表示不修改（避免回读掩码覆盖密码），查询回全 0 |
| 50–81 | Thingsboard_ip（32 B） | `mqtt.host`；超过 31 字节的地址只能走扩展字段 |
| 82–85 | Thingsboard_port | `mqtt.port`（1–65535）；字节序按现有 0x12 NTRIP 端口实现，HIL 抓包确认 |

### 2.2 扩展字段（追加在偏移 86 之后，可选）

| 偏移 | 长度 | 字段 | 说明 |
| --- | --- | --- | --- |
| 86 | 1 | ext_ver | =1；无此字节即旧 App，只处理 86 B |
| 87 | 1 | flags | bit0 `tls`（APP-07）；bit1 `ca_custom`（1 = 使用已导入的自定义 CA，0 = 固件内置 CA）；其余位置 0 |
| 88 | 2 | interval | `mqtt.interval` 秒，小端，0 = 不修改（APP-08） |
| 90 | 64 | host_ext | 非空时覆盖偏移 50 的 32 B 地址，NUL 结尾 ≤63 |
| 154 | 64 | pass_ext | 非空时覆盖偏移 34 的 16 B 密码，NUL 结尾 ≤63 |
| 218 | 1 | fail_reason | 仅查询：0 无 / 1 无 4G / 2 DNS / 3 TLS 证书 / 4 认证失败 / 5 broker 拒绝 / 6 CA 缺失（APP-09） |
| 219 | 1 | ca_state | 仅查询：0 未导入 / 1 已导入且有效 / 2 已导入但已过期或解析失败 |

- 设置帧总长 218 B，查询应答总长 220 B，均远小于 1024 B 载荷上限。
- **兼容**：查询帧载荷首字节为 `ext_ver=1` 时才回 220 B，否则回原 86 B，旧 App 不受影响。
- `ca_custom=1` 而 `ca_state≠1` 时设置失败（`02 02`），不改任何字段。
- 设置走 `postNetGroup` 组写（与 Web/控制台同一事务），等 NVS 提交后再应答（参照 0x33 Survey PPP 的 deferred 应答），不再写 86 B 占位记录；旧占位 NVS 键读后不再使用。

## 3. 第二部分（提案）：CA 证书分包上传 0x34

0x33 不承载证书：PEM 单个根证书 0.7–2.1 KB，证书链 3–6 KB，固件上限 4096 B，单帧载荷上限 1024 B。

| 子命令（载荷首字节） | 方向 | 载荷 | 应答 |
| --- | --- | --- | --- |
| 0x01 BEGIN（设置） | App→RTK | `total_len u16 LE`（1–4096）+ `crc32 u32 LE`（整份 PEM） | 0 成功 / 1 忙 / 2 超长 |
| 0x02 DATA（设置） | App→RTK | `offset u16 LE` + `len u16 LE`（≤512）+ 数据 | 0 成功 / 3 偏移不连续 |
| 0x03 END（设置） | App→RTK | 无 | 0 已生效 / 4 CRC 错 / 5 不是合法 PEM 证书 |
| 0x04 DELETE（设置） | App→RTK | 无 | 回到固件内置 CA，`ca_custom` 自动清 0 |
| 0x00 INFO（查询） | App→RTK | 无 | `ca_state u8` + `sha256[32]` + `not_after` 年月日 + Subject CN（≤64 B） |

- 设备只在 RAM 暂存一份上传（≤4 KB），END 校验 CRC32 与 PEM 解析通过后才写 NVS（`rtk/mqtt_ca` blob，原子替换）；BEGIN 后 30 s 无数据或蓝牙断开即作废。
- 生效后 `MqttClient` 现有比对流程负责删除旧证书、`AT+QFUPL` 上传并重连。
- 同一份 NVS 证书再由 Wi-Fi 网页上传（优先实现，Req-015）与 MQTT 通道共用。
- 0x34 在 `phone_protocol.md` 中属“未知 ID 不回复”段，需 App 同事确认未被占用后再定。

## 4. 约束

- 不修改 `docs/frozen.sha256` 清单内文件；新增 RAM：CA 上传缓冲 4 KB 仅在 BEGIN 后存在，优先复用已有工作区，静态 DRAM 增量需在报告中列出。
- 密码不回读；日志不打印密码与证书内容（只打印 SHA-256 前 8 字节）。
- Web/控制台/0x33 三个入口写同一组 `mqtt.*`，以最后一次提交为准。

## 5. 验收

- 主机单测：0x33 新旧两种长度的查询/设置、字段校验、`ca_custom` 前置条件、密码全 0 不修改；常规 + ASan/UBSan 全过。
- `idf.py build` 0 warning，`sha256sum -c docs/frozen.sha256` 通过。
- HIL：Nav 2.0.0（旧 App）读写 0x33 后 MQTT 能连上 VPS 并在 Web 页面看到同一配置；扩展字段用脚本（`tools/hil/spp_*.py` 风格）验证 TLS/interval/长地址。
- 交付报告 `docs/reports/N3c-nav-iot-mqtt.md`，并更新 `docs/protocol/phone_protocol.md` 与 `NAV-APP-requests.md`。
