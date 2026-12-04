# 任务卡 N3d — MQTT Client ID / Username 可配置（空值回落 SN，APP-06 修订）

- **日期**：2026-12-04
- **上游**：N3a MQTT 链路、N3c 第一部分（0x33 接通 `mqtt.*`，合入 `67a519e`）、NW2 失败诊断、`docs/reports/NAV-APP-requests.md` APP-06。
- **状态**：待实施。用户 2026-12-04 确认：长度与 Nav App 0x33 报文字段保持一致；VPS `34.150.68.236` 只用于单独测试，不用于投产。

## 1. 背景与决定

- 现状：`AT+QMTCONN=2,"<SN>","<SN>","<pass>"`（`main/modules/net/MqttClient.cpp:995`），Client ID 和 Username 固定为 SN，只有密码可配。0x33 查询时偏移 2–17、18–33 回 SN，设置时忽略（N3c）。
- 需求：broker 账号由平台签发，平台为每台设备分配 Client ID、Username、Password，设备保存这三项并用于 CONNECT。
- 决定：三项都可配置。**Client ID 或 Username 为空时回落到 SN**，这样旧设备、旧 NVS 和 `p2/%u/#` 模板 ACL 的行为不变。
- 不变：业务主题 `p2/<SN>/…`、LWT `p2/<SN>/online`、旧主题 `v1/devices/<SN>`、遥测 JSON 中的 `client_id`（自报 SN，`MqttProto.cpp:139`）仍然全部用 SN，与 MQTT Client ID 无关。
- 平台约束（写入对接文档，设备无法检查）：Client ID 在同一 broker 内必须唯一，否则多台设备会互相踢下线；一个 Username 只绑定一个 SN 的 `p2/<SN>/#`，禁止多台设备共用账号。共用账号会破坏跨 SN 隔离。

## 2. 字段规则

| 项 | 设置键 | 长度 | 字符集 | 访问 |
| --- | --- | --- | --- | --- |
| Client ID | `mqtt.client_id`（新增） | 0–15 B（0x33 字段 16 B，含结尾 NUL） | 可打印 ASCII 0x21–0x7E，禁止 `"` `\` `;` `,` | `access::kStandardAll`（手机、Web、控制台均可写） |
| Username | `mqtt.user`（新增） | 0–15 B | 同上 | 同上 |
| Password | `mqtt.pass`（已有） | 不变（注册表 ≤63 B；0x33 只能写 ≤15 B） | 不变 | 不变，只写不读 |

- 三个入口（0x33、Web、控制台）使用同一长度上限，保证 App 能读写 Web 设置的值。
- 命令长度：`AT+QMTCONN=2,"15B","15B","63B"` 加 `\r` 共 115 B，不超过 `AtEngine::kCmdBytes = 128`（`components/cellular/include/cellular/AtEngine.hpp:100`）。本卡不改 kCmdBytes。
- 空值表示使用 SN。设置的值等于本机 SN 时归一化为空存储，避免 App“读回再写入”把 SN 写死。

## 3. 改动

1. **设置注册表**：`components/settings/include/settings/Types.hpp` 新增 `KeyId::kMqttClientId`、`kMqttUser`；`components/settings/src/Registry.cpp:1031` 附近按第 2 节注册 `kText`、`Owner::kNet`、`PersistKind::kNvs`；字符校验加在 `Registry.cpp:1131` 附近，与 `kMqttPass` 并列。
2. **配置结构**：`mqtt::Config`（`main/modules/net/MqttProto.hpp:23`）新增 `std::array<char, 16U> clientId{}`、`user{}`；`SettingsBackend` 的 patch mask 新增两位（`main/app/SettingsBackend.cpp:352`、`:640` 附近与 `kMqttPass` 同样处理），`StorageModule::setMqttGroupCmd` 合并。
3. **NVS**：`mqtt_v1`（134 B，`static_assert`）保持不变。另外新增 blob `rtk/mqtt_id`（32 B：clientId[16] + user[16]），只有身份字段变化时才写入。缺失、长度不符或校验失败时视为两项为空（回落 SN）。新固件降级到旧固件时，旧固件忽略 `mqtt_id`，自动回到 SN。同一次组写需要写两条记录时，任一失败都返回 `kIoError` 并且不发布 `mqttConfig`。实现时说明重启后以 NVS 实际内容为准的部分写入行为，或改为单条 `mqtt_v2` 记录并兼容读取 `mqtt_v1`，两种方案择一并在报告中写明理由。
4. **连接**：`MqttClient.cpp:995` 改为 `clientId` 为空时用 SN、`user` 为空时用 SN。`start()` 的变更检测要覆盖这两项，身份变化后必须断开并用新身份重连。复用现有 mqttConfig 变更重连路径，不新增状态。
5. **0x33**（`main/modules/bt_link/BtLinkModule.cpp:490-560`）：
   - 查询：偏移 2–17 回有效 Client ID，18–33 回有效 Username（空值回 SN）；密码仍回全 0。86/89 B 布局不变。
   - 设置：两个字段全 0 表示不修改；非全 0 时取到首个 NUL 的文本，规则与 host/pass 相同：16 B 无 NUL 或校验失败时整帧回 `02 02`，不修改任何字段。值等于 SN 时写入空值。连同 enable/host/port/pass 经 `setNetGroup` 同一事务提交，`fields` 数组容量从 4 扩到 6。
   - 恢复默认：App 写入 SN 本身即恢复回落（等价于空值）。
6. **Web**：`main/web/app/src/schema/settings.ts`、`main/web/app/src/pages/network.ts:74` 附近新增两个文本框，提示“留空则使用设备 SN”；旧页面 `main/web/ui/app.js` 同步或注明不支持；`tools/web_mock/web_mock.py`、Web 单测同步更新。`docs/web/ws-protocol.md` §N3a 字段表补充这两个键。
7. **控制台**：沿用通用 `set mqtt.client_id` / `set mqtt.user`，`mqtt status` 增加 `client_id=` `user=` 两项（打印有效值并标注 `(sn)` 回落），不打印密码。

## 4. 约束

- 不修改 `docs/frozen.sha256` 清单内文件；无堆分配；静态 DRAM 增量在报告中列出，目标 ≤ 160 B（Config 每份副本 +32 B）。
- 不改 MQTT 状态机转移、退避和 AT 顺序；默认配置（两项为空）下的 AT 交互与现在逐字节一致。
- 日志不打印密码；Client ID 和 Username 可以打印。

## 5. 文档同步

- `docs/reports/NAV-APP-requests.md` APP-06：改为“Client_ID / Username 可编辑，与 0x33 字段同长（≤15 B），留空或填 SN 表示使用 SN；平台需保证一机一号”。
- `docs/tasks/N3c-nav-iot-mqtt.md` §2.1 表格偏移 2–17、18–33 改为指向本卡。
- `docs/protocol/mqtt_fence_protocol.md:24`、`:38`：身份规则改为“默认 SN，可配置平台账号”，ACL 增加按账号逐条绑定 `p2/<SN>/#` 的示例，保留 `%u` 模板作为默认方式。
- `docs/handoff/wp-fence-srv/MQTT-API-REFERENCE.md:11`、`PLATFORM-GUIDE.md:7`、`GAPS-AND-TODO.md:26`，`docs/handoff/sw-2026-12-04/P2-software-handoff-V3.1.0.md:41`、`:108`、`:467`：同步身份规则和 `conn:5` 排障提示（“用户名为配置值，空值时为 SN”）。
- 未跟踪的 `docs/reports/P2-handoff-v311.md` 和 `builds/P2-软件对接手册-V3.1.1-OTA.pdf` 中“SN 同时作为 Client ID 和 Username”的说明，由文档负责人在下一版手册中修订，本卡不直接改动。

