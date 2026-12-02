# F2 — MQTT 在 Wi-Fi 模式运行 + 网页 MQTT 状态

状态：待实施（2026-12-02，Architect 起草）。分支 `feat/f2-mqtt-wifi`，worktree `RTK_Main-f2`。
上游：ADR-0026 §7a、§8（`docs/adr/ADR-0026-fence-store-multi-writer.md`）、N3a（`docs/tasks/N3a-mqtt.md`）、N3b（`main/modules/net/ServerWarning.hpp`）。
与 F1（WP-FENCE，`feat/wp-fence`）并行；不要改 `main/modules/fence/`、蓝牙协议或 `Frame.hpp`。

## 1. 目标

1. Wi-Fi 模式是工作模式：MQTT 与 NTRIP 一样经 4G 运行，不再只在蓝牙模式运行。N3b 服务器报警随之在 Wi-Fi 模式生效。
2. 网页显示 MQTT 状态（只读）。

## 2. 事实（实施前复核）

| 项 | 现状 |
|---|---|
| 门控 | `main/modules/net/NetModule.cpp` `pollMqtt`：`enabled = ... && context_->radioMode == RadioMode::kBluetooth`，同一 `enabled` 传给 `stepServerWarning(..., enabled)` |
| NTRIP | `pollNtrip` 无模式门控（对照基准） |
| 状态快照 | `AppData::mqttStatus`（`mqtt::Status`：state、lastError、pubOk、pubFail、rxMsgs、rxDropped…）、`mqttWarning`（`mqtt::Warning`） |
| 网页状态组 | `main/modules/web/WebModule.cpp` 组装快照（参照 `snap.corr`），`main/modules/web/WebLogic.cpp` `writeCorrectionGroup` 编码；协议 `docs/web/ws-protocol.md`（冻结，改动需 Architect 签字，本卡已授权新增 `mqtt` 组） |
| 网页配置 | `main/web/app/src/schema/settings.ts` 已有 `mqtt.*` 配置项；页面 `main/web/app/src/pages/network.ts` |
| 网页体积 | gzip 63,492 B / 硬上限 65,536 B，本卡预算 ≤ +600 B |

## 3. 决策

- **D1 去门控**：删除 `radioMode == kBluetooth` 条件；其余条件（net 启用、非低电、非关机、非手动停止）不变。检查 Wi-Fi 模式切换（BT↔Wi-Fi）时 MQTT 不应断线重连；若模式切换路径里有显式停止 MQTT 的代码，一并去掉并说明。`docs/tasks/N3a-mqtt.md` 中“Wi-Fi 配网模式下不建链”的描述加注“由 ADR-0026 §8 替代”。
- **D2 状态组**：`status` 新增 `mqtt` 组，只在 `caps` 声明 MQTT（或 net 可用）时发送，变化才发（沿用现有组的变化检测）：
  `{"mqtt":{"state":"idle|connecting|online|backoff|off","err":<int>,"pub_ok":<u32>,"pub_fail":<u32>,"rx":<u32>,"warn":0|1|2}}`
  字段名以 ws-protocol 现有风格为准，可调整，写入 `docs/web/ws-protocol.md` 新小节。计数器变化频率高，按 ≥ 5 s 节流或只在 state/err/warn 变化时发送，写明选择与理由；不得增加帧率。
- **D3 网页**：Network 页 MQTT 卡片显示状态徽标（颜色 + 文字，不只靠颜色）、最后错误码、发布成功/失败数、收到消息数、服务器报警状态。i18n 中英文。mock（`tools/web_mock`）补 `mqtt` 组与场景。
- **D4 内存**：MQTT/TLS 在 EC600U 内运行，ESP32 侧无新增分配。

## 4. 不做

不改 MQTT 协议、不加 `fence.*`、不加 `time.sync`、不经 Wi-Fi STA 跑 MQTT、不做网页精简（F3）。

## 5. 验收

- 主机检查（`tools/main_host_check`，普通 + ASan 全过）：NetModule/NetLogic 中 Wi-Fi 模式 MQTT 允许；`stepServerWarning` 在 Wi-Fi 模式不停止；WebLogic `mqtt` 组编码与节流。
- 网页门禁（`main/web/app`）：typecheck、lint、lint:css、check:cycles、check:contrast、check:fm、check:dist、test、e2e 全过；`npm run build:ui` 更新 `main/web/ui`；gzip ≤ 65,536 B，记录增量。
- 固件构建通过（`builds/F2-hil`），记录 Flash 增量。
- HIL（Architect 执行，不由实施者做）：Wi-Fi 模式 NTRIP + MQTT + 网页同时运行，min heap ≥ 40 KB；MQTT 在 BT↔Wi-Fi 切换中保持；服务器 warning 在 Wi-Fi 模式触发报警。
- 报告：`docs/reports/F2-mqtt-wifi.md`（实施部分；HIL 部分留给 Architect）。
