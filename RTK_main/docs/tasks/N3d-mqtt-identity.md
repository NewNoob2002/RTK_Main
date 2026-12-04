# 任务卡 N3d — MQTT Client ID / Username 可配置（空值回落 SN，APP-06 修订）

- **日期**：2026-12-04
- **上游**：N3a MQTT 链路、N3c 第一部分（0x33 接通 `mqtt.*`，合入 `67a519e`）、NW2 失败诊断、`docs/reports/NAV-APP-requests.md` APP-06。
- **状态**：已实施，待 HIL。用户确认长度与 Nav App 0x33 报文字段一致，测试 VPS 仅用于单独测试。

## 1. 背景与决定

- 现状：`AT+QMTCONN=2,"<SN>","<SN>","<pass>"`（`main/modules/net/MqttClient.cpp:995`），Client ID 和 Username 固定为 SN，只有密码可配。0x33 查询时偏移 2–17、18–33 回 SN，设置时忽略（N3c）。
- 需求：broker 账号由平台签发，平台为每台设备分配 Client ID、Username、Password，设备保存这三项并用于 CONNECT。
- 决定：三项都可配置。**Client ID 或 Username 为空时回落到 SN**，继续支持默认身份和 `p2/%u/#` 模板 ACL。
- 不变：业务主题 `p2/<SN>/…`、LWT `p2/<SN>/online`、旧主题 `v1/devices/<SN>`、遥测 JSON 中的 `client_id`（自报 SN，`MqttProto.cpp:139`）仍然全部用 SN，与 MQTT Client ID 无关。
- 平台约束（写入对接文档，设备无法检查）：Client ID 在同一 broker 内必须唯一，否则多台设备会互相踢下线；一个 Username 只绑定一个 SN 的 `p2/<SN>/#`，禁止多台设备共用账号。共用账号会破坏跨 SN 隔离。

## 2. 字段规则

| 项 | 设置键 | 长度 | 字符集 | 访问 |
| --- | --- | --- | --- | --- |
| Client ID | `mqtt.client_id`（新增） | 0–15 B（0x33 字段 16 B，含结尾 NUL） | 可打印 ASCII 0x21–0x7E，禁止 `"` `\` `;` `,` | `access::kStandardAll`（手机、Web、控制台均可写） |
| Username | `mqtt.user`（新增） | 0–15 B | 同上 | 同上 |
| Password | `mqtt.pass`（已有） | 不变（注册表 ≤63 B；0x33 只能写 ≤15 B） | 不变 | 不变，只写不读 |

- 三个入口（0x33、Web、控制台）的自定义身份上限均为 15 B。0x33 的 16 B 身份字段逐字节等于本机 SN 时视为使用 SN。
- 命令长度：两个 15 B 自定义身份加 63 B 密码时，CONNECT 含 `\r` 为 115 B。两项回落到 16 B SN 时为 117 B，均在 `AtEngine::kCmdBytes = 128` 以内。
- 空值表示使用 SN。设置的值等于本机 SN 时归一化为空存储，避免 App“读回再写入”把 SN 写死。

## 3. 改动

1. **设置注册表**：`components/settings/include/settings/Types.hpp` 新增 `KeyId::kMqttClientId`、`kMqttUser`；`components/settings/src/Registry.cpp:1031` 附近按第 2 节注册 `kText`、`Owner::kNet`、`PersistKind::kNvs`；字符校验加在 `Registry.cpp:1131` 附近，与 `kMqttPass` 并列。
2. **配置结构**：`mqtt::Config`（`main/modules/net/MqttProto.hpp:23`）新增 `std::array<char, 16U> clientId{}`、`user{}`；`SettingsBackend` 的 patch mask 新增两位（`main/app/SettingsBackend.cpp:352`、`:640` 附近与 `kMqttPass` 同样处理），`StorageModule::setMqttGroupCmd` 合并。
3. **NVS**：`rtk/mqtt_v1` 末尾追加 `clientId[16]` 和 `user[16]`，完整记录共 166 B。任一字段变化时一次提交完整记录，写入失败返回 `kIoError`，运行态快照保持原值。只接受 166 B 记录，长度不符时使用整组默认配置。合法记录中如有任一身份字段非法，两项均回落 SN。**升级前需擦除测试设备上工厂配置以外的配置分区，保留工厂配置。**
4. **连接**：`MqttClient.cpp:995` 改为 `clientId` 为空时用 SN、`user` 为空时用 SN。`start()` 的变更检测要覆盖这两项，身份变化后必须断开并用新身份重连。复用现有 mqttConfig 变更重连路径，不新增状态。
5. **0x33**（`main/modules/bt_link/BtLinkModule.cpp:490-560`）：
   - 查询：偏移 2–17 回有效 Client ID，18–33 回有效 Username（空值回 SN）；密码仍回全 0。86/89 B 布局不变。
   - 设置：两个身份字段全 0 表示保留现值。自定义文本取到首个 NUL。16 B 无 NUL 的身份字段逐字节等于本机 SN 时视为使用 SN，提交空值。其他满 16 B 无 NUL 的身份值或校验失败的字段使整帧返回 `02 02`，整组均不生效。身份连同 enable/host/port/pass 经 `setNetGroup` 一次提交。
   - 恢复默认：App 写入 SN 本身即恢复回落（等价于空值）。
6. **Web**：`main/web/app/src/schema/settings.ts`、`main/web/app/src/pages/network.ts:74` 附近新增两个文本框，提示“留空则使用设备 SN”；旧页面 `main/web/ui/app.js` 同步或注明不支持；`tools/web_mock/web_mock.py`、Web 单测同步更新。`docs/web/ws-protocol.md` §N3a 字段表补充这两个键。
7. **控制台**：沿用通用 `set mqtt.client_id` / `set mqtt.user`，`mqtt status` 增加 `client_id=` `user=` 两项（打印有效值并标注 `(sn)` 回落），不打印密码。

## 4. 约束

- 不修改 `docs/frozen.sha256` 清单内文件；无堆分配；静态 DRAM 增量在报告中列出，目标 ≤ 160 B（Config 每份副本 +32 B）。
- 不改 MQTT 状态机转移、退避和 AT 顺序；默认配置（两项为空）下的 AT 交互与现在逐字节一致。
- 日志不打印密码；Client ID 和 Username 可以打印。

## 5. 文档同步

- `docs/reports/NAV-APP-requests.md` APP-06：Client ID 和 Username 自定义值各 ≤15 B，App 写回本机 SN 可恢复默认，含 SN 占满 16 B 字段的情形。平台需保证一机一号。
- `docs/tasks/N3c-nav-iot-mqtt.md` §2.1 表格偏移 2–17、18–33 改为指向本卡。
- `docs/protocol/mqtt_fence_protocol.md:24`、`:38`：身份规则改为“默认 SN，可配置平台账号”，ACL 增加按账号逐条绑定 `p2/<SN>/#` 的示例，保留 `%u` 模板作为默认方式。
- `docs/handoff/wp-fence-srv/MQTT-API-REFERENCE.md:11`、`PLATFORM-GUIDE.md:7`、`GAPS-AND-TODO.md:26`，`docs/handoff/sw-2026-12-04/P2-software-handoff-V3.1.0.md:41`、`:108`、`:467`：同步身份规则和 `conn:5` 排障提示（“用户名为配置值，空值时为 SN”）。
- 未跟踪的 `docs/reports/P2-handoff-v311.md` 和 `builds/P2-软件对接手册-V3.1.1-OTA.pdf` 中“SN 同时作为 Client ID 和 Username”的说明，由文档负责人在下一版手册中修订，本卡不直接改动。

