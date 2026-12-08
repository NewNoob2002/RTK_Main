# MQTT-TB 固件交付报告

分支 `feat/mqtt-tb-fw`，任务基线 `71266f4`。目标为 ESP32，构建使用本机 ESP-IDF v6.1。

## 改动文件

- `components/settings/src/Registry.cpp`、`main/app/SettingsBackend.cpp`、`main/def/NetDef.hpp`、`main/modules/storage/MqttSettings.cpp`。注册、读写并持久化 `mqtt.tb`，默认 0，使用 `MqttRecord.flags` 的 bit 2。沿用 MQTT 组配置的重连机制与 166 B 记录，未添加格式迁移。
- `main/modules/storage/ConfigCmds.cpp`、`main/modules/net/NetCmds.cpp`。在 `config link` 显示 `mqtt.tb`，在 `mqtt status` 显示 `p2` 或 `thingsboard`。设置对控制台及内部调用开放。
- `main/modules/net/MqttClient.cpp`、`main/modules/net/MqttClient.hpp`、`main/modules/net/MqttProto.cpp`、`main/modules/net/MqttProto.hpp`。处理 ThingsBoard 订阅、收发主题和 RPC 外层，沿用 S0 参数校验、执行、终态缓存和应答编码。
- `test/cellular/TestMqtt.cpp`、`test/settings/TestSettingsRegistry.cpp`、`test/settings/TestSettingsService.cpp`、`tools/main_host_check/MainHostCheck.cpp`。校验两种会话转录、RPC 请求和应答关联、设置注册与权限、NVS 位持久化和保留位校验。
- `docs/reports/MQTT-TB.md`。记录传输映射、门禁与待验收项。

## ThingsBoard 传输映射

`config set mqtt.tb 1` 在 MQTT 重连后启用 ThingsBoard 模式。订阅 `v1/devices/me/rpc/request/+` 和 `v1/devices/me/attributes`，QoS 均为 1。TB 模式下清零 EC600U 槽的 Will 标志，避免沿用此前的 P2 遗嘱。订阅成功即进入上线状态，主动关闭直接发送 `QMTDISC`。 [Quectel MQTT 应用笔记 §3.3.1](https://forums.quectel.com/uploads/short-url/pFu3B4ppHu5l64j2RNJ37EKCjnY.pdf)

- RPC 主题尾段接收十进制 `rid`（至多十位，0 至 UINT32_MAX）。非法主题的载荷由 AT 引擎按声明长度排空。在 QoS 1 的 `v1/devices/me/rpc/response/<rid>` 发送原 S0 应答，保留请求主题中的编号文本。
- `params` 是含 `v` 和 `id` 的完整 S0 信封时，保留其 `id`、`op`、`args` 与可选时戳。`method` 与信封 `op` 不同则回 `BAD_REQUEST`，此类错误不进入 S0 终态缓存。简式 RPC 映射为 `v=1`、`id=rid`、`op=method`、`args=params`，缺少对象参数时使用空对象。
- 上行事件以 `{"evt":<原事件 JSON>}` 发布到 `v1/devices/me/telemetry`，QoS 1。常规 GGA 遥测继续使用原主题、JSON 与 QoS 0。共享属性对象顶层的 `warning` 和 `warning_precision` 沿用原版字段解析，无关字段忽略。
- `mqtt.tb=0` 继续使用 P2 订阅、应答、事件和在线状态主题。

## 验证

- **PASS** CMake/Ninja + CTest，15 组普通及 15 组 ASan/UBSan，各 392 个 CTest 用例通过。覆盖蜂窝（6 个目标，其中 MQTT 目标含 26 个 Unity 用例）、设置、主程序 host，以及工程的其余 host 套件。完整 LeakSanitizer 复跑在解除沙箱 ptrace 限制后通过。日志为 `builds/mqtt-tb-logs/host-final.log`。
- **PASS** Web UI 证书单测 6/6，使用本机已有依赖。日志为 `builds/mqtt-tb-logs/webui-certs.log`。
- **PASS** ESP32 默认与 `CONFIG_RTK_TRACE_ENABLE=n` 的 `idf.py build`，均无编译告警。`idf.py size` 通过。默认镜像 1,726,048 B，关闭 trace 的镜像 1,707,504 B，均装入 1,966,080 B 应用分区。ESP32 `rtk_pure` 测试应用构建通过，供 tidy 使用。日志为 `builds/mqtt-tb-logs/idf-final.log`、`idf-trace-off-final.log` 和 `rtk_pure.log`。
- **PASS** `clang-format --style=file --dry-run --Werror`、`git diff --check`、`sha256sum -c docs/frozen.sha256`、`python3 -I tools/doc_check/doc_check.py --base 71266f4`（25 个函数合格）。默认与关闭 trace 的 `g7b_check.py` 通过，默认构建的 `check_sdkconfig_fresh.py` 通过。
- **FAIL（基线遗留）** 项目 `tools/tidy_check/tidy_check.py` 检查 196 个文件。相同工具链与编译参数下，基线为 771 条诊断，本分支为 770 条。按文件、诊断文本和检查项对照，排除移动的行号及复杂度度量值后无新增诊断。日志为 `builds/mqtt-tb-logs/tidy-baseline.log` 和 `tidy-final.log`。

## 待验收

- **NOT_RUN** 真实 TB / EC600U 的 HIL，包括 P2 转 TB 时清除遗嘱、TB 上报入库、双向 RPC 和围栏事件。由主代理按任务规格执行。
- **BLOCKED** 规格要求补充正式协议文档。按 `AGENTS.md` 冻结规则，本报告记录映射，`docs/protocol/` 与 handoff 中的协议正文待 Architect 更新。
