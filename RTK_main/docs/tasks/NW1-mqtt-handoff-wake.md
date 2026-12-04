# 任务卡 NW1 — MQTT 围栏请求跨任务交接改为主动唤醒

- **日期**：2026-12-04
- **上游**：ADR-0021（kNet 执行器与 UART 事件队列）、ADR-0026（FenceStore 单一所有者）、F4（MQTT 围栏）。
- **状态**：待实施（仅代码分析得出，尚无实测前后对比）。

## 1. 背景

MQTT `fence.*` 请求要在两个任务之间来回交接：kNet 收到请求，kLink 执行，kNet 再发回复。现在两个方向都没有唤醒，只能等对方下一次定时醒来：

| 方向 | 现状 | 最多多等 |
| --- | --- | --- |
| kNet → kLink | `FenceModule::postMqtt` 只挂指针（`main/modules/fence/FenceModule.cpp:311`）；kLink 在 Wi-Fi/4G 模式下用 `vTaskDelay(idleWaitMs)` 空等（`main/app/Executors.cpp:140-153`，默认 20 ms） | ≈ 20 ms |
| kLink → kNet | `serveMqtt` 只写 `request->done = true`（`main/modules/fence/FenceModule.cpp:518`）；kNet 要等 `wait()` 的 `kMqttPollMs = 50` 超时（`main/modules/net/NetModule.cpp:1220`）后，才在 `Client::poll` 里发现 `requests_.complete()` | ≈ 50 ms |

预计每个请求平均多等约 35 ms，最坏约 70 ms。按 HIL 实测，只读和短写操作耗时 260–570 ms，这部分约占 10%。

## 2. 改动

1. **kLink → kNet**：`serveMqtt` 写入 `done` 之后，调用现有的 `wakeQueue(uartQueue)`（用法同 `NetModule.cpp:402`、`:858`），通过注入的回调或 `mqttPort` 暴露，避免 FenceModule 直接依赖 NetModule。
2. **kNet → kLink**：`postMqtt` 投递成功后唤醒 kLink。蓝牙模式下 kLink 阻塞在 `bt_link.wait()`，要确认它能被外部唤醒。Wi-Fi/4G 模式下把 `vTaskDelay` 改成可被任务通知打断的等待（例如 `ulTaskNotifyTake(pdTRUE, ticks)`）。等待时长和电源策略（`board::linkIdleWaitMs`）保持不变。
3. 不改协议，不改 `max_inflight`，不改 AT 流程（`recv/mode` 仍是缓存模式），不改 QoS。

## 3. 约束

- 不修改 `docs/frozen.sha256` 清单内的文件（含 `components/rtos/include/rtos/Executor.hpp`、`components/nvs_store/include/NvsStore.h`）。
- 唤醒只能缩短等待，不能改变执行顺序：kLink 处理 NVS 的写入门控（`store::WriteGuard`）、关机门控（`power::SettingAdmission`）的语义不变。
- 静态 DRAM 增量 ≤ 64 B，IRAM 增量 0 B。

## 4. 验收

- 主机单测：`tools/main_host_check` 常规及 ASan/UBSan 全部通过。
- `idf.py build` 0 warning，`sha256sum -c docs/frozen.sha256` 全部通过。
- **HIL 前后对比**（同一台设备、同一个 broker、各 ≥ 20 次）：`fence.list`、`fence.get`、单点 `fence.patch` 的端到端耗时中位数和 P90。预期中位数下降 25–50 ms，40 点 `fence.put` 基本不变（耗时主要在 NVS）。
- 交付报告写入 `docs/reports/NW1-mqtt-handoff-wake.md`。