## 6. 验收

- **主机单测**（`test/cellular/TestMqtt.cpp`、`test/settings/TestSettingsService.cpp`、0x33 用例）：
  - 两项为空：`AT+QMTCONN=2,"P2-001","P2-001",""` 与现有用例逐字节一致。
  - 自定义：`AT+QMTCONN=2,"metro-unit-001","subway1","…"`，订阅仍为 `p2/P2-001/req` 和 `v1/devices/P2-001`，LWT 仍为 `p2/P2-001/online`。
  - 只改身份字段也会触发重连。
  - 自定义身份接受 15 B，拒绝满 16 B 及空格、`"` `\` `;` `,`。双 16 B SN 加 63 B 密码的 CONNECT 含 `\r` 为 117 B。
  - 0x33：全 0 保留现值，写入后回读一致，16 B 查询 SN 可以原样写回或恢复默认。非法字段整帧回 `02 02`，只改密码时保留身份，密码回读全 0。
  - NVS：166 B 记录往返、长度不符时使用整组默认值。注入写入失败后验证运行态版本与 NVS 记录保持原值。
  - 常规与 ASan/UBSan 全部通过。
- `idf.py build` 0 warning；`sha256sum -c docs/frozen.sha256` 通过。
- **HIL**（测试 VPS mosquitto 2.0.18，仅测试用途，可直接增删测试账号；按惯例推 `hil/n3d` 分支，HIL 通过后再合入 main）：
  1. 升级前擦除工厂配置以外的配置分区。重新配置 broker，两项身份留空，验证使用 SN 上线及 S0 一致性 12/12。
  2. 在 VPS 新建账号 `subway1`，ACL 为 `user subway1` + `topic readwrite p2/<真机SN>/#` + 旧 `v1/devices/<SN>`、`v1/devices/me/telemetry`；App 经 0x33 写入 `metro-unit-001` / `subway1` / 密码：上线，平台能收到 online/evt，fence list/get/patch 正常。
  3. 密码错误：`last_error=conn:4` 或 `conn:5`，进入退避。
  4. 账号 ACL 绑定到其他 SN：`last_step=sub`，显示 subscription QoS rejected，不会假在线。
  5. 模拟器用同一个 Client ID 连接：设备被踢后重连，记录互踢现象，作为“平台必须保证唯一”的证据。
  6. App 写回 SN 或 Web 清空：恢复为 SN 身份上线。
  7. 断电重启后配置保留，0x33 回读一致。
- 交付报告 `docs/reports/N3d-mqtt-identity.md`（含 Flash/DRAM 增量、HIL 记录），并更新 `docs/PROGRESS.md`。
