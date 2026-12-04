# N3d MQTT 设备身份二轮只读复审报告（`5936e39`）

- **结论（Verdict）**：**Approve**（0 critical, 0 high, 0 medium, 0 low, 1 nit）
- **复审范围**：工作树 `/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-n3d`，分支 `hil/n3d`，提交 `5936e39`（对比 `7ca9b41`，12 文件 +334 / -150），并核对全分支 `35f9a4d..5936e39` 文档一致性。按只读要求未改动任何代码、未提交、未烧录或连接串口/VPS；实测执行了 `sha256sum -c docs/frozen.sha256`、`clang-format --style=file --dry-run --Werror`，以及工作树内已有最新主机构建产物的 `ctest`（`n3d-cellular`、`n3d-main_host_check`）。

---

## 发现列表（按严重级排序）

### Critical / High / Medium / Low

无发现。上一轮 [N3d-neon-review.md](N3d-neon-review.md) 中的 High #1（16 B SN 经 0x33 原样回写被拒）、Low #2（双记录第二笔失败分叉）、Low #3（核心回归测试缺口）及 Nit（`static_assert` 约束）均已妥善修复；Low #4（运行期改 `factory.sn` 暂不重归一化内存快照）已明确记录沿用既有行为，可接受。

### Nits

1. **复审修复说明中“旧 SN / 新 SN”笔误**（`RTK_main/docs/reports/N3d-mqtt-identity.md:61`，已核实）
   - **场景**：第 61 行写“已存且等于旧 SN 的非空身份继续按显式配置使用”。由于写入等于旧 SN 的身份在保存时已被归一化为空，不会以非空形式落盘；实际未在运行期重归一化的是修改 `factory.sn` 前已保存且恰好等于**新 SN** 的非空身份（重启后归一化为空）。
   - **建议**：后续顺手编辑报告时将“等于旧 SN”改为“等于新 SN”即可，不影响功能与契约，无需为此阻塞合入。

---

## 4 项检查点逐项核查结论

1. **Nav 0x33（`RTK_main/main/modules/bt_link/BtLinkModule.cpp:540-566` `onSetThingsboard`）— PASS**
   - 读取本机 SN `sn = context.data.settingsSn.read()`，构造 `snText{sn.data(), strnlen(sn.data(), sn.size())}`。
   - 全 0 字段经 `std::ranges::all_of(bytes, == 0U)` 跳过，保留原值；首字节 0 且后有非零字节时 `value.empty()` 为真，返回 `false`（整帧 `02 02`）。
   - `value.size() == bytes.size()` 时仅当 `key` 为 `kMqttClientId` 或 `kMqttUser` 且 `value == snText` 才映射为空串 `{}`（恢复/保持 SN 回落）；任何其他 16 B 无 NUL 身份值（含与 16 B SN 相差 1 B 或 SN 短于 16 B 时的满长值）以及 32 B `host`、16 B `pass`（即使 `pass == snText`）均返回 `false`。
   - 短于 16 B 的 NUL 结尾身份（含短 SN）沿用原路径经 `setNetGroup` 校验并在 `setMqttGroupCmd` 归一化。

2. **NVS 单记录存储与 `mqtt::Config::operator==`（`RTK_main/main/modules/storage/MqttSettings.cpp`、`RTK_main/main/modules/net/MqttProto.hpp:26-39`）— PASS**
   - `MqttRecord` 合并为单条 166 B `rtk/mqtt_v1`（`host[64] + pass[64] + port[2] + interval[2] + flags + enable + clientId[16] + user[16]`，`static_assert(sizeof(MqttRecord) == 166U)`），成员均为 1 B 对齐、无填充字节，`std::bit_cast` 安全；独立键 `mqtt_id` 已在代码与测试中完全移除。
   - `loadRecord` 仅接受 `used == 166U`，旧 134 B 或任意错长均回落整组默认配置（符合升级前擦除用户配置分区的有意设计）；合法 166 B 记录中任一身份字段含非法字符、缺 NUL 或首个 NUL 后含非零填充时，保留基础字段并将两项身份同时回落 SN；合法且等于 SN 的身份启动时归一化为空。
   - `setMqttGroupCmd`（`:145-181`）在 `cfg != previous` 时仅调用一次 `save(cfg)`，失败时设置 `fw::Result::kIoError` 并提前返回，不调用 `data.mqttConfig.write(cfg)`（快照内容与 revision 均不变）；`cfg == previous` 时跳过 NVS 写入避免无效擦写。
   - `mqtt::Config::operator==`（`MqttProto.hpp:38`）为 C++20 `= default`，按声明顺序逐成员比较全部 9 个字段（`host`、`pass`、`clientId`、`user`、`port`、`interval`、`tls`、`enable`、`caCustom`），不比较结构体末尾 1 B 对齐填充（`sizeof(Config) == 168`），且不影响 `fw::Slot` 所需的 trivially copyable 约束。所有生产写入路径（默认构造、`stageMqtt` 值初始化、`loadRecord` 零填充校验）均保持字符数组尾零干净，且 `setNetGroup` 各调用方无重复键，数组逐字节比较无误判风险。

