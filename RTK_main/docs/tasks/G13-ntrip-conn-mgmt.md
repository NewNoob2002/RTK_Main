# 任务卡 G13 — NTRIP 连接管理：无 GGA 挂起与静默退避（REQ-021、REQ-017）

分支：`feat/g13-ntrip-conn`（基于 `main`，`317e7c7`，已含 PR #9 G8 记录与 PR #10）。来源：G8 联调（`docs/tasks/G8-pointperfect-flex.md` 收尾“遗留 1”），用户 2026-12-17 同意方案。

## 1. 问题

PointPerfect Flex 等按连接时长计费、按 GGA 选源的 caster，在设备无有效定位（室内）时不会下发数据。现状：

- `NtripClient::expire()`（`components/cellular/src/NtripClient.cpp:508`）30 s 无数据（`kNtripSilenceMs`）判 `kTimeout`；
- `NetModule::pollNtrip()`（`main/modules/net/NetModule.cpp:1407` 起）在 `kError` 时 `rt.fsm.retryConn()` → `ConnError::kAppRetry`；
- L1 退避在每次打开成功时清零（`components/cellular/src/LinkFsm.cpp:665`），所以每次都约 2–6 s 后重连。

结果：室内约 36 s 一轮“连上→30 s 静默→重连”，约 83% 时间处于连接（计费）状态（G8-2a/2b 实测周期，占比为推算）。

## 2. 目标行为

只依据“本次会话的结果”决策，不在首次连接前要求 GGA，从而兼容不需要 GGA 的普通 caster（如自建 `Office` 挂载点）。

| # | 规则 | 触发条件 | 行为 | 退出 |
| --- | --- | --- | --- | --- |
| R1 | 无 GGA 挂起 | 串流会话以静默超时结束，且会话内**未收到任何 RTCM 负载字节**，且会话内**从未有过有效 GGA**（Q1 门控后的 GGA，同 `ggaDue` 的 5 s 新鲜度） | 不再发起连接（不占用 EC600U 连接槽），状态可观测为“等待定位” | 出现新的有效 GGA → **立即**重连（不等退避）；配置变更/手动启停/重启同样退出 |
| R2 | 静默退避 | 会话以静默超时结束、0 负载字节，但会话内**有过**有效 GGA（挂载点错误、不在覆盖区等） | 连续静默次数 n 递增，下次连接延迟 `30 s × 2^(n-1)`，封顶 300 s | 收到任意 RTCM 负载字节清零；配置变更/手动启停清零 |
| R3 | 不变项 | 会话有数据后才静默、链路错误、认证失败、TLS 错误、拉表 | 维持现有逻辑（L1 退避、认证失败上限 `kNtripAuthFailLimit`、G11 链路恢复立即重试） | — |

补充约束：

- G11 链路恢复的“立即重试/唤醒”不得打破 R1 挂起（仍无 GGA 时重连也拿不到数据）；对 R2 退避，链路恢复可提前结束退避（与现有 G11 语义一致，由实现方在报告中说明取舍）。
- R1/R2 只作用于串流（`wantStream`），不影响 sourcetable 拉表（`tableActive`）。
- REQ-017 不变：无定位不发 GGA。
- 时间比较使用有符号差（参考 `expire()` 中 2026-11-28 的回绕修复）。

## 3. 实现要求

- 决策逻辑做成纯函数/小状态机放在 `components/cellular`（无 IDF 头，可主机测试），`NetModule` 只负责喂入事件（会话结束原因、负载字节数、GGA 新鲜度）并按结果决定是否 `openConn`。
- **冻结契约**：`components/cellular/include/cellular/LinkFsm.hpp`、`Types.hpp` 在 `docs/frozen.sha256` 中，不得修改；如必须改，停在该部分标 `BLOCKED` 并报告。修改前对照清单检查所有涉及文件。
- 可观测：控制台 NTRIP 状态（`NetCmds.cpp` 中 ntrip 状态输出）增加挂起/退避原因与剩余时间、连续静默计数；状态名若需进入网页/MQTT 遥测，先查 `docs/protocol/` 与 `docs/web/` 契约，契约外字段不擅自新增，在报告列为待定。
- 日志：进入/退出挂起、退避各记一次（`FW_LOG*`，同错误只在边界记一次），不得每轮刷屏。
- 不引入堆分配、不新增第三方依赖、不改 NVS 键（如需新增可调参数，先在报告中提出，不落地）。
- 更新 `docs/adr/ADR-0021-cellular-ec600u.md`（§2.5 恢复策略 / §2.6 NTRIP）描述新行为。

## 4. 测试与门禁

- 主机测试：扩展 `test/cellular/TestNtripClient.cpp` 或新增对应测试，至少覆盖：R1 进入与“有效 GGA 到来立即退出”；R2 30→60→120→240→300 封顶与收到数据清零；普通 caster（连上即有数据）行为不变；会话中途才有 GGA 的情形；配置变更清零；计时回绕。
- 全量门禁：`export IDF_PATH=$HOME/esp/esp-idf-v6.1 IDF_PYTHON_ENV_PATH=$HOME/.espressif/python_env/idf6.1_py3.13_env` 后运行 `tools/ci/run_gates.sh`（不加 `--skip-idf`），报告逐项 PASS/FAIL/NOT_RUN。
- HIL：本卡执行方**不得**烧录或连接串口（AGENTS.md §3）；在报告中写出室内/室外 HIL 步骤（室内 PointPerfect 无 GGA 挂起 ≥10 min 不重连、到室外有定位后重连时延、`Office` 普通 caster 回归），由用户授权后另行执行。

## 5. 交付

- 在 `feat/g13-ntrip-conn` 上按逻辑分批提交（不 push）；提交信息英文 conventional commits，末尾 `Co-Authored-By` 行按执行方工具惯例。
- 报告写入 `docs/reports/G13-ntrip-conn.md`：设计、改动文件、测试与门禁结果（逐项 PASS/FAIL/NOT_RUN）、未决问题、HIL 步骤。
