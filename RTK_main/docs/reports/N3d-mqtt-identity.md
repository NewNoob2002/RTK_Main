# N3d MQTT 设备身份实现报告

- 分支 `hil/n3d`，基线 `35f9a4d`，目标 ESP32，ESP-IDF v6.1。
- 固件、Web 和主机验收完成，HIL 由主会话执行。测试记录位于本工作树的 `builds/n3d-logs/`。

## 实现与兼容

- 设置注册表增加 `mqtt.client_id` 与 `mqtt.user`。两项各允许 0–15 B，只接收可见 ASCII 0x21–0x7E，排除 `"`、`\`、`;` 和 `,`。手机、Web 和开发档控制台共用校验及组写。两项各自留空或写入本机 SN 时归一化为空配置，CONNECT 取有效值。
- 选择独立的 `rtk/mqtt_id`（32 B）。它保留 `mqtt_v1` 的 134 B 格式及读写兼容，旧固件降级后忽略扩展 blob 并按 SN 连接。只有归一化后的身份变化才写 `mqtt_id`，仅改身份时无需写 `mqtt_v1`。缺失、长度不符、非法内容或非法填充的身份记录令两项都回落 SN，与 `mqtt_v1` 独立恢复。
- 同一组需写两条记录时先提交 `mqtt_v1`，再提交 `mqtt_id`。任一失败返回 `kIoError`，本次不发布运行态快照，0x33 应答失败。若首条已提交、第二条失败或两次写入之间掉电，重启后以每条 NVS 记录的实际内容为准。既有 NVS 记录格式无需迁移。
- MQTT CONNECT 使用有效身份。任一身份变化走既有断开重连路径。默认 AT 转录逐字节通过；LWT、业务主题、兼容主题以及遥测 `client_id` 继续使用 SN。两项身份与密码都取配置上限时，CONNECT 含 CR 为 115 B，AT 缓冲仍为 128 B。
- Nav 0x33 保持 86/89 B 查询和 86/88/89 B 写入兼容。查询回有效身份，密码仍为全零。全零身份字段在设置时保留，填 SN 恢复默认。16 B 无 NUL 的字段按整帧非法处理。若设备 SN 恰为 16 B，恢复默认经 Web 清空或开发档控制台 `config set mqtt.client_id ""` / `config set mqtt.user ""`。
- Web 已重建并提交固件实际嵌入的 `main/web/ui` 资源。开发档沿用 `config set`，`mqtt status` 显示两个有效值并以 `(sn)` 标记回落。
- `settings/Types.hpp` 与 `docs/protocol/mqtt_fence_protocol.md` 均在冻结清单内。编号 41 和 42 以同类型常量补充在 `settings/MqttKeys.hpp`，沿用注册表的扩展编号结构。身份、ACL 与 `conn:5` 说明落在平台接口、平台指南、差距清单、软件交接文档及 Web/APP 文档。平台须保证 Client ID 在同一 broker 内唯一、一个 Username 只授权一个登记 SN。

## 验证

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

## 资源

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

1. 旧 NVS 升级，两项留空，正常上线并通过 S0 12/12。
2. 通过 App 0x33 设置平台发放的身份和密码，按真机 SN 分配 ACL。验证 online/evt、围栏 list/get/patch 与 Nav 回读。
3. 使用错误密码，验证 `conn:4` 或 `conn:5` 及退避。
4. 将测试账号 ACL 绑定其他 SN，验证 `last_step=sub`、订阅 QoS 拒绝及在线状态。
5. 模拟器用同一 Client ID 接入，验证 broker 踢旧连接和设备重连。
6. App 写回 SN 或 Web 清空两个身份字段，验证以 SN 恢复上线。
7. 物理断电后读回身份，验证降级旧固件恢复 SN。记录 kLink、kNet 栈余量及 4G 启动内存。

FINISHED