3. **测试覆盖（`RTK_main/test/cellular/TestMqtt.cpp`、`RTK_main/tools/main_host_check/MainHostCheck.cpp`、`WebServerCheck.cpp`）— PASS**
   - `TestMqtt.cpp`：`testConnectIdentityMax` 覆盖自定义满长（115 B）与双 16 B SN + 63 B 密码（117 B，含 16 B SN 遗嘱主题）；`testConnectIdentityDuringBackoff` 覆盖 `conn:5` 进入 `State::kBackoff`（1000 ms）后修改两项身份立即切回 `State::kConnecting` 并以新身份建链。另在 `MqttClient.cpp:22` 补齐 `static_assert(kIdentityBytes - 1U <= kMaxSnBytes)`。
   - `MainHostCheck.cpp::phoneMqttConfig`：改用 16 B `kSn`，覆盖 16 B SN 查询、全零保留身份仅改密码、两个身份字段各自满长且与 SN 差 1 B 整帧拒收、非法字符拒收、16 B SN 恢复默认与 89 B/86 B 原样回写、首字节 0 尾非零拒收、32 B host / 16 B pass 满长拒收（已修正基于 15 B 密码 `passwordOnly` 构造真实 16 B 无 NUL 密码）及 `mqtt_v1` 写入失败回 `02 02`。
   - `MainHostCheck.cpp::mqttPersistence`：覆盖 166 B 往返、仅改身份写 `mqtt_v1`、配置不变跳过 NVS（在注入失败下仍返回 `kOk`）、合并改端口与身份时注入失败返回 `kIoError` 且快照内容/revision/NVS 字节与重启回读均保持原值、NVS 显式 SN 重启归一化为空、非法长度（165 B）整组回默认，以及非法字符/缺 NUL/首个 NUL 后非零填充三种身份损坏模式。
   - `WebServerCheck.cpp`：补充校验 `mqtt.client_id` 与 `mqtt.user` 出现在 `caps` 与 `config` 帧。

4. **文档与代码一致性 — PASS**
   - `P2-software-handoff-V3.1.0.md:71`、`NAV-APP-requests.md:13,22`、`docs/tasks/N3d-mqtt-identity.md`、`docs/reports/N3d-mqtt-identity.md`、`docs/web/ws-protocol.md`、`docs/handoff/wp-fence-srv/*`、`docs/PROGRESS.md` 均已同步为单条 166 B `rtk/mqtt_v1`、升级前擦除非工厂配置分区、0x33 16 B 等于本机 SN 视为使用 SN（其余 16 B 无 NUL 拒收 `02 02`）以及 115 B / 117 B CONNECT 长度说明，与代码实现一致。

---

## 本轮只读实测核验记录

- `cd RTK_main && sha256sum -c docs/frozen.sha256`：PASS（168/168 `: OK`）。
- `clang-format --style=file --dry-run --Werror`（本提交全部 7 个改动 C++ 文件）：PASS（0 告警/错误）。
- 已有主机构建产物执行（核对二进制时间戳均晚于 `5936e39` 源码修改时间）：
  - `ctest --test-dir RTK_main/builds/n3d-cellular --output-on-failure`：PASS（6/6）；直跑 `test_mqtt` 输出 `20 Tests 0 Failures 0 Ignored`（含 `testConnectIdentity`、`testConnectIdentityMax`、`testConnectIdentityDuringBackoff`）。
  - `ctest --test-dir RTK_main/builds/n3d-main_host_check --output-on-failure`：PASS（246/246），其中 `phone_mqtt_config`、`mqtt_persistence`（concurrent/preempt 各 2 项）及 `web_server_check` 全通过。
- 未复跑项：ESP32 固件编译、ASan/UBSan、Web 构建/单测与真机 HIL 本轮未重新执行（沿用实现报告复验记录，真机 HIL 待主会话执行）。

FINISHED
