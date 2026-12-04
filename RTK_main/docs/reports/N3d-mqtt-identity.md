# N3d MQTT 设备身份实现报告

- 分支 `hil/n3d`，基线 `35f9a4d`，目标 ESP32，ESP-IDF v6.1。
- 初版测试记录位于 `builds/n3d-logs/`，本轮修复及复验见文末。HIL 由主会话执行。

## 实现与兼容

- 设置注册表增加 `mqtt.client_id` 与 `mqtt.user`。两项各允许 0–15 B，只接收可见 ASCII 0x21–0x7E，排除 `"`、`\`、`;` 和 `,`。手机、Web 和开发档控制台共用校验及组写。两项各自留空或写入本机 SN 时归一化为空配置，CONNECT 取有效值。
- `rtk/mqtt_v1` 为单条 166 B 记录，末尾追加 `clientId[16]` 和 `user[16]`。任一字段变化时一次提交全组。失败返回 `kIoError`，保留原运行态快照，0x33 应答失败。长度不符时整组恢复默认。合法记录中身份非法时，两项均回落 SN。
- MQTT CONNECT 使用有效身份。任一身份变化走既有断开重连路径。默认 AT 转录逐字节通过。LWT、业务主题、兼容主题以及遥测 `client_id` 继续使用 SN。两项自定义身份与密码都取上限时，CONNECT 含 CR 为 115 B。两项回落到 16 B SN 加 63 B 密码时为 117 B，AT 缓冲为 128 B。
- Nav 0x33 保持 86/89 B 查询和 86/88/89 B 写入兼容。查询回有效身份，密码回全零。全零身份字段保留现值，填 SN 恢复默认。16 B 身份字段即使无 NUL，只要逐字节等于本机 SN，即视为使用 SN。其他满 16 B 无 NUL 的身份值使整帧返回 `02 02`。
- Web 已重建并提交固件实际嵌入的 `main/web/ui` 资源。开发档沿用 `config set`，`mqtt status` 显示两个有效值并以 `(sn)` 标记回落。
- `settings/Types.hpp` 与 `docs/protocol/mqtt_fence_protocol.md` 均在冻结清单内。编号 41 和 42 以同类型常量补充在 `settings/MqttKeys.hpp`，沿用注册表的扩展编号结构。身份、ACL 与 `conn:5` 说明落在平台接口、平台指南、差距清单、软件交接文档及 Web/APP 文档。平台须保证 Client ID 在同一 broker 内唯一、一个 Username 只授权一个登记 SN。

## 初版验证

| 检查 | 结果与原文摘要 |
| --- | --- |
| 主机常规，`cmake --build` 与 `ctest --output-on-failure` | PASS，15 套 385/385。MQTT Unity 输出 `19 Tests 0 Failures 0 Ignored`，含 `testConnectIdentity:PASS` 与 `testConnectIdentityMax:PASS`。Nav 与 NVS 主机集成输出 `PASS phone_mqtt_config`、`PASS mqtt_persistence`，覆盖非法帧、全零保留、SN 归一化、故障注入和重启读取。 |
| 主机 ASan/UBSan，项目 sanitizer 编译参数及 `UBSAN_OPTIONS=halt_on_error=1` | PASS，15 套 385/385。沙箱内 LeakSanitizer 报 `LeakSanitizer does not work under ptrace`，经授权在本机重跑全部 sanitizer 用例通过，含泄漏检测。 |
| Web 构建、类型检查和 Vitest | PASS，`npm run build:ui`、`npm run typecheck`。Vitest 单测 `Tests 168 passed (168)`，经授权使用本机回环复测含 WebSocket 的全量 `Test Files 19 passed (19)`、`Tests 176 passed (176)`。缓存依赖归档与 lockfile 完整性一致，全程离线。 |
| Web mock `python3 -I tools/web_mock/web_mock.py --selftest` | PASS，`SELFTEST PASS: 39 scenarios and gzip index`，覆盖两个新键的长度域、写入读回、非法字符与 SN 归一化。 |
| 默认及 `CONFIG_RTK_TRACE_ENABLE=n` 的 `idf.py build` | PASS，均输出 `Project build complete`，项目门禁匹配的 `warning:` 计数均为 0，严格告警保持开启。全新配置阶段各输出 10 条 CMake 提示，基线同样出现，来源为 CMP0225 和既有组件 include 依赖告警。 |
| `sha256sum -c docs/frozen.sha256` | PASS，168/168 行 `: OK`。 |
| `clang-format --style=file --dry-run --Werror`、`git diff --check`、`doc_check.py --base 35f9a4d` | PASS，文档门禁输出 `改动函数 18 个，不合格 0 个`。 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/n3d-idf` | PASS，`放行 0 个堆符号`、`G7b PASS`。本改动使用定长缓冲以及既有 NVS 与启动期内存路径。 |

## 初版资源

使用相同 IDF 与默认 ESP32 配置，对基线和本任务分别做全量构建并读取 `idf.py size`。NetBlock 由两个 ELF 的类型信息测得。

