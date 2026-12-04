# 任务卡 NW2 — `mqtt status` 增加失败步骤与 TLS 错误诊断

- **日期**：2026-12-04
- **上游**：N3a MQTT 链路、NW1 HIL（`/tmp/opencode/nw1-hil/hil-method.md:12`）。
- **状态**：待实施（小任务）。

## 1. 背景

NW1 HIL 前，台架旧镜像拨号正常，但 MQTT 一直处于 `backoff`，`last_error=5`。刷入内嵌 VPS CA 的镜像后恢复上线，推测原因是 CA 不匹配导致 TLS 握手失败，但未能确认，因为：

- `Status::lastError`（`main/modules/net/MqttProto.hpp:36`）只保存模组结果码（`MqttClient.cpp:592` `result_ = code`），不记录是在哪一步失败的。同一个 5 在 `+QMTOPEN` 中表示 network connection error（含 TLS 握手失败），在 `+QMTCONN` 的 ret_code 中表示 not authorized。
- 控制台 `cmdMqttStatus`（`main/modules/net/NetCmds.cpp:353`）只打印 `last_error`。
- TLS 握手的细节（证书校验失败、时间无效、SNI 等）没有读取。

## 2. 改动

1. `mqtt::Status` 新增：
   - `lastStep`：失败时的 `Action`，在 `Client::complete` 失败分支写入（`MqttClient.cpp` 中 `status_.lastError = error` 的各处）；成功上线（`kOnline`）时与 `lastError` 一起清 0。
   - `lastErrorAt`：失败时的单调毫秒，用来区分旧错误和新错误。
   - `fails`：连续失败次数（复用 `attempts_`），`backoffRemainingMs`：退避剩余时间。
2. 控制台 `mqtt status` 增加 `last_step`（文本，如 `ca_list/ca_upload/ssl_cfg/open/conn/sub/pub`）、`last_error_ms`、`fails`、`backoff_ms`，并把 `last_error` 按步骤翻译为简短说明（例如 `open:5 network/TLS`、`conn:5 not authorized`），对照表放在 `MqttClient.cpp` 的 `constexpr` 表中，不在运行时拼字符串。
3. TLS 错误码：`QMTOPEN` 失败且 `tls=1` 时，若 EC600U 支持，追加一次只读查询（例如 `AT+QIGETERROR` 或 SSL 相关错误查询，以 Quectel EC600U AT 手册为准），把返回的数字码存入 `lastTlsError` 并在 `mqtt status` 中打印 `tls_error`。手册中没有可用命令时，本项只记录结论，不做猜测实现。
4. `NetModule.cpp:357` 的连接失败日志同样带上步骤名。

## 3. 约束

- 不改 MQTT 状态机的转移、退避时长和 AT 顺序；第 3 项新增的查询只能在失败路径上执行，正常上线流程零额外 AT。
- 不修改 `docs/frozen.sha256` 清单内文件；无堆分配；静态 DRAM 增量 ≤ 32 B。
- Web 页面与 MQTT 遥测本次不加字段（后续需要时再从 `Status` 取）。

## 4. 验收

- 主机单测：`MqttClient` 转录测试覆盖 `QMTOPEN` 返回 5、`QMTCONN` ret_code 5、CA 上传失败三种场景下的 `lastStep`/`lastError`，上线后两者都清 0；常规 + ASan/UBSan 全过。
- `idf.py build` 0 warning，`sha256sum -c docs/frozen.sha256` 通过。
- HIL：分别用错误 CA（`test-ca.pem`）和错误密码各复现一次，`mqtt status` 能区分 `open` 与 `conn` 失败；顺带确认 NW1 HIL 前 `last_error=5` 的真实原因，并写进报告。
- 交付报告 `docs/reports/NW2-mqtt-status-diag.md`。