## 6. 验收

- **主机单测**（`test/cellular/TestMqtt.cpp`、`test/settings/TestSettingsService.cpp`、0x33 用例）：
  - 两项为空：`AT+QMTCONN=2,"P2-001","P2-001",""` 与现有用例逐字节一致。
  - 自定义：`AT+QMTCONN=2,"metro-unit-001","subway1","…"`，订阅仍为 `p2/P2-001/req` 和 `v1/devices/P2-001`，LWT 仍为 `p2/P2-001/online`。
  - 只改身份字段也会触发重连。
  - 15 B 接受；16 B、空格、`"` `\` `;` `,` 拒绝；三项都取上限时命令 ≤128 B。
  - 0x33：全 0 不修改；写入后回读一致；写入 SN 后存储为空；空值查询回 SN；非法字段整帧回 `02 02` 且无部分写入；密码回读全 0。
  - NVS：无 `mqtt_id`、长度错误、内容非法时都回落 SN；`mqtt_v1` 读取不受影响。
  - 常规与 ASan/UBSan 全部通过。
- `idf.py build` 0 warning；`sha256sum -c docs/frozen.sha256` 通过。
- **HIL**（测试 VPS mosquitto 2.0.18，仅测试用途，可直接增删测试账号；按惯例推 `hil/n3d` 分支，HIL 通过后再合入 main）：
  1. 不填两项（升级前的 NVS）：照常上线，S0 一致性 12/12。
  2. 在 VPS 新建账号 `subway1`，ACL 为 `user subway1` + `topic readwrite p2/<真机SN>/#` + 旧 `v1/devices/<SN>`、`v1/devices/me/telemetry`；App 经 0x33 写入 `metro-unit-001` / `subway1` / 密码：上线，平台能收到 online/evt，fence list/get/patch 正常。
  3. 密码错误：`last_error=conn:4` 或 `conn:5`，进入退避。
  4. 账号 ACL 绑定到其他 SN：`last_step=sub`，显示 subscription QoS rejected，不会假在线。
  5. 模拟器用同一个 Client ID 连接：设备被踢后重连，记录互踢现象，作为“平台必须保证唯一”的证据。
  6. App 写回 SN 或 Web 清空：恢复为 SN 身份上线。
  7. 断电重启后配置保留，0x33 回读一致；旧固件降级后自动使用 SN。
- 交付报告 `docs/reports/N3d-mqtt-identity.md`（含 Flash/DRAM 增量、HIL 记录），并更新 `docs/PROGRESS.md`。