| 指标 | 基线 | N3d | 增量 |
| --- | ---: | ---: | ---: |
| Flash Code | 1,188,300 B | 1,189,728 B | +1,428 B |
| Flash Data | 316,912 B | 317,152 B | +240 B |
| 静态 DRAM | 100,377 B | 100,441 B | +64 B |
| IRAM | 115,399 B | 115,399 B | 0 B |
| 总 Flash 镜像（`idf.py size`） | 1,675,732 B | 1,677,464 B | +1,732 B |
| 应用 `.bin` | 1,675,856 B | 1,677,584 B | +1,728 B |
| 4G 板型既有启动内存 `NetBlock` | 9,984 B | 10,016 B | +32 B |
| 内嵌 Web gzip | 67,687 B | 67,788 B | +101 B |

静态增量来自 `mqttConfig` 和 `mqttPatch` 两份配置，低于 160 B 目标。NetBlock 的增量来自会话持有的两项身份。应用最小分区剩 288,496 B，Web gzip 上限 73,728 B，剩 5,940 B。

## HIL 待测

全部为 NOT_RUN。测试 VPS、固件烧录和串口操作由主会话安排。

1. **升级前需擦除测试设备上工厂配置以外的配置分区，保留工厂配置。** 重新配置 broker，两项身份留空，按 SN 上线并通过 S0 12/12。
2. 通过 App 0x33 设置平台发放的身份和密码，按真机 SN 分配 ACL。验证 online/evt、围栏 list/get/patch 与 Nav 回读。
3. 使用错误密码，验证 `conn:4` 或 `conn:5` 及退避。
4. 将测试账号 ACL 绑定其他 SN，验证 `last_step=sub`、订阅 QoS 拒绝及在线状态。
5. 模拟器用同一 Client ID 接入，验证 broker 踢旧连接和设备重连。
6. App 写回 SN 或 Web 清空两个身份字段，验证以 SN 恢复上线。
7. 物理断电后读回身份和 MQTT 配置。记录 kLink、kNet 栈余量及 4G 启动内存。

## 真机已知限制

- Mosquitto 2.0.18 的文件 ACL 在 MQTT 3.1.1 下实测会对无读取权限的主题返回 SUBACK QoS 1，同时阻止该主题的业务消息送达。设备会显示 `online`，固件无法从该 SUBACK 检出 ACL 错绑。平台以发往目标 SN 的业务请求无应答判断链路不可用，并核对账号与 SN 的绑定。实测见 [HIL-n3d.md](HIL-n3d.md) 场景 ④。

## 复审修复与复验

- Nav 0x33 支持原样回写查询返回的 16 B SN，也可用它把自定义身份恢复为 SN。回归覆盖两个身份字段各自与 SN 相差一个字节时整帧被拒，以及只改密码时保留身份。
- 复审中的两笔写入问题以单条 166 B `rtk/mqtt_v1` 提交解决，取消独立的 `rtk/mqtt_id`。旧 134 B 记录长度无效，整组使用默认配置。**升级前需擦除测试设备上工厂配置以外的配置分区，保留工厂配置。** 主机测试验证新记录往返、非法长度回默认，以及注入写入失败时返回 `kIoError`、快照版本不变、NVS 字节保持原值且重启读回一致。
- 复审第 4 项沿用现有 `factory.sn` 行为。运行期改 SN 时，空身份在连接时使用当前 SN，已存且等于旧 SN 的非空身份继续按显式配置使用。影响可忽略。

复验日志位于 `builds/n3d-review-logs/`。

- **PASS 主机常规与 ASan/UBSan**。`cmake --build` 和 `ctest --output-on-failure` 各通过 15 套 385/385。MQTT Unity 20/20，包含 117 B CONNECT 和 `conn:5` 后在退避期使用新身份重连。`phone_mqtt_config`、`mqtt_persistence` 和 `web_server_check` 通过，Web 帧测试确认两项身份出现在 `caps` 和 `config`。沙箱内 LeakSanitizer 遇到 ptrace 限制，在本机保留泄漏检测复跑通过。
- **PASS Web**。`npm run typecheck`、`npm test` 的构建步骤、Vitest 全量 19 文件 176/176。WebSocket 集成测试在本机回环复跑。`python3 -I tools/web_mock/web_mock.py --selftest` 通过 39 个场景和 gzip 首页检查。
- **PASS ESP32 固件**。离线执行 `idf.py -B builds/n3d-idf build` 和 `idf.py -B builds/n3d-trace-off build`，默认与 `CONFIG_RTK_TRACE_ENABLE=n` 两种配置均为 0 告警，严格告警开启。
- **PASS 冻结与静态门禁**。`sha256sum -c docs/frozen.sha256` 通过 168/168，`clang-format --style=file --dry-run --Werror`、`git diff --check`、`doc_check.py --base 7ca9b41` 和 G7b 堆分配门禁均通过。
- **NOT_RUN 真机验证**。配置分区擦除、烧录、串口和外部网络均未执行。

FINISHED
