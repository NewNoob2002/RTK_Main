# N3d MQTT 设备身份只读复审报告

> 以下记录针对复审时的 `7ca9b41`。本轮修复将身份合并到单条 166 B 的 `rtk/mqtt_v1`，取消独立的 `rtk/mqtt_id`。测试设备升级前须擦除工厂配置以外的配置分区。处理结果见 [N3d 实现报告](N3d-mqtt-identity.md#复审修复与复验)。

- **结论（Verdict）**：**Request changes**（1 high, 0 medium, 3 low, 1 nit）
- **复审范围**：工作树 `/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-n3d`，分支 `hil/n3d`，`git diff 35f9a4d..HEAD`（3 个提交：`1b47688`、`1733287`、`7ca9b41`，32 文件，+501 / -63）。按只读要求未改动代码、未编译烧录/联网/提交，实测执行了 `sha256sum -c docs/frozen.sha256`、`git diff` 与嵌入式 `index.html.gz` 内容校验。

---

## 发现列表（按严重级排序）

### High

1. **16 字节 SN 设备经 Nav 0x33 查询后原样回写会被整帧拒收（`02 02`），导致无法通过 App 保存任何 MQTT 设置**（`high`，已对照源码核实）
   - **位置**：`RTK_main/main/modules/bt_link/BtLinkModule.cpp:501-502`、`540-555`（以及文档 `RTK_main/docs/reports/NAV-APP-requests.md:22`、`RTK_main/docs/handoff/sw-2026-12-04/P2-software-handoff-V3.1.0.md:71`）
   - **具体失败场景**：
     1. 设备 SN 合法上限为 16 B（`NVS_STORE_SN_MAX == 16U`、`settings::kMaxSnBytes == 16U`、`core::kPhoneSnBytes == 16U`、`mqtt::kMaxSnBytes == 16U`），例如 `1234567890123456`；设备 MQTT 身份为默认（空，回落 SN）。
     2. 用户打开 Nav App（2.0.0）物联网平台页，App 发起 0x33 查询；`onReadThingsboard`（`BtLinkModule.cpp:501-502`）调用 `writer.fixedStr(mqtt::identityOrSn(..., sn.data()), 16)`，将 16 字节 SN **无结尾 NUL** 写入偏移 `2–17` 和 `18–33`（对比 line 504 对超长 `host` 主动清零以保证可回写，身份字段未做对应处理）。
     3. 用户仅修改开关、Broker 地址、端口或密码，未修改 Client ID / Username 并点击保存。按 `NAV-APP-requests.md:22` 约定（“未编辑的身份字段可按原值或全零回写”），App 将查询读到的 16 B SN 原样回写至偏移 `2–17` 和 `18–33`。
     4. `onSetThingsboard`（`BtLinkModule.cpp:550-553`）调用 `phoneFieldText(bytes)` 得到 `value.size() == 16 == bytes.size()`，命中 `if (value.empty() || value.size() == bytes.size()) return false;`，整帧回复 `02 02`。
     5. 相较 N3c（忽略偏移 `2–33`），这是对 16 B SN 设备的明确功能回归：App 无法保存任何 MQTT 字段（不仅是无法恢复默认），且直接违背 `NAV-APP-requests.md:22` 的原值回写契约。
   - **建议修复**：
     在 `BtLinkModule::onSetThingsboard` 中读取本机 SN（`const auto sn = context.data.settingsSn.read();`），对 `settings::kMqttClientId` 和 `settings::kMqttUser`，若 `value.size() == bytes.size()` 且 `value == std::string_view{sn.data(), strnlen(sn.data(), sn.size())}`，将其映射为 `""` 加入 `fields`（而非返回 `false`）；其余任意非 SN 的 16 B 无 NUL 字符串仍按非法整帧拒收 `02 02`。示例：
     ```cpp
     const auto sn = context.data.settingsSn.read();
     const std::string_view snView{sn.data(), strnlen(sn.data(), sn.size())};
     // ...
     const auto value = phoneFieldText(bytes);
     const bool isIdentity = (key == settings::kMqttClientId || key == settings::kMqttUser);
     if (value.empty()) {
         return false;
     }
     if (value.size() == bytes.size()) {
         if (!isIdentity || value != snView) {
             return false;
         }
         fields[count++] = {key, {}};
         continue;
     }
     fields[count++] = {key, value};
     ```
     同步补充 `MainHostCheck.cpp::phoneMqttConfig` 的 16 B SN 查询-回写与恢复默认回归用例，并更新 `NAV-APP-requests.md` / `P2-software-handoff-V3.1.0.md` 说明。

---

### Low

2. **`MqttSettings` 两笔 NVS 写入第二笔失败时无回滚，重启前运行态与 NVS 持久态持续分叉**（`low`，已对照源码核实）
   - **位置**：`RTK_main/main/modules/storage/MqttSettings.cpp:201-212`
   - **具体失败场景**：
     1. 现有配置 `port=1883, user="u1"`（NVS 与 RAM 一致）。用户经 0x33 同一次组写修改 `port=8883` 和 `user="u2"`。
     2. `save(cfg)`（写既有键 `mqtt_v1`）成功提交，随后 `store::writeBlob(kIdentityKey, ...)`（首次创建新键 `mqtt_id`）因 NVS 空间不足（`ESP_ERR_NVS_NOT_ENOUGH_SPACE`）或闪存写错失败；函数返回 `kIoError` 且不发布 `data.mqttConfig`。
     3. 此时 NVS 已落盘 `port=8883`，但 RAM 仍为 `port=1883`。若用户在重启前再经 Web/控制台仅修改 `mqtt.user`（`patch.mask & kLegacyMask == 0`），该次写入成功发布 `port=1883, user="u2"`，导致运行态与 Web/0x33 回读均显示 `1883`，断电重启后又突然切回 `8883`。
     4. 注：任务卡 §3.3 明确允许保留双记录并说明部分写入语义，因此本项为低严重级。
   - **建议修复**：
     在 `setMqttGroupCmd` 合并补丁前保留旧快照 `const auto prev = cfg;`；当 `(patch.mask & kLegacyMask) != 0U` 且第二笔 `writeBlob(kIdentityKey, ...)` 失败时，尝试尽力回滚 `static_cast<void>(save(prev));`，减少非掉电场景（如 NVS 满槽）下的 RAM/NVS 分叉窗口。

3. **主测试套件遗漏多个高价值回归点（16 B SN、MQTT `kBadConfig`/退避态身份变更、NVS 启动归一化、Web `config` 帧满长预算）**（`low`，已对照源码核实）
   - **位置**：
     - `RTK_main/tools/main_host_check/MainHostCheck.cpp:4421`、`5011-5073`
     - `RTK_main/test/cellular/TestMqtt.cpp:181-227`
     - `RTK_main/tools/main_host_check/WebServerCheck.cpp:605-652`
   - **具体失败场景**：
     1. `phoneMqttConfig` 仅使用 6 B SN（`NAV123`），未覆盖 16 B SN 查询-回写边界，直接漏掉了问题 1。
     2. `TestMqtt.cpp` 未测试 `validIdentity` 拒绝非法字符（`,`、`"`、`\`、`;`、空格、缺 NUL）触发 `kBadConfig(-102)` 并遵循指数退避（而非循环抖动）、未测试在 `State::kBackoff`（如 `conn:5` 后）修改身份立即清退避重连、也未测试两项均回落 16 B SN + 63 B 密码的真实最长命令（含 CR 共 117 B；现有 `testConnectIdentityMax` 仅测 15+15+63 = 115 B）。
     3. `mqttPersistence` 未测试 NVS `mqtt_id` 含显式 SN 时重启 `loadIdentity` 自动归一化为空，也未测试 `clientId` 损坏或“首个 NUL 后跟非零填充字节且末字节为 NUL”的损坏模式（如 `invalid[8] = '\0', invalid[10] = 'X', invalid[15] = '\0'`）。
     4. `WebServerCheck.cpp::testCellularFrames` 的 mock getter 全返空串（line 609），未断言 `mqtt.client_id`/`mqtt.user` 出现在 `caps` 与 `config` 帧，也未断言所有蜂窝字符串取满长时 `buildConfigFrame` 不超过 `web::kMaxJsonBytes(1024)`。
   - **建议修复**：
     在以上 3 个测试文件补齐对应边界断言，防止后续新增设置键或修改解析逻辑时静默回归。

4. **运行期修改 `factory.sn` 时未重归一化内存中的 `mqttConfig` 身份**（`low`，已对照源码核实）
   - **位置**：`RTK_main/main/modules/storage/StorageModule.cpp:651-687`（`saveSn`）
   - **具体失败场景**：
     设备原 SN 为 `OLD-SN`，已保存 `mqtt.client_id="NEW-SN"`；工厂解锁后经 `factory.sn` 或 `phone.sn_pn` 将 SN 改为 `NEW-SN` 且未立即重启。`saveSn` 仅调用 `publishSettingsSn()`，未重归一化 `data.mqttConfig`，因此重启前 `config get mqtt.client_id` / Web `config` 仍返回 `"NEW-SN"` 而非 `""`，`mqtt status` 也不显示 `(sn)`（CONNECT 有效身份仍为 `"NEW-SN"`，重启后 `loadIdentity` 会归一化为空）。
   - **建议修复**：
     若希望运行期视图严格一致，可在 `saveSn` 成功后（或下次 `setMqttGroupCmd`）检查并归一化内存中等于新 SN 的 `mqttConfig.clientId`/`user`（重启后再由 `loadIdentity` 兜底）；工厂写 SN 通常随后重启，可按需决定是否调整。

---

### Nits

- **`RTK_main/main/modules/net/MqttClient.cpp:22`**：`static_assert` 注释写明了 16 B SN + 63 B pass + CR（`28 - 6 + 32 + 63 = 117 <= 128`），隐式依赖 `kIdentityBytes - 1U <= kMaxSnBytes`；可加一条 `static_assert(kIdentityBytes - 1U <= kMaxSnBytes);` 锁死该前提，防止未来放大 `kIdentityBytes` 时断言失效。

---

## 6 项重点核查结论（均已对照源码核实）

1. **MQTT CONNECT（`MqttClient.cpp`、`MqttClient.hpp`、`MqttProto.hpp`、`NetModule.cpp`）** — **通过（测试可补强）**：
   - `identityOrSn`（`MqttProto.hpp:35-38`）在字段首字节为 `'\0'` 时回落 `clientSn_.data()`；LWT（`p2/%s/online`）、订阅（`v1/devices/%s`、`p2/%s/req`）、事件/应答主题与遥测 JSON `client_id` 均仍使用 `sn`，符合需求。
   - `validIdentity`（`MqttClient.cpp:241-245`）要求末字节 `'\0'`、可见 ASCII `0x21–0x7E` 且排除 `"` `\` `;` `,`，与注册表一致。
   - 命令长度核算：`AT+QMTCONN=2,"%s","%s","%s"` 固定 21 B；自定义满长（15+15+63）= 114 B + `\r` = 115 B；双回落 16 B SN + 63 B 密码 = 116 B + `\r` = 117 B，均严格满足 `AtEngine::submit` 的 `cmd.text.size() < 128`（`AtEngine.cpp:67`）。
   - 重连与 `kBadConfig` 循环核查：生产路径 `NetModule::pollMqtt`（`NetModule.cpp:1091-1101`）监听 `mqttConfig` revision，经 1 s 去抖调用 `reconnect()`；`Client::poll`（`MqttClient.cpp:463-466`）在 `enabled_` 为真且 `in.sn` / `clientId` / `user` 任一变化时亦触发 `reconnect()`，涵盖在线、建链中及 `kBackoff`（如 `conn:5` 后 `enabled_` 保持 true）。`start()` 校验失败时在设置 `enabled_ = true` 之前即记录 `kBadConfig` 并进入 `backoff(now)`，因此 `enabled_` 为 `false`，后续轮询不会重复触发 `reconnect()`，无 `kBadConfig` 死循环。

2. **NVS 存储（`MqttSettings.cpp`、`StorageModule.cpp`、`StoreKeys.cpp`、`NvsStore.c`）** — **基本通过（见 Low #2、#4）**：
   - `rtk/mqtt_v1`（134 B）布局和读校验保持不变；新增 `rtk/mqtt_id`（32 B，无 padding，`std::bit_cast` 安全），属于 `NVS_STORE_NS("rtk")`，恢复出厂 `nvs_store_erase_user()` 会一并清除，`store::writeBlob` 自带 `WriteGuard`。
   - `loadMqttConfig()` 在 `loadSn()` 之后运行，独立加载 `mqtt_v1` 与 `mqtt_id`；`mqtt_id` 缺失、长度不符、缺 NUL、首 NUL 后存在非零填充或含非法字符时两项共同回落 SN，不影响 `mqtt_v1`。
   - 仅改身份不写 `mqtt_v1`（`kLegacyMask = 0x3FU | kMqttCaCustomPatch`），归一化身份未变时不写 `mqtt_id`（`identity != previous`）。

3. **Nav 0x33 读写（`BtLinkModule.cpp`、`Bytes.cpp`）** — **不通过（见 High #1）**：
   - 偏移 `2–17` / `18–33`、86/89 B 查询、86/88/89 B 写入、密码回全零、全零字段保留原值、首字节 0 且尾非零拒收、`fields` 容量扩至 6 均核实正确。
   - **阻塞点**：16 B SN 在 0x33 查询时写入 16 个非零字节，App 原样回写时被 `BtLinkModule.cpp:551` 的 `value.size() == bytes.size()` 整帧拒绝（High #1）。

4. **设置注册表与后端（`MqttKeys.hpp`、`Registry.cpp`、`Service.cpp`、`SettingsBackend.cpp`、`NetDef.hpp`、`ConfigCmds.cpp`）** — **通过**：
   - `MqttKeys.hpp` 在冻结 `Types.hpp` 之外定义 `KeyId(41)`/`KeyId(42)`（底层类型 `uint8_t`，合法且与 `kKeyIdGnssCutoff=21` 风格一致），`kRegistry` 扩至 42 项，`keyAt` 线性回落可正确命中。
   - `Service::set` 与 `Service::setNetGroup`（`Service.cpp:95-98, 215-239`）通过 `id >= KeyId::kMqttEnable` 与 `Owner::kNet` 接受新键单写及 MQTT 组写，并禁止与 APN/NTRIP 混组。
   - `MqttPatch::mask` 扩为 `uint16_t`（bit 0–5 原键、bit 6 `kMqttClientIdPatch`、bit 7 `kMqttUserPatch`、bit 8 `kMqttCaCustomPatch`，`stageMqtt` 含 `static_assert` 校验无冲突）；`getMqttSetting` 返回长度 ≤ 15 B 落入 `Value::text[32]` 安全。
   - 权限 `access::kStandardAll`（0x0F：console/web/phone/internal，排除 `Caller::kMqtt`）与 `mqtt.enable`/`host`/`port`/`pass` 一致，防止远程 MQTT 通道篡改自身认证身份，合适。

5. **Web / Schema / Mock / 文档与冻结校验** — **基本通过（16 B SN 文档需随 High #1 同步）**：
   - `schema/settings.ts`、`pages/network.ts`、`en-b.ts`、`zh-b.ts`、`web_mock.py`、`ws-protocol.md` 的长度（≤15 B）、字符集（`0x21–0x7E` 排除 `"` `\` `;` `,`）、留空提示与 SN 归一化规则完全一致。
   - 核实嵌入资源 `main/web/ui/app.js` 与 `main/web/ui/index.html.gz` 均已包含 `mqtt.client_id`、`mqtt.user` 及中英文提示文案。
   - 核实 `WebLogic.cpp` 帧预算：`buildCellularCapsFrame` 679 B、`buildConfigFrame` 即使全部文本字段取满长并叠加转义仍 ≤ 940 B < `web::kMaxJsonBytes(1024)`。
   - 实测 `cd RTK_main && sha256sum -c docs/frozen.sha256` 全部 168/168 通过，`Types.hpp`、`mqtt_fence_protocol.md` 等冻结文件未被改动。

6. **测试覆盖** — **基本充分，存在明确回归盲区（见 Low #3）**。

FINISHED
