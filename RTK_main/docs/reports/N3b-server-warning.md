# N3b 服务器 warning 驱动指示报警 — 实现与 HIL（2026-12-02）

分支 `feat/n3b-warning`。需求：`docs/requirements/P2-nextgen-customer.md` 2026-12-01 行（服务器 `warning` 驱动报警，本地围栏优先，最小实现）。

## 用户决定（2026-12-02）

- 增加安全超时：最后一条 `"1"` 后 10 min 自动停止（旧固件无超时）。
- 本地围栏优先于服务器报警；服务器报警高于精度丢失与低电量。
- `warn_status` 仍只反映本地围栏（冻结的 `core::AlarmSource` 未改）。

## 实现

| 项 | 内容 |
|---|---|
| 决策 | `main/modules/net/ServerWarning.hpp` `stepServerWarning()`：按快照 `receivedMs` 判断新消息；新 `"1"` → 播放/刷新超时；新 `"2"` → 停止；MQTT 不可用（关闭、手动断开、关机、非蓝牙模式）→ 停止；不可用期间收到的 `"1"` 恢复后不补播 |
| 接入 | `NetModule::pollMqtt` 末尾调用 `applyServerWarning()`，日志 `mqtt: warning alarm start/stop` |
| 节奏 | `PatternId::kServerWarning`：灯/马达/蜂鸣 500/500 ms 交替，`durationMs` = 600,000 ms（`kMaxDurationMs`） |
| 优先级 | 电量 2 < 精度 3 < 服务器 4 < 出围栏 5 < 进围栏 6 < 关机 7 |
| 控制台 | `ind play server-warning` |

## 验证

- 主机检查 239/239（普通 + ASan）；新增 `NetLogicCheck testServerWarning`、`IndicatorEngineCheck` server-warning 时间线。
- 固件 1,623,904 B，OTA 槽余量 17%。
- HIL（整机 1826M0056，4G + TLS 到测试 broker，测试发布账号临时添加，结束后删除）：

| 用例 | 结果 |
|---|---|
| 下发 `"1"` | PASS：`mqtt: warning alarm start`，`ind status` source=5 pattern=server-warning priority=4 mask=0x7，三路输出翻转 |
| 重复 `"1"` | PASS：再次 start（刷新超时） |
| 本地 fence-exit（控制台模拟） | PASS：priority 5 接管；30 s 结束后回到 server-warning |
| precision-lost 同时存在 | PASS：server-warning（4）保持优先 |
| 下发 `"2"` | PASS：stop，active=0 |
| `mqtt disconnect` | PASS：stop；断开期间发布的 `"1"` 重连后不补播 |
| heap（蓝牙模式）| free 47,356 B / min 43,612 B，internal_budget PASS；net 栈 HWM 1,216 B |

未在设备上等待 10 min 超时（由引擎 `durationMs` 保证，主机检查覆盖）。
