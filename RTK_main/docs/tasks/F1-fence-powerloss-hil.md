# 任务卡 F1-PL — 围栏写入掉电恢复 HIL（REQ-004 剩余项）

分支：`feat/fence-powerloss-hil`（基于 `main`，`892261d`）。来源：`docs/reports/F1F2-HIL.md` §3“蓝牙写槽后、`meta` 前断电恢复（F1 HIL 项）”未测；用户 2026-12-18 授权改固件加 DEV 注入点、上台架，确认 P2 可直接拔电池断电。

## 1. 问题

单槽写入（蓝牙 `0x60/0x61`、MQTT `fence.put/patch/del`、控制台 `fence add/del`）在 `FenceStore::apply` 内按 `pending` 意图 → 槽键 → `meta` 三次独立 NVS 提交（`main/modules/fence/FenceStore.cpp` 645–675 行）；批量 `fence.sync` 先写备用组，最后单次写 `meta` 切组（848–903 行）。开机 `load()`→`loadSlots()` 按意图与槽版本前滚。各窗口仅毫秒级，人工拔电无法命中，主机测试（`FenceCheck.cpp` `failureCheck`/`batchCutCheck`）已覆盖逻辑，真机未验证。

## 2. 方案

- `main/modules/fence/FenceFault.hpp`：纯逻辑注入点（键分类 `pending`/`slot`/`meta`，阶段 `before`/`after`，单字节原子量，命中一次即解除）。
- `FenceModule.cpp` `mutate()`：NVS 写入前、提交成功后调用 `haltAt()`；仅 ESP 平台 DEV 控制台档位编译生效。命中后打印 `FENCE_FAULT_HALT <when> key=<key>` 并让 kLink 原地停住（持续喂 TWDT，不软复位），等待物理断电。NVS 句柄在停住前已关闭。
- 控制台 `fence fault [off|<before|after> <pending|slot|meta>]`：DEV 档位专有（同 `ca del` 的档位裁剪），production/none 档位无此子命令。
- `tools/hil/fence_powerloss_hil.py`：串口驱动单槽写入、等停住标记、提示人工断电、复电后比对；`--external` 用于 MQTT 批量写；`--selftest` 纳入门禁 `G6h`。

## 3. 期望（来自 `loadSlots` 前滚规则）

| 注入点 | 目标槽恢复为 | `set_ver` |
| --- | --- | --- |
| `before:pending`、`after:pending`、`before:slot` | 旧值 | 不变 |
| `after:slot`、`before:meta`、`after:meta` | 新值（删除则槽为空） | +1 |
| 批量 `before:meta`（MQTT `fence.sync` 已 stage） | 整组旧值 | 不变 |
| 批量 `after:meta` | 整组新值 | +变更槽数 |

另外每轮都核对：未触及的槽逐字不变；复电后可立即再写；再写后第二次断电结果不变（修复后的 `meta` 已落盘）。

## 4. 验收

- 门禁：`tools/ci/run_gates.sh` 全量（含 ESP-IDF）通过。
- HIL：6 注入点 × {put, del} × 3 轮单槽全 PASS；批量 `before:meta`/`after:meta` 各 2 次人工比对通过。
- 断电方式：同时拔电池与 USB；不得以软复位或长按 10 s 关机替代。

## 5. 边界

- 不改 `FenceStore` 恢复逻辑；如 HIL 失败，另开修复任务。
- 不涉及冻结清单文件。

## 6. 结果（2026-12-18）

- 门禁：全量 `tools/ci/run_gates.sh` 70/70 PASS（基线 `892261d`）；此后 HIL 脚本补了 `--auto`、启动守卫等待与启动日志采集，仅复跑 `--selftest`（PASS），全量门禁未复跑。
- HIL：单槽 put 6 个注入点各 1 轮（12 次物理断电）判定 PASS，其中 `after:meta` 第二次断电未取得脚本判定，由用户决定标记通过；单槽 del、每点 3 轮、MQTT 批量切组断电为 NOT_RUN（用户认为 6 轮足够）。详见 `docs/reports/HIL-fence-powerloss.md`。
- 发现：开机未满 30 s 即断电会被启动守卫计为失败，3 次后 `safeDefaults` 下围栏不加载；脚本已在每次断电前等 uptime ≥35 s。
